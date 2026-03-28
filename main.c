#include <stdint.h>
#include <string.h>
#include "nordic_common.h"
#include "nrf.h"
#include "app_error.h"
#include "ble.h"
#include "ble_err.h"
#include "ble_hci.h"
#include "ble_srv_common.h"
#include "ble_advdata.h"
#include "ble_conn_params.h"
#include "nrf_sdh.h"
#include "nrf_sdh_ble.h"
#include "boards.h"
#include "app_timer.h"
#include "nrf_ble_gatt.h"
#include "nrf_ble_qwr.h"
#include "nrf_pwr_mgmt.h"
#include "nrfx_twi.h"
#include "nrfx_pdm.h"
#include "nrfx_pwm.h"
#include "nrf_drv_saadc.h"
#include "nrf_delay.h"

#include "nrf_log.h"
#include "nrf_log_ctrl.h"
#include "nrf_log_default_backends.h"

#include "nrf_gpio.h"
#include "nrf_drv_gpiote.h"

// Custom LED pins (active-low): P0.22=Green, P0.23=Blue, P0.24=Red
#define LED_1_PIN 22
#define LED_2_PIN 23
#define LED_3_PIN 24  // Red

// Hall sensor (DRV5032AJLPGM) — active-low: LOW = magnet present
#define HALL_PIN  28

// TWI (I2C) pins for APDS-9306 light sensor
#define TWI_SCL_PIN             27
#define TWI_SDA_PIN             26

// PDM Microphone pins (T3902)
#define PDM_CLK_PIN             7
#define PDM_DIN_PIN             8
#define PDM_SELECT_PIN          6

// SAADC channels
#define ADC_CHANNEL_TEMP        0
#define ADC_AIN_TEMP            NRF_SAADC_INPUT_AIN5   // P0.29 MCP9700T
#define ADC_CHANNEL_VBUS        1
#define ADC_AIN_VBUS            NRF_SAADC_INPUT_AIN6   // P0.30 VBUSPROBE
#define ADC_CHANNEL_VBAT        2
#define ADC_AIN_VBAT            NRF_SAADC_INPUT_AIN7   // P0.31 VBATPROBE

// Probe enable pins
#define VBUSPROBE_EN_PIN        20   // P0.20 — drive HIGH to keep VBUS sense circuit powered
#define VBATPROBE_EN_PIN        15   // P0.15 — drive LOW to enable PNP switch → divider active

// VBUS digital detect and Boost EN
#define VBUS_DETECT_PIN         30   // P0.30 — digital HIGH = USB present
#define BOOST_EN_PIN            11   // P0.11 — IP2501 boost enable, HIGH = enabled

// PDM buffer size (samples per buffer)
#define PDM_BUFFER_SIZE         256

// Sensor read interval
#define SENSOR_READ_INTERVAL    APP_TIMER_TICKS(3000)

// APDS-9306 I2C registers
#define APDS9306_I2C_ADDR       0x52
#define APDS9306_MAIN_CTRL      0x00
#define APDS9306_ALS_MEAS_RATE  0x04
#define APDS9306_ALS_GAIN       0x05
#define APDS9306_PART_ID        0x06
#define APDS9306_MAIN_STATUS    0x07
#define APDS9306_ALS_DATA_0     0x0D
#define APDS9306_ALS_DATA_1     0x0E
#define APDS9306_ALS_DATA_2     0x0F

#define APDS9306_ALS_EN         (1 << 1)
#define APDS9306_SW_RESET       (1 << 4)
#define APDS9306_RES_18BIT_100MS (0x02 << 4)
#define APDS9306_RATE_100MS     0x02
#define APDS9306_GAIN_1X        0x00
#define APDS9306_ALS_DATA_STATUS (1 << 3)

#define DEVICE_NAME                     "Nordic_sensorGet"

#define APP_BLE_OBSERVER_PRIO           3
#define APP_BLE_CONN_CFG_TAG            1

#define APP_ADV_INTERVAL                64
#define APP_ADV_DURATION                BLE_GAP_ADV_TIMEOUT_GENERAL_UNLIMITED

#define MIN_CONN_INTERVAL               MSEC_TO_UNITS(100, UNIT_1_25_MS)
#define MAX_CONN_INTERVAL               MSEC_TO_UNITS(200, UNIT_1_25_MS)
#define SLAVE_LATENCY                   0
#define CONN_SUP_TIMEOUT                MSEC_TO_UNITS(4000, UNIT_10_MS)

#define FIRST_CONN_PARAMS_UPDATE_DELAY  APP_TIMER_TICKS(20000)
#define NEXT_CONN_PARAMS_UPDATE_DELAY   APP_TIMER_TICKS(5000)
#define MAX_CONN_PARAMS_UPDATE_COUNT    3

#define DEAD_BEEF                       0xDEADBEEF

// Custom service UUID
#define CUSTOM_SERVICE_UUID     0x1234
#define LED_CTRL_CHAR_UUID      0x1235
#define TEMP_CHAR_UUID          0x1236
#define LUX_CHAR_UUID           0x1237
#define DB_CHAR_UUID            0x1238

// LED command values
#define CMD_LED1_OFF    0x10
#define CMD_LED1_ON     0x11
#define CMD_LED2_OFF    0x20
#define CMD_LED2_ON     0x21
#define CMD_LED3_OFF    0x30
#define CMD_LED3_ON     0x31

// Power profiling characteristic UUIDs
#define PROF_LED1_CHAR_UUID     0x1239
#define PROF_LED2_CHAR_UUID     0x123A
#define PROF_LED3_CHAR_UUID     0x123B
#define PROF_TEMP_CHAR_UUID     0x123C
#define PROF_LIGHT_CHAR_UUID    0x123D
#define PROF_MIC_CHAR_UUID      0x123E
#define PROF_ALL_CHAR_UUID      0x123F
#define GPIO_CTRL_CHAR_UUID     0x1240

// GPIO control pin
#define GPIO_CTRL_PIN           13


NRF_BLE_GATT_DEF(m_gatt);
NRF_BLE_QWR_DEF(m_qwr);
APP_TIMER_DEF(m_sensor_timer);
APP_TIMER_DEF(m_hall_led_timer);
APP_TIMER_DEF(m_vbus_led_timer);

static uint16_t m_conn_handle = BLE_CONN_HANDLE_INVALID;
static uint16_t m_service_handle;
static ble_gatts_char_handles_t m_led_ctrl_handles;
static ble_gatts_char_handles_t m_temp_char_handles;
static ble_gatts_char_handles_t m_lux_char_handles;
static ble_gatts_char_handles_t m_db_char_handles;

