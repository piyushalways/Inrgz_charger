/**
 * sensors.c — SAADC (temp + batt), TWI/APDS-9306 (lux), PDM (dB)
 *
 * All sensor math is integer-only (no FPU — nRF52810 constraint).
 *
 * SAADC:  Gain=1/6, Vref=0.6V (internal), 10-bit, single-ended.
 *         Full-scale = 3.6 V.  1 code ≈ 3.516 mV.
 * MCP9700: Vout(mV) = 500 + 10 * T(°C)  →  T = (Vout - 500) / 10
 * Battery: 2:1 resistor divider  →  Vbatt = Vpin * 2
 */

#include "sensors.h"
#include "app_config.h"
#include "pin_config.h"

#include "nrfx_saadc.h"
#include "nrfx_twi.h"
#include "nrfx_pdm.h"
#include "nrf_gpio.h"
#include "app_error.h"
#include "nrf_log.h"

/* -------------------------------------------------------------------------
 * SAADC
 * ---------------------------------------------------------------------- */
static void saadc_init(void)
{
    nrfx_saadc_config_t saadc_cfg = NRFX_SAADC_DEFAULT_CONFIG;
    saadc_cfg.resolution = NRF_SAADC_RESOLUTION_10BIT;
    APP_ERROR_CHECK(nrfx_saadc_init(&saadc_cfg, NULL));

    /* Channel 0 — temperature (AIN5, P0.29) */
    nrf_saadc_channel_config_t temp_ch = NRFX_SAADC_DEFAULT_CHANNEL_CONFIG_SE(PIN_TEMP_AIN);
    APP_ERROR_CHECK(nrfx_saadc_channel_init(0, &temp_ch));

    /* Channel 1 — battery voltage (AIN7, P0.31) */
    nrf_saadc_channel_config_t batt_ch = NRFX_SAADC_DEFAULT_CHANNEL_CONFIG_SE(PIN_BATT_AIN);
    APP_ERROR_CHECK(nrfx_saadc_channel_init(1, &batt_ch));
}

/* Returns millivolts for a raw 10-bit SAADC code (gain=1/6, Vref=0.6V) */
static int32_t code_to_mv(nrf_saadc_value_t code)
{
    /* Vfs = 0.6V / (1/6) = 3.6V = 3600mV; 10-bit -> 1024 steps */
    return ((int32_t)code * 3600) / 1024;
}

static int8_t saadc_read_temp(void)
{
    nrf_saadc_value_t code = 0;
    if (nrfx_saadc_sample_convert(0, &code) != NRFX_SUCCESS) {
        return 127;  /* error marker */
    }
    int32_t v_mv = code_to_mv(code);
    /* MCP9700: T(degC) = (Vout(mV) - 500) / 10 */
    int32_t temp = (v_mv - 500) / 10;
    if (temp < -40 || temp > 125) { return 127; }
    return (int8_t)temp;
}

static uint16_t saadc_read_batt_mv(void)
{
    nrf_saadc_value_t code = 0;
    if (nrfx_saadc_sample_convert(1, &code) != NRFX_SUCCESS) {
        NRF_LOG_ERROR("[BATT] SAADC read failed");
        return 0u;
    }
    int32_t pin_mv = code_to_mv(code);
    uint16_t batt_mv = (uint16_t)(pin_mv * 2);
    NRF_LOG_INFO("[BATT] code=%d pin=%d mV batt=%u mV", code, pin_mv, batt_mv);
    return batt_mv;
}

/* -------------------------------------------------------------------------
 * TWI / APDS-9306
 * ---------------------------------------------------------------------- */
#define APDS9306_ADDR       0x52u   /* 7-bit addr; 0x53 if ADDR pin high */
#define APDS9306_REG_CTRL   0x00u
#define APDS9306_CTRL_ALS   0x02u   /* ALS_EN=1 */
#define APDS9306_REG_DATA0  0x0Du

static nrfx_twi_t m_twi   = NRFX_TWI_INSTANCE(0);
static bool       m_twi_ok = false;

static void twi_init(void)
{
    nrfx_twi_config_t twi_cfg = NRFX_TWI_DEFAULT_CONFIG;
    twi_cfg.scl       = PIN_I2C_SCL;
    twi_cfg.sda       = PIN_I2C_SDA;
    twi_cfg.frequency = NRF_TWI_FREQ_400K;

    ret_code_t err = nrfx_twi_init(&m_twi, &twi_cfg, NULL, NULL);
    if (err != NRFX_SUCCESS) {
        NRF_LOG_ERROR("[SENS] TWI init failed: 0x%08x", err);
        return;
    }
    nrfx_twi_enable(&m_twi);

    /* Enable ALS on APDS-9306: write {reg=0x00, val=0x02} */
    uint8_t buf[2] = { APDS9306_REG_CTRL, APDS9306_CTRL_ALS };
    err = nrfx_twi_tx(&m_twi, APDS9306_ADDR, buf, sizeof(buf), false);
    if (err != NRFX_SUCCESS) {
        NRF_LOG_ERROR("[SENS] APDS9306 init failed: 0x%08x", err);
        return;
    }
    m_twi_ok = true;
}

static uint16_t twi_read_lux(void)
{
    if (!m_twi_ok) { return 0xFFFFu; }

    /* Write register address (no-stop, then restart read) */
    uint8_t reg = APDS9306_REG_DATA0;
    if (nrfx_twi_tx(&m_twi, APDS9306_ADDR, &reg, 1u, true) != NRFX_SUCCESS) {
        return 0xFFFFu;
    }

    /* Read 3 bytes: DATA0, DATA1, DATA2 */
    uint8_t data[3] = {0};
    if (nrfx_twi_rx(&m_twi, APDS9306_ADDR, data, sizeof(data)) != NRFX_SUCCESS) {
        return 0xFFFFu;
    }

    /* Assemble 20-bit raw ALS value */
    uint32_t raw = (uint32_t)data[0]
                 | ((uint32_t)data[1] << 8u)
                 | ((uint32_t)(data[2] & 0x0Fu) << 16u);

    /* Map to 16-bit range */
    return (uint16_t)(raw >> 4u);
}