// Power profiling characteristic handles
static ble_gatts_char_handles_t m_prof_led1_handles;
static ble_gatts_char_handles_t m_prof_led2_handles;
static ble_gatts_char_handles_t m_prof_led3_handles;
static ble_gatts_char_handles_t m_prof_temp_handles;
static ble_gatts_char_handles_t m_prof_light_handles;
static ble_gatts_char_handles_t m_prof_mic_handles;
static ble_gatts_char_handles_t m_prof_all_handles;
static ble_gatts_char_handles_t m_gpio_ctrl_handles;

// Power profiling state flags
static bool m_saadc_enabled = true;
static bool m_light_enabled = true;
static bool m_mic_enabled   = true;

// Event detection state
static volatile bool m_hall_event = false;   // set by GPIOTE ISR, cleared in main loop
static volatile bool m_vbus_event = false;   // set by GPIOTE ISR, cleared in main loop

static uint8_t m_adv_handle = BLE_GAP_ADV_SET_HANDLE_NOT_SET;
static uint8_t m_enc_advdata[BLE_GAP_ADV_SET_DATA_SIZE_MAX];
static uint8_t m_enc_scan_response_data[BLE_GAP_ADV_SET_DATA_SIZE_MAX];

static ble_gap_adv_data_t m_adv_data =
{
    .adv_data =
    {
        .p_data = m_enc_advdata,
        .len    = BLE_GAP_ADV_SET_DATA_SIZE_MAX
    },
    .scan_rsp_data =
    {
        .p_data = m_enc_scan_response_data,
        .len    = BLE_GAP_ADV_SET_DATA_SIZE_MAX
    }
};

// Sensor driver instances
static const nrfx_twi_t m_twi = NRFX_TWI_INSTANCE(0);

// PWM for haptic motor on P0.13
static nrfx_pwm_t m_pwm0 = NRFX_PWM_INSTANCE(0);

// Haptic: constant 100% duty cycle (compare=0 with TOP=100 → full ON)
static nrf_pwm_values_common_t m_haptic_val_100 = 0;
static nrf_pwm_sequence_t m_haptic_seq_100 = {
    .values.p_common = &m_haptic_val_100,
    .length          = 1,
    .repeats         = 0,
    .end_delay       = 0
};

// PDM double buffer
static int16_t m_pdm_buffer[2][PDM_BUFFER_SIZE];
static uint8_t m_pdm_buffer_idx = 0;
static volatile int64_t  m_sound_sum_sq   = 0;
static volatile uint32_t m_sound_buf_count = 0;
static volatile uint32_t m_pdm_skip_count = 0;
#define PDM_SKIP_BUFFERS 6  // T3902 needs ~20ms warmup, 6 bufs ≈ 96ms conservative
static volatile int32_t  m_dbg_dc_offset  = 0;
static volatile int32_t  m_dbg_mean_sq    = 0;
static volatile int32_t  m_dbg_buf_count  = 0;

// Helper: LED on = pin LOW (active-low)
static inline void led_on(uint32_t pin)  { nrf_gpio_pin_clear(pin); }
static inline void led_off(uint32_t pin) { nrf_gpio_pin_set(pin); }


void assert_nrf_callback(uint16_t line_num, const uint8_t * p_file_name)
{
    app_error_handler(DEAD_BEEF, line_num, p_file_name);
}


// ============================================================
//                    APDS-9306 Light Sensor (I2C)
// ============================================================

static ret_code_t apds9306_write_reg(uint8_t reg, uint8_t value)
{
    uint8_t buf[2] = {reg, value};
    return nrfx_twi_tx(&m_twi, APDS9306_I2C_ADDR, buf, 2, false);
}

static ret_code_t apds9306_read_reg(uint8_t reg, uint8_t *value)
{
    ret_code_t err = nrfx_twi_tx(&m_twi, APDS9306_I2C_ADDR, &reg, 1, true);
    if (err != NRF_SUCCESS) return err;
    return nrfx_twi_rx(&m_twi, APDS9306_I2C_ADDR, value, 1);
}

static ret_code_t apds9306_read_regs(uint8_t reg, uint8_t *data, uint8_t len)
{
    ret_code_t err = nrfx_twi_tx(&m_twi, APDS9306_I2C_ADDR, &reg, 1, true);
    if (err != NRF_SUCCESS) return err;
    return nrfx_twi_rx(&m_twi, APDS9306_I2C_ADDR, data, len);
}

static bool apds9306_init(void)
{
    ret_code_t err;
    uint8_t part_id;

    err = apds9306_read_reg(APDS9306_PART_ID, &part_id);
    if (err != NRF_SUCCESS)
    {
        NRF_LOG_ERROR("APDS-9306: Failed to read Part ID");
        return false;
    }
    NRF_LOG_INFO("APDS-9306: Part ID = 0x%02X", part_id);

    if ((part_id & 0xF0) != 0xB0)
    {
        NRF_LOG_ERROR("APDS-9306: Invalid Part ID");
        return false;
    }

    err = apds9306_write_reg(APDS9306_MAIN_CTRL, APDS9306_SW_RESET);
    if (err != NRF_SUCCESS) return false;

    nrf_delay_ms(10);
    for (int i = 0; i < 10; i++)
    {
        err = apds9306_read_reg(APDS9306_PART_ID, &part_id);
        if (err == NRF_SUCCESS) break;
        nrf_delay_ms(10);
    }
    if (err != NRF_SUCCESS) return false;

    err = apds9306_write_reg(APDS9306_ALS_MEAS_RATE,
                             APDS9306_RES_18BIT_100MS | APDS9306_RATE_100MS);
    if (err != NRF_SUCCESS) return false;

    err = apds9306_write_reg(APDS9306_ALS_GAIN, APDS9306_GAIN_1X);
    if (err != NRF_SUCCESS) return false;

    err = apds9306_write_reg(APDS9306_MAIN_CTRL, APDS9306_ALS_EN);
    if (err != NRF_SUCCESS) return false;

    NRF_LOG_INFO("APDS-9306: Initialized");
    return true;
}

static bool apds9306_data_ready(void)
{
    uint8_t status;
    if (apds9306_read_reg(APDS9306_MAIN_STATUS, &status) != NRF_SUCCESS)
        return false;
    return (status & APDS9306_ALS_DATA_STATUS) != 0;
}

static bool apds9306_read_als(uint32_t *als_data)
{
    uint8_t data[3];
    if (apds9306_read_regs(APDS9306_ALS_DATA_0, data, 3) != NRF_SUCCESS)
        return false;
    *als_data = (uint32_t)data[0]
              | ((uint32_t)data[1] << 8)
              | ((uint32_t)(data[2] & 0x0F) << 16);
    return true;
}

// Lux = (raw × 0.45) / (gain × integration_ms / 100)
// 18-bit/100ms, gain=1: lux = raw × 0.45 / 1 = raw × 0.45
// Integer: lux = (raw × 9) / 20  (0.45 = 9/20, no overflow for 18-bit max)
static uint32_t apds9306_get_lux(uint32_t als_data)
{
    return (als_data * 9) / 20;
}


// ============================================================
//                    PDM Microphone
// ============================================================

static void pdm_event_handler(nrfx_pdm_evt_t const * p_evt)
{
    if (p_evt->buffer_released != NULL)
    {
        // Skip first buffers to let PDM decimation filter settle
        if (m_pdm_skip_count < PDM_SKIP_BUFFERS)
        {
            m_pdm_skip_count++;
            goto next_buf;
        }

        int16_t *buf = (int16_t *)p_evt->buffer_released;

        // Sub-block DC removal: process in 64-sample chunks to track DC drift
        #define SUB_BLOCK 64
        int64_t total_sum_sq = 0;
        for (int b = 0; b < PDM_BUFFER_SIZE; b += SUB_BLOCK)
        {
            int32_t sum = 0;
            for (int i = b; i < b + SUB_BLOCK; i++)
                sum += (int32_t)buf[i];
            int32_t dc = sum / SUB_BLOCK;

            int64_t sub_sq = 0;
            for (int i = b; i < b + SUB_BLOCK; i++)
            {
                int32_t s = (int32_t)buf[i] - dc;
                sub_sq += s * s;
            }
            total_sum_sq += sub_sq;
            m_dbg_dc_offset = dc;  // last sub-block DC
        }
        m_sound_sum_sq += total_sum_sq / PDM_BUFFER_SIZE;
        m_sound_buf_count++;
    }
    next_buf:

    if (p_evt->buffer_requested)
    {
        m_pdm_buffer_idx = (m_pdm_buffer_idx + 1) % 2;
        nrfx_pdm_buffer_set(m_pdm_buffer[m_pdm_buffer_idx], PDM_BUFFER_SIZE);
    }
}

static void pdm_init_sensor(void)
{
    nrfx_pdm_config_t config = NRFX_PDM_DEFAULT_CONFIG(PDM_CLK_PIN, PDM_DIN_PIN);
    config.mode       = NRF_PDM_MODE_MONO;
    config.edge       = NRF_PDM_EDGE_LEFTRISING;  // T3902 SELECT=GND → RIGHT ch, sample on rising
    config.clock_freq = NRF_PDM_FREQ_1032K;
    config.gain_l     = 0x50;   // +20 dB max gain for speech-level pickup
    config.gain_r     = 0x50;

    ret_code_t err_code = nrfx_pdm_init(&config, pdm_event_handler);
    APP_ERROR_CHECK(err_code);
    NRF_LOG_INFO("PDM initialized");
}

// Integer log2 approximation: returns log2(x) * 256 (8.8 fixed-point)
static uint32_t ilog2_fixed(int64_t x)
{
    if (x <= 0) return 0;
    uint32_t msb = 0;
    int64_t tmp = x;
    while (tmp > 1) { tmp >>= 1; msb++; }
    int64_t power = ((int64_t)1 << msb);
    uint32_t frac = 0;
    if (msb > 0)
    {
        frac = (uint32_t)(((x - power) * 256) / power);
    }
    return (msb << 8) | (frac & 0xFF);
}

// dB SPL calibration from T3902 datasheet (DS-000357):
// Standard mode: sensitivity = -26 dBFS @ 94 dB SPL, AOP = 120 dB SPL
// nRF52 gain 0x50 = +20 dB → effective -6 dBFS @ 94 dB SPL
// RMS@94dB = 32767 * 10^(-6/20) / sqrt(2) = 11610
// mean_sq@94dB = 11610^2 = 134,792,100 → raw_dB = 81.3
// DB_SPL_OFFSET = 94 - 81.3 ≈ +13
// Note: clips at 100 dB SPL due to +20 dB gain
#define DB_SPL_OFFSET  13

static uint8_t compute_db(void)
{
    uint32_t count = m_sound_buf_count;
    if (count == 0) return 0;

    int64_t mean_sq = m_sound_sum_sq / count;

    m_sound_sum_sq   = 0;
    m_sound_buf_count = 0;

    m_dbg_mean_sq   = (int32_t)mean_sq;
    m_dbg_buf_count = (int32_t)count;

    if (mean_sq <= 0) return 0;

    uint32_t log2_fp = ilog2_fixed(mean_sq);
    int32_t raw_db = (int32_t)((log2_fp * 3010UL) / 256000UL);
    if (raw_db < 0)   raw_db = 0;
    if (raw_db > 120)  raw_db = 120;
    return (uint8_t)raw_db;
}


// ============================================================
//                    SAADC (Temperature)
// ============================================================

static void saadc_callback(nrf_drv_saadc_evt_t const * p_evt)
{
    (void)p_evt;
}

static void adc_init(void)
{
    ret_code_t err_code;

    nrf_saadc_channel_config_t temp_ch_config =
        NRF_DRV_SAADC_DEFAULT_CHANNEL_CONFIG_SE(ADC_AIN_TEMP);

    err_code = nrf_drv_saadc_init(NULL, saadc_callback);
    APP_ERROR_CHECK(err_code);

    err_code = nrf_drv_saadc_channel_init(ADC_CHANNEL_TEMP, &temp_ch_config);
    APP_ERROR_CHECK(err_code);

    nrf_saadc_channel_config_t vbat_ch_config =
        NRF_DRV_SAADC_DEFAULT_CHANNEL_CONFIG_SE(ADC_AIN_VBAT);
    err_code = nrf_drv_saadc_channel_init(ADC_CHANNEL_VBAT, &vbat_ch_config);
    APP_ERROR_CHECK(err_code);

    NRF_LOG_INFO("ADC init: Temp(AIN5), VBAT(AIN7)");
}

static int16_t adc_read_channel(uint8_t channel)
{
    ret_code_t err_code;
    nrf_saadc_value_t value;

    err_code = nrf_drv_saadc_sample_convert(channel, &value);
    if (err_code != NRF_SUCCESS)
    {
        NRF_LOG_ERROR("ADC ch%d read failed: 0x%x", channel, err_code);
        return 0;
    }
    return value;
}


// ============================================================
//                    PWM Haptic Motor
// ============================================================

#define HAPTIC_PWM_TOP 100   // 100 steps → 1% resolution

static void haptic_pwm_init(void)
{
    nrfx_pwm_config_t config = {
        .output_pins  = { GPIO_CTRL_PIN,
                          NRFX_PWM_PIN_NOT_USED,
                          NRFX_PWM_PIN_NOT_USED,
                          NRFX_PWM_PIN_NOT_USED },
        .irq_priority = 6,
        .base_clock   = NRF_PWM_CLK_1MHz,
        .count_mode   = NRF_PWM_MODE_UP,
        .top_value    = HAPTIC_PWM_TOP,
        .load_mode    = NRF_PWM_LOAD_COMMON,
        .step_mode    = NRF_PWM_STEP_AUTO
    };

    ret_code_t err_code = nrfx_pwm_init(&m_pwm0, &config, NULL);
    APP_ERROR_CHECK(err_code);
    NRF_LOG_INFO("PWM haptic init on P0.%d", GPIO_CTRL_PIN);
}