/* -------------------------------------------------------------------------
 * PDM microphone
 * ---------------------------------------------------------------------- */
static int16_t m_pdm_buf0[256];
static int16_t m_pdm_buf1[256];
static uint8_t m_pdm_buf_idx  = 0u;
static uint8_t m_pdm_db       = 0u;
static bool    m_pdm_running  = false;
static bool    m_pdm_ready    = false;
static uint8_t m_pdm_skip     = 0u;
#define PDM_SKIP_BUFFERS       3u   /* discard first 3 buffers (48ms settle) */

static uint8_t compute_db(const int16_t * p_buf, uint16_t count)
{
    /* Step 1: remove DC offset — PDM has a bias that dominates MAV in quiet rooms */
    int32_t dc = 0;
    for (uint16_t i = 0u; i < count; i++) { dc += (int32_t)p_buf[i]; }
    dc /= (int32_t)count;

    /* Step 2: MAV of AC component only */
    uint32_t sum = 0u;
    for (uint16_t i = 0u; i < count; i++) {
        int32_t s = (int32_t)p_buf[i] - dc;
        sum += (uint32_t)((s < 0) ? -s : s);
    }
    uint32_t mav = sum / (uint32_t)count;

    NRF_LOG_DEBUG("[SENS] PDM dc=%d mav=%u", dc, mav);

    if (mav == 0u) { return 0u; }

    /* Floor log2 via clz; approximate 6 dB per octave
     * Calibrated to dB SPL using T3902 sensitivity: -26 dB FS @ 94 dB SPL
     * At +20 dB gain: SPL_OFFSET = 94 - 6 × log2(MAV_ref @ 94 dB) = 16 */
    uint8_t log2_val = (uint8_t)(31u - (uint32_t)__builtin_clz(mav));
    uint8_t db_spl   = (uint8_t)(log2_val * 6u + 16u);
    if (db_spl > 120u) { db_spl = 120u; }
    return db_spl;
}

static void pdm_evt_handler(nrfx_pdm_evt_t const * const p_evt)
{
    if (p_evt->buffer_requested) {
        m_pdm_buf_idx ^= 1u;
        int16_t * p = (m_pdm_buf_idx == 0u) ? m_pdm_buf0 : m_pdm_buf1;
        (void)nrfx_pdm_buffer_set(p, 256u);
    }

    if (p_evt->buffer_released != NULL) {
        if (m_pdm_skip < PDM_SKIP_BUFFERS) {
            m_pdm_skip++;
            return;  /* discard warmup buffer */
        }
        m_pdm_db    = compute_db(p_evt->buffer_released, 256u);
        m_pdm_ready = true;
        (void)nrfx_pdm_stop();
        m_pdm_running = false;
        app_evt_set(EVT_MIC_DONE);
    }
}

static void pdm_init(void)
{
    /* Drive SELECT LOW → RIGHT channel (T3902 datasheet) */
    nrf_gpio_cfg_output(PIN_PDM_SELECT);
    nrf_gpio_pin_clear(PIN_PDM_SELECT);

    nrfx_pdm_config_t pdm_cfg = NRFX_PDM_DEFAULT_CONFIG(PIN_PDM_CLK, PIN_PDM_DIN);
    pdm_cfg.mode       = NRF_PDM_MODE_MONO;
    pdm_cfg.edge       = NRF_PDM_EDGE_LEFTFALLING;  /* matches old working firmware */
    pdm_cfg.clock_freq = NRF_PDM_FREQ_1032K;
    pdm_cfg.gain_l     = 0x50;                        /* +20 dB */
    pdm_cfg.gain_r     = 0x50;                        /* +20 dB */
    APP_ERROR_CHECK(nrfx_pdm_init(&pdm_cfg, pdm_evt_handler));
}

/* -------------------------------------------------------------------------
 * Public API
 * ---------------------------------------------------------------------- */
void sensors_init(void)
{
    NRF_LOG_INFO("[SENS]  ---- init ----");
    saadc_init();
    twi_init();
    pdm_init();
    NRF_LOG_INFO("[SENS] Init complete");
}

void sensors_start_mic(void)
{
    if (!m_pdm_running) {
        m_pdm_ready   = false;
        m_pdm_running = true;
        m_pdm_skip    = 0u;
        m_pdm_buf_idx = 0u;
        APP_ERROR_CHECK(nrfx_pdm_start());
    }
}

void sensors_read_all(sensor_record_t * p_out, uint32_t timestamp)
{
    p_out->timestamp = timestamp;
    p_out->temp      = saadc_read_temp();
    p_out->lux       = twi_read_lux();
    p_out->db        = m_pdm_ready ? m_pdm_db : 0xFFu;
    m_pdm_ready      = false;
}

uint8_t sensors_batt_percent(void)
{
    uint16_t mv = saadc_read_batt_mv();
    if (mv <= BATT_EMPTY_MV) { return 0u; }
    if (mv >= BATT_FULL_MV)  { return 100u; }
    uint8_t raw = (uint8_t)((uint32_t)(mv - BATT_EMPTY_MV) * 100u
                            / (BATT_FULL_MV - BATT_EMPTY_MV));
    return (raw / 5u) * 5u;  /* round down to nearest 5% */
}