static void haptic_start(void)
{
    nrfx_pwm_simple_playback(&m_pwm0, &m_haptic_seq_100, 1,
                              NRFX_PWM_FLAG_LOOP);
}

static void haptic_stop(void)
{
    nrfx_pwm_stop(&m_pwm0, false);
    nrf_gpio_pin_clear(GPIO_CTRL_PIN);
}


// ============================================================
//                    TWI (I2C) Init
// ============================================================

static void twi_init(void)
{
    nrfx_twi_config_t twi_config = {
        .scl                = TWI_SCL_PIN,
        .sda                = TWI_SDA_PIN,
        .frequency          = NRF_TWI_FREQ_100K,
        .interrupt_priority = APP_IRQ_PRIORITY_MID,
        .hold_bus_uninit    = false,
    };

    ret_code_t err_code = nrfx_twi_init(&m_twi, &twi_config, NULL, NULL);
    APP_ERROR_CHECK(err_code);
    nrfx_twi_enable(&m_twi);
    NRF_LOG_INFO("TWI init: SCL=P0.%d, SDA=P0.%d", TWI_SCL_PIN, TWI_SDA_PIN);
}


// ============================================================
//                    LED & BLE Service
// ============================================================

static void leds_init(void)
{
    // H0S1: high-drive sink for active-low LEDs — all off at boot, BLE controls them
    nrf_gpio_cfg(LED_1_PIN, NRF_GPIO_PIN_DIR_OUTPUT, NRF_GPIO_PIN_INPUT_DISCONNECT,
                 NRF_GPIO_PIN_NOPULL, NRF_GPIO_PIN_H0S1, NRF_GPIO_PIN_NOSENSE);
    nrf_gpio_cfg(LED_2_PIN, NRF_GPIO_PIN_DIR_OUTPUT, NRF_GPIO_PIN_INPUT_DISCONNECT,
                 NRF_GPIO_PIN_NOPULL, NRF_GPIO_PIN_H0S1, NRF_GPIO_PIN_NOSENSE);
    nrf_gpio_cfg(LED_3_PIN, NRF_GPIO_PIN_DIR_OUTPUT, NRF_GPIO_PIN_INPUT_DISCONNECT,
                 NRF_GPIO_PIN_NOPULL, NRF_GPIO_PIN_H0S1, NRF_GPIO_PIN_NOSENSE);
    led_off(LED_1_PIN);
    led_off(LED_2_PIN);
    led_off(LED_3_PIN);

    // VBUSPROBE_EN stays HIGH always — keeps sense circuit powered so P0.30 tracks VBUS
    nrf_gpio_cfg_output(VBUSPROBE_EN_PIN);
    nrf_gpio_pin_set(VBUSPROBE_EN_PIN);
    // VBATPROBE_EN — toggled LOW/HIGH per read (PNP switch)
    nrf_gpio_cfg_output(VBATPROBE_EN_PIN);
    nrf_gpio_pin_set(VBATPROBE_EN_PIN);

    // Boost EN — LOW at boot (no magnet assumed)
    nrf_gpio_cfg_output(BOOST_EN_PIN);
    nrf_gpio_pin_clear(BOOST_EN_PIN);
}

// LED event timer callbacks — turn off LED after 3s blink
static void hall_led_timer_handler(void *p_context)  { led_off(LED_1_PIN); }
static void vbus_led_timer_handler(void *p_context)  { led_off(LED_2_PIN); }

// ============================================================
//                    Hall Sensor (GPIOTE interrupt)
// ============================================================

static void hall_gpiote_handler(nrf_drv_gpiote_pin_t pin, nrf_gpiote_polarity_t action)
{
    m_hall_event = true;  // set flag, handled in main loop
}

static void hall_sensor_init(void)
{
    ret_code_t err_code = nrf_drv_gpiote_init();
    APP_ERROR_CHECK(err_code);

    // Low-power PORT sense, both edges, internal pull-up
    nrf_drv_gpiote_in_config_t config = GPIOTE_CONFIG_IN_SENSE_TOGGLE(false);
    config.pull = NRF_GPIO_PIN_PULLUP;

    err_code = nrf_drv_gpiote_in_init(HALL_PIN, &config, hall_gpiote_handler);
    APP_ERROR_CHECK(err_code);
    nrf_drv_gpiote_in_event_enable(HALL_PIN, true);
    NRF_LOG_INFO("Hall sensor init on P0.%d (GPIOTE IRQ)", HALL_PIN);
}

// ============================================================
//                    VBUS Detect (GPIOTE interrupt)
// ============================================================

static void vbus_gpiote_handler(nrf_drv_gpiote_pin_t pin, nrf_gpiote_polarity_t action)
{
    m_vbus_event = true;
}

static void vbus_detect_init(void)
{
    // GPIOTE already initialized by hall_sensor_init — just add this pin
    nrf_drv_gpiote_in_config_t config = GPIOTE_CONFIG_IN_SENSE_TOGGLE(false);
    config.pull = NRF_GPIO_PIN_NOPULL;

    ret_code_t err_code = nrf_drv_gpiote_in_init(VBUS_DETECT_PIN, &config, vbus_gpiote_handler);
    APP_ERROR_CHECK(err_code);
    nrf_drv_gpiote_in_event_enable(VBUS_DETECT_PIN, true);
    NRF_LOG_INFO("VBUS detect init on P0.%d (GPIOTE IRQ)", VBUS_DETECT_PIN);
}

static void timers_init(void)
{
    ret_code_t err_code = app_timer_init();
    APP_ERROR_CHECK(err_code);
}


static void gap_params_init(void)
{
    ret_code_t              err_code;
    ble_gap_conn_params_t   gap_conn_params;
    ble_gap_conn_sec_mode_t sec_mode;

    BLE_GAP_CONN_SEC_MODE_SET_OPEN(&sec_mode);

    err_code = sd_ble_gap_device_name_set(&sec_mode,
                                          (const uint8_t *)DEVICE_NAME,
                                          strlen(DEVICE_NAME));
    APP_ERROR_CHECK(err_code);

    memset(&gap_conn_params, 0, sizeof(gap_conn_params));
    gap_conn_params.min_conn_interval = MIN_CONN_INTERVAL;
    gap_conn_params.max_conn_interval = MAX_CONN_INTERVAL;
    gap_conn_params.slave_latency     = SLAVE_LATENCY;
    gap_conn_params.conn_sup_timeout  = CONN_SUP_TIMEOUT;

    err_code = sd_ble_gap_ppcp_set(&gap_conn_params);
    APP_ERROR_CHECK(err_code);
}


static void gatt_init(void)
{
    ret_code_t err_code = nrf_ble_gatt_init(&m_gatt, NULL);
    APP_ERROR_CHECK(err_code);
}


static void led_ctrl_handle(uint8_t cmd)
{
    switch (cmd)
    {
        case CMD_LED1_OFF: led_off(LED_1_PIN); NRF_LOG_INFO("LED1 OFF"); break;
        case CMD_LED1_ON:  led_on(LED_1_PIN);  NRF_LOG_INFO("LED1 ON");  break;
        case CMD_LED2_OFF: led_off(LED_2_PIN); NRF_LOG_INFO("LED2 OFF"); break;
        case CMD_LED2_ON:  led_on(LED_2_PIN);  NRF_LOG_INFO("LED2 ON");  break;
        case CMD_LED3_OFF: led_off(LED_3_PIN); NRF_LOG_INFO("LED3 OFF"); break;
        case CMD_LED3_ON:  led_on(LED_3_PIN);  NRF_LOG_INFO("LED3 ON");  break;
        default:
            NRF_LOG_WARNING("Unknown LED cmd: 0x%02X", cmd);
            break;
    }
}


// Add a read+notify characteristic to the service
static void add_sensor_char(uint16_t uuid, uint8_t max_len,
                            ble_gatts_char_handles_t *p_handles)
{
    ret_code_t err_code;
    ble_gatts_char_md_t char_md;
    ble_gatts_attr_t    attr;
    ble_gatts_attr_md_t attr_md;
    ble_gatts_attr_md_t cccd_md;
    ble_uuid_t          char_uuid;

    // CCCD metadata (needed for notify)
    memset(&cccd_md, 0, sizeof(cccd_md));
    BLE_GAP_CONN_SEC_MODE_SET_OPEN(&cccd_md.read_perm);
    BLE_GAP_CONN_SEC_MODE_SET_OPEN(&cccd_md.write_perm);
    cccd_md.vloc = BLE_GATTS_VLOC_STACK;

    memset(&char_md, 0, sizeof(char_md));
    char_md.char_props.read   = 1;
    char_md.char_props.notify = 1;
    char_md.p_cccd_md         = &cccd_md;

    memset(&attr_md, 0, sizeof(attr_md));
    BLE_GAP_CONN_SEC_MODE_SET_OPEN(&attr_md.read_perm);
    attr_md.vloc = BLE_GATTS_VLOC_STACK;

    char_uuid.uuid = uuid;
    char_uuid.type = BLE_UUID_TYPE_BLE;

    uint8_t init_value[2] = {0, 0};

    memset(&attr, 0, sizeof(attr));
    attr.p_uuid    = &char_uuid;
    attr.p_attr_md = &attr_md;
    attr.init_len  = max_len;
    attr.init_offs = 0;
    attr.max_len   = max_len;
    attr.p_value   = init_value;

    err_code = sd_ble_gatts_characteristic_add(m_service_handle,
                                               &char_md,
                                               &attr,
                                               p_handles);
    APP_ERROR_CHECK(err_code);
}


// Add a read+write characteristic for power profiling (1 byte: 0x01=ON, 0x00=OFF)
static void add_profile_char(uint16_t uuid, ble_gatts_char_handles_t *p_handles)
{
    ret_code_t err_code;
    ble_gatts_char_md_t char_md;
    ble_gatts_attr_t    attr;
    ble_gatts_attr_md_t attr_md;
    ble_uuid_t          char_uuid;

    memset(&char_md, 0, sizeof(char_md));
    char_md.char_props.read          = 1;
    char_md.char_props.write         = 1;
    char_md.char_props.write_wo_resp = 1;

    memset(&attr_md, 0, sizeof(attr_md));
    BLE_GAP_CONN_SEC_MODE_SET_OPEN(&attr_md.read_perm);
    BLE_GAP_CONN_SEC_MODE_SET_OPEN(&attr_md.write_perm);
    attr_md.vloc = BLE_GATTS_VLOC_STACK;

    char_uuid.uuid = uuid;
    char_uuid.type = BLE_UUID_TYPE_BLE;

    uint8_t init_value = 0x01; // default: enabled

    memset(&attr, 0, sizeof(attr));
    attr.p_uuid    = &char_uuid;
    attr.p_attr_md = &attr_md;
    attr.init_len  = 1;
    attr.init_offs = 0;
    attr.max_len   = 1;
    attr.p_value   = &init_value;

    err_code = sd_ble_gatts_characteristic_add(m_service_handle,
                                               &char_md,
                                               &attr,
                                               p_handles);
    APP_ERROR_CHECK(err_code);
}


// ============================================================
//                    Power Profiling Enable/Disable
// ============================================================

static void prof_saadc_disable(void)
{
    if (!m_saadc_enabled) return;
    nrf_drv_saadc_uninit();
    m_saadc_enabled = false;
    NRF_LOG_INFO("PROF: SAADC disabled");
}

static void prof_saadc_enable(void)
{
    if (m_saadc_enabled) return;
    adc_init();
    m_saadc_enabled = true;
    NRF_LOG_INFO("PROF: SAADC enabled");
}

static void prof_light_disable(void)
{
    if (!m_light_enabled) return;
    nrfx_twi_enable(&m_twi);                       // re-enable to send standby command
    apds9306_write_reg(APDS9306_MAIN_CTRL, 0x00);  // standby
    nrfx_twi_uninit(&m_twi);
    m_light_enabled = false;
    NRF_LOG_INFO("PROF: Light disabled");
}

static void prof_light_enable(void)
{
    if (m_light_enabled) return;
    twi_init();
    apds9306_init();
    nrfx_twi_disable(&m_twi);  // leave disabled between reads
    m_light_enabled = true;
    NRF_LOG_INFO("PROF: Light enabled");
}

static void prof_mic_disable(void)
{
    if (!m_mic_enabled) return;
    nrfx_pdm_stop();    // safe to call even if already stopped
    nrfx_pdm_uninit();
    m_sound_sum_sq    = 0;
    m_sound_buf_count = 0;
    m_mic_enabled = false;
    NRF_LOG_INFO("PROF: Mic disabled");
}

static void prof_mic_enable(void)
{
    if (m_mic_enabled) return;
    nrf_gpio_cfg_output(PDM_SELECT_PIN);
    nrf_gpio_pin_clear(PDM_SELECT_PIN);
    pdm_init_sensor();
    // PDM started on-demand inside sensor_timer_handler
    m_mic_enabled = true;
    NRF_LOG_INFO("PROF: Mic enabled");
}

static void prof_all_disable(void)
{
    led_off(LED_1_PIN);
    led_off(LED_2_PIN);
    led_off(LED_3_PIN);
    app_timer_stop(m_sensor_timer);
    prof_saadc_disable();
    prof_light_disable();
    prof_mic_disable();
    NRF_LOG_INFO("PROF: ALL disabled");
}

static void prof_all_enable(void)
{
    prof_saadc_enable();
    prof_light_enable();
    prof_mic_enable();
    app_timer_start(m_sensor_timer, SENSOR_READ_INTERVAL, NULL);
    NRF_LOG_INFO("PROF: ALL enabled");
}


static void led_service_init(void)
{
    ret_code_t    err_code;
    ble_uuid_t    service_uuid;
    ble_uuid_t    char_uuid;

    service_uuid.uuid = CUSTOM_SERVICE_UUID;
    service_uuid.type = BLE_UUID_TYPE_BLE;

    err_code = sd_ble_gatts_service_add(BLE_GATTS_SRVC_TYPE_PRIMARY,
                                        &service_uuid,
                                        &m_service_handle);
    APP_ERROR_CHECK(err_code);

    // LED control characteristic (write)
    ble_gatts_char_md_t char_md;
    ble_gatts_attr_t    attr;
    ble_gatts_attr_md_t attr_md;

    memset(&char_md, 0, sizeof(char_md));
    char_md.char_props.write         = 1;
    char_md.char_props.write_wo_resp = 1;

    memset(&attr_md, 0, sizeof(attr_md));
    BLE_GAP_CONN_SEC_MODE_SET_OPEN(&attr_md.read_perm);
    BLE_GAP_CONN_SEC_MODE_SET_OPEN(&attr_md.write_perm);
    attr_md.vloc = BLE_GATTS_VLOC_STACK;

    char_uuid.uuid = LED_CTRL_CHAR_UUID;
    char_uuid.type = BLE_UUID_TYPE_BLE;

    memset(&attr, 0, sizeof(attr));
    attr.p_uuid    = &char_uuid;
    attr.p_attr_md = &attr_md;
    attr.init_len  = 1;
    attr.init_offs = 0;
    attr.max_len   = 1;

    uint8_t init_value = 0;
    attr.p_value = &init_value;

    err_code = sd_ble_gatts_characteristic_add(m_service_handle,
                                               &char_md,
                                               &attr,
                                               &m_led_ctrl_handles);
    APP_ERROR_CHECK(err_code);

    // Sensor characteristics (read + notify)
    add_sensor_char(TEMP_CHAR_UUID, 1, &m_temp_char_handles);  // int8 (°C)
    add_sensor_char(LUX_CHAR_UUID,  2, &m_lux_char_handles);   // uint16 (lux/2)
    add_sensor_char(DB_CHAR_UUID,   1, &m_db_char_handles);    // uint8 (dB)

    // Power profiling characteristics (read+write, 0x01=ON, 0x00=OFF)
    add_profile_char(PROF_LED1_CHAR_UUID,  &m_prof_led1_handles);
    add_profile_char(PROF_LED2_CHAR_UUID,  &m_prof_led2_handles);
    add_profile_char(PROF_LED3_CHAR_UUID,  &m_prof_led3_handles);
    add_profile_char(PROF_TEMP_CHAR_UUID,  &m_prof_temp_handles);
    add_profile_char(PROF_LIGHT_CHAR_UUID, &m_prof_light_handles);
    add_profile_char(PROF_MIC_CHAR_UUID,   &m_prof_mic_handles);
    add_profile_char(PROF_ALL_CHAR_UUID,   &m_prof_all_handles);

    // GPIO control characteristic (write, 0x01=ON, 0x00=OFF for P0.13)
    add_profile_char(GPIO_CTRL_CHAR_UUID, &m_gpio_ctrl_handles);
}


static void nrf_qwr_error_handler(uint32_t nrf_error)
{
    APP_ERROR_HANDLER(nrf_error);
}


static void services_init(void)
{
    ret_code_t         err_code;
    nrf_ble_qwr_init_t qwr_init = {0};

    qwr_init.error_handler = nrf_qwr_error_handler;
    err_code = nrf_ble_qwr_init(&m_qwr, &qwr_init);
    APP_ERROR_CHECK(err_code);

    led_service_init();
}


static void advertising_init(void)
{
    ret_code_t    err_code;
    ble_advdata_t advdata;
    ble_advdata_t srdata;

    ble_uuid_t adv_uuids[] = {{CUSTOM_SERVICE_UUID, BLE_UUID_TYPE_BLE}};

    memset(&advdata, 0, sizeof(advdata));
    advdata.name_type          = BLE_ADVDATA_FULL_NAME;
    advdata.include_appearance = true;
    advdata.flags              = BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE;

    memset(&srdata, 0, sizeof(srdata));
    srdata.uuids_complete.uuid_cnt = sizeof(adv_uuids) / sizeof(adv_uuids[0]);
    srdata.uuids_complete.p_uuids  = adv_uuids;

    err_code = ble_advdata_encode(&advdata, m_adv_data.adv_data.p_data, &m_adv_data.adv_data.len);
    APP_ERROR_CHECK(err_code);

    err_code = ble_advdata_encode(&srdata, m_adv_data.scan_rsp_data.p_data, &m_adv_data.scan_rsp_data.len);
    APP_ERROR_CHECK(err_code);

    ble_gap_adv_params_t adv_params;
    memset(&adv_params, 0, sizeof(adv_params));
    adv_params.primary_phy     = BLE_GAP_PHY_1MBPS;
    adv_params.duration        = APP_ADV_DURATION;
    adv_params.properties.type = BLE_GAP_ADV_TYPE_CONNECTABLE_SCANNABLE_UNDIRECTED;
    adv_params.p_peer_addr     = NULL;
    adv_params.filter_policy   = BLE_GAP_ADV_FP_ANY;
    adv_params.interval        = APP_ADV_INTERVAL;

    err_code = sd_ble_gap_adv_set_configure(&m_adv_handle, &m_adv_data, &adv_params);
    APP_ERROR_CHECK(err_code);
}


static void on_conn_params_evt(ble_conn_params_evt_t * p_evt)
{
    ret_code_t err_code;
    if (p_evt->evt_type == BLE_CONN_PARAMS_EVT_FAILED)
    {
        err_code = sd_ble_gap_disconnect(m_conn_handle, BLE_HCI_CONN_INTERVAL_UNACCEPTABLE);
        APP_ERROR_CHECK(err_code);
    }
}


static void conn_params_error_handler(uint32_t nrf_error)
{
    APP_ERROR_HANDLER(nrf_error);
}


static void conn_params_init(void)
{
    ret_code_t             err_code;
    ble_conn_params_init_t cp_init;

    memset(&cp_init, 0, sizeof(cp_init));
    cp_init.p_conn_params                  = NULL;
    cp_init.first_conn_params_update_delay = FIRST_CONN_PARAMS_UPDATE_DELAY;
    cp_init.next_conn_params_update_delay  = NEXT_CONN_PARAMS_UPDATE_DELAY;
    cp_init.max_conn_params_update_count   = MAX_CONN_PARAMS_UPDATE_COUNT;
    cp_init.start_on_notify_cccd_handle    = BLE_GATT_HANDLE_INVALID;
    cp_init.disconnect_on_fail             = false;
    cp_init.evt_handler                    = on_conn_params_evt;
    cp_init.error_handler                  = conn_params_error_handler;

    err_code = ble_conn_params_init(&cp_init);
    APP_ERROR_CHECK(err_code);
}


static void advertising_start(void)
{
    ret_code_t err_code;
    err_code = sd_ble_gap_adv_start(m_adv_handle, APP_BLE_CONN_CFG_TAG);
    APP_ERROR_CHECK(err_code);
}


// ============================================================
//                    Sensor Read + BLE Update
// ============================================================

static void sensor_notify(ble_gatts_char_handles_t *p_handles,
                          uint8_t *p_data, uint16_t len)
{
    // Update the stored value
    ble_gatts_value_t gatts_value;
    memset(&gatts_value, 0, sizeof(gatts_value));
    gatts_value.len     = len;
    gatts_value.p_value = p_data;
    sd_ble_gatts_value_set(m_conn_handle, p_handles->value_handle, &gatts_value);

    // Send notification if connected
    if (m_conn_handle != BLE_CONN_HANDLE_INVALID)
    {
        ble_gatts_hvx_params_t hvx = {0};
        hvx.handle = p_handles->value_handle;
        hvx.type   = BLE_GATT_HVX_NOTIFICATION;
        hvx.p_len  = &len;
        hvx.p_data = p_data;
        sd_ble_gatts_hvx(m_conn_handle, &hvx);
    }
}

static void sensor_timer_handler(void * p_context)
{
    int8_t   temp_c     = 0;
    uint16_t lux_ble    = 0;
    uint8_t  db_val     = 0;
    int32_t  vbat_actual = 0;

    // Read temperature (MCP9700T on P0.29)
    if (m_saadc_enabled)
    {
        int16_t adc_raw = adc_read_channel(ADC_CHANNEL_TEMP);
        int32_t mv = (adc_raw * 3600) / 1024;
        temp_c = (int8_t)((mv - 500) / 10);
    }

    // Read light sensor (APDS-9306) — enable TWI only for the read
    if (m_light_enabled)
    {
        nrfx_twi_enable(&m_twi);
        if (apds9306_data_ready())
        {
            uint32_t als_raw;
            if (apds9306_read_als(&als_raw))
            {
                uint32_t lux_full = apds9306_get_lux(als_raw);
                uint32_t half = lux_full / 2;
                lux_ble = (half > 65535) ? 65535 : (uint16_t)half;
            }
        }
        nrfx_twi_disable(&m_twi);
    }

    // Start PDM, collect ~150ms of samples, compute dB, then stop
    if (m_mic_enabled)
    {
        m_sound_sum_sq    = 0;
        m_sound_buf_count = 0;
        m_pdm_skip_count  = 0;
        m_pdm_buffer_idx  = 0;
        nrfx_pdm_start();
        nrf_delay_ms(200);   // ~50ms settle + ~150ms measurement
        db_val = compute_db();
        nrfx_pdm_stop();
    }


    // VBAT probe
    if (m_saadc_enabled)
    {
        nrf_gpio_pin_clear(VBATPROBE_EN_PIN);
        nrf_delay_us(100);
        int16_t vbat_raw = adc_read_channel(ADC_CHANNEL_VBAT);
        nrf_gpio_pin_set(VBATPROBE_EN_PIN);
        int32_t vbat_mv = ((int32_t)vbat_raw * 3600) / 1024;
        vbat_actual = vbat_mv * 2;
    }

    NRF_LOG_INFO("T:%dC L:%dlux S:%ddB B:%dmV", temp_c, lux_ble, db_val, vbat_actual);

    // Update BLE characteristics + notify
    sensor_notify(&m_temp_char_handles, (uint8_t *)&temp_c, 1);
    sensor_notify(&m_lux_char_handles,  (uint8_t *)&lux_ble, 2);
    sensor_notify(&m_db_char_handles,   &db_val, 1);
}


// ============================================================
//                    BLE Event Handler
// ============================================================

static void ble_evt_handler(ble_evt_t const * p_ble_evt, void * p_context)
{
    ret_code_t err_code;

    switch (p_ble_evt->header.evt_id)
    {
        case BLE_GAP_EVT_CONNECTED:
            NRF_LOG_INFO("Connected");
            m_conn_handle = p_ble_evt->evt.gap_evt.conn_handle;
            err_code = nrf_ble_qwr_conn_handle_assign(&m_qwr, m_conn_handle);
            APP_ERROR_CHECK(err_code);
            break;

        case BLE_GAP_EVT_DISCONNECTED:
            NRF_LOG_INFO("Disconnected");
            m_conn_handle = BLE_CONN_HANDLE_INVALID;
            prof_all_enable();  // restore all peripherals
            led_off(LED_1_PIN);
            led_off(LED_2_PIN);
            led_off(LED_3_PIN);
            advertising_start();
            break;

        case BLE_GAP_EVT_SEC_PARAMS_REQUEST:
            err_code = sd_ble_gap_sec_params_reply(m_conn_handle,
                                                   BLE_GAP_SEC_STATUS_PAIRING_NOT_SUPP,
                                                   NULL, NULL);
            APP_ERROR_CHECK(err_code);
            break;

        case BLE_GAP_EVT_PHY_UPDATE_REQUEST:
        {
            ble_gap_phys_t const phys =
            {
                .rx_phys = BLE_GAP_PHY_AUTO,
                .tx_phys = BLE_GAP_PHY_AUTO,
            };
            err_code = sd_ble_gap_phy_update(p_ble_evt->evt.gap_evt.conn_handle, &phys);
            APP_ERROR_CHECK(err_code);
        } break;

        case BLE_GATTS_EVT_SYS_ATTR_MISSING:
            err_code = sd_ble_gatts_sys_attr_set(m_conn_handle, NULL, 0, 0);
            APP_ERROR_CHECK(err_code);
            break;

        case BLE_GATTC_EVT_TIMEOUT:
            err_code = sd_ble_gap_disconnect(p_ble_evt->evt.gattc_evt.conn_handle,
                                             BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
            APP_ERROR_CHECK(err_code);
            break;

        case BLE_GATTS_EVT_TIMEOUT:
            err_code = sd_ble_gap_disconnect(p_ble_evt->evt.gatts_evt.conn_handle,
                                             BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
            APP_ERROR_CHECK(err_code);
            break;

        case BLE_GATTS_EVT_WRITE:
        {
            ble_gatts_evt_write_t const * p_evt_write = &p_ble_evt->evt.gatts_evt.params.write;
            uint16_t handle = p_evt_write->handle;
            if (handle == m_led_ctrl_handles.value_handle && p_evt_write->len == 1)
            {
                led_ctrl_handle(p_evt_write->data[0]);
            }
            else if (p_evt_write->len == 1)
            {
                uint8_t val = p_evt_write->data[0];
                if (handle == m_prof_led1_handles.value_handle)
                    val ? led_on(LED_1_PIN) : led_off(LED_1_PIN);
                else if (handle == m_prof_led2_handles.value_handle)
                    val ? led_on(LED_2_PIN) : led_off(LED_2_PIN);
                else if (handle == m_prof_led3_handles.value_handle)
                    val ? led_on(LED_3_PIN) : led_off(LED_3_PIN);
                else if (handle == m_prof_temp_handles.value_handle)
                    val ? prof_saadc_enable() : prof_saadc_disable();
                else if (handle == m_prof_light_handles.value_handle)
                    val ? prof_light_enable() : prof_light_disable();
                else if (handle == m_prof_mic_handles.value_handle)
                    val ? prof_mic_enable() : prof_mic_disable();
                else if (handle == m_prof_all_handles.value_handle)
                    val ? prof_all_enable() : prof_all_disable();
                else if (handle == m_gpio_ctrl_handles.value_handle)
                {
                    val ? haptic_start() : haptic_stop();
                    NRF_LOG_INFO("Haptic %s", val ? "ON" : "OFF");
                }
            }
        } break;

        default:
            break;
    }
}


static void ble_stack_init(void)
{
    ret_code_t err_code;

    err_code = nrf_sdh_enable_request();
    APP_ERROR_CHECK(err_code);

    uint32_t ram_start = 0;
    err_code = nrf_sdh_ble_default_cfg_set(APP_BLE_CONN_CFG_TAG, &ram_start);
    APP_ERROR_CHECK(err_code);

    err_code = nrf_sdh_ble_enable(&ram_start);
    APP_ERROR_CHECK(err_code);

    NRF_SDH_BLE_OBSERVER(m_ble_observer, APP_BLE_OBSERVER_PRIO, ble_evt_handler, NULL);
}


static void log_init(void)
{
    ret_code_t err_code = NRF_LOG_INIT(NULL);
    APP_ERROR_CHECK(err_code);
    NRF_LOG_DEFAULT_BACKENDS_INIT();
}


static void power_management_init(void)
{
    ret_code_t err_code = nrf_pwr_mgmt_init();
    APP_ERROR_CHECK(err_code);
}


static void idle_state_handle(void)
{
    if (m_hall_event)
    {
        m_hall_event = false;
        bool magnet = (nrf_gpio_pin_read(HALL_PIN) == 0);  // LOW = magnet present
        led_on(LED_1_PIN);  // Green blink 3s
        app_timer_start(m_hall_led_timer, APP_TIMER_TICKS(3000), NULL);
        NRF_LOG_INFO("Hall: magnet %s", magnet ? "DETECTED" : "REMOVED");
        // Boost EN follows magnet state
        if (magnet)
            nrf_gpio_pin_set(BOOST_EN_PIN);    // magnet present → boost ON
        else
            nrf_gpio_pin_clear(BOOST_EN_PIN);  // magnet removed → boost OFF
    }
    if (m_vbus_event)
    {
        m_vbus_event = false;
        bool connected = (nrf_gpio_pin_read(VBUS_DETECT_PIN) == 1);
        led_on(LED_2_PIN);  // Blue blink 3s
        app_timer_start(m_vbus_led_timer, APP_TIMER_TICKS(3000), NULL);
        NRF_LOG_INFO("VBUS: %s", connected ? "CONNECTED" : "DISCONNECTED");
    }
    if (NRF_LOG_PROCESS() == false)
    {
        nrf_pwr_mgmt_run();
    }
}


int main(void)
{
    log_init();
    NRF_LOG_INFO("=== Boot start ===");
    NRF_LOG_FLUSH();
    leds_init();

    NRF_LOG_INFO("1-timers"); NRF_LOG_FLUSH();
    timers_init();
    NRF_LOG_INFO("2-pwr"); NRF_LOG_FLUSH();
    power_management_init();
    NRF_LOG_INFO("3-ble_stack"); NRF_LOG_FLUSH();
    ble_stack_init();
    NRF_LOG_INFO("4-gap"); NRF_LOG_FLUSH();
    gap_params_init();
    NRF_LOG_INFO("5-gatt"); NRF_LOG_FLUSH();
    gatt_init();
    NRF_LOG_INFO("6-services"); NRF_LOG_FLUSH();
    services_init();
    NRF_LOG_INFO("7-adv_init"); NRF_LOG_FLUSH();
    advertising_init();
    NRF_LOG_INFO("8-conn_params"); NRF_LOG_FLUSH();
    conn_params_init();

    // Hall sensor GPIOTE interrupt
    hall_sensor_init();
    // VBUS detect GPIOTE interrupt (GPIOTE already init'd by hall)
    vbus_detect_init();

    // PWM haptic motor on P0.13
    haptic_pwm_init();

    // Initialize sensor hardware
    NRF_LOG_INFO("9-sensors"); NRF_LOG_FLUSH();
    adc_init();
    twi_init();
    apds9306_init();

    // TWI is left disabled between reads — APDS9306 measures autonomously
    nrfx_twi_disable(&m_twi);

    // PDM mic: drive SELECT low for L-channel mono
    nrf_gpio_cfg_output(PDM_SELECT_PIN);
    nrf_gpio_pin_clear(PDM_SELECT_PIN);
    pdm_init_sensor();

    // PDM started on-demand inside sensor_timer_handler to save power

    // Create timers
    ret_code_t err_code;
    err_code = app_timer_create(&m_sensor_timer, APP_TIMER_MODE_REPEATED, sensor_timer_handler);
    APP_ERROR_CHECK(err_code);
    err_code = app_timer_create(&m_hall_led_timer, APP_TIMER_MODE_SINGLE_SHOT, hall_led_timer_handler);
    APP_ERROR_CHECK(err_code);
    err_code = app_timer_create(&m_vbus_led_timer, APP_TIMER_MODE_SINGLE_SHOT, vbus_led_timer_handler);
    APP_ERROR_CHECK(err_code);

    err_code = app_timer_start(m_sensor_timer, SENSOR_READ_INTERVAL, NULL);
    APP_ERROR_CHECK(err_code);

    NRF_LOG_INFO("BLE Blinky + Sensors started.");
    NRF_LOG_FLUSH();
    advertising_start();

    for (;;)
    {
        idle_state_handle();
    }
}
