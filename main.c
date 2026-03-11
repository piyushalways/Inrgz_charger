/**
 * Smart Charger Firmware
 *
 * Combines:
 *  - BLE with authentication service and LED Button Service
 *  - APDS-9306 ambient light sensor (lux) via I2C
 *  - PDM microphone converted to decibel level
 *
 * Sensor data (lux + dB) is logged to console (RTT) and
 * transmitted over BLE via a custom Sensor Service.
 */

#include <stdint.h>
#include <string.h>
// #include <math.h>  // Removed: using integer-only math to drop libm dependency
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
#include "app_button.h"
// #include "ble_lbs.h"  // LBS commented out: no physical button/LED on real PCB
#include "nrf_ble_gatt.h"
#include "nrf_ble_qwr.h"
#include "nrf_pwr_mgmt.h"
#include "nrfx_twi.h"
#include "nrfx_pdm.h"
#include "nrf_delay.h"
#include "nrf_gpio.h"
#include "nrf_drv_gpiote.h"
#include "nrf_drv_saadc.h"
#include "nrf_fstorage.h"
#include "nrf_fstorage_sd.h"
#include "nrfx_pwm.h"

#include "nrf_log.h"
#include "nrf_log_ctrl.h"
#include "nrf_log_default_backends.h"


// ==================== BLE Defines ====================
#define ADVERTISING_LED                 BSP_BOARD_LED_0
#define CONNECTED_LED                   BSP_BOARD_LED_1
#define LEDBUTTON_LED                   BSP_BOARD_LED_2
#define LEDBUTTON_BUTTON                BSP_BUTTON_2

#define DEVICE_NAME                     "DUSQ_CHARGER"

#define APP_BLE_OBSERVER_PRIO           3
#define APP_BLE_CONN_CFG_TAG            1

#define APP_ADV_INTERVAL_FAST           64      // 40ms (fast mode on trigger)
#define APP_ADV_INTERVAL_SLOW           3200    // 2s (low power default)
#define APP_ADV_DURATION                BLE_GAP_ADV_TIMEOUT_GENERAL_UNLIMITED

#define MIN_CONN_INTERVAL               MSEC_TO_UNITS(100, UNIT_1_25_MS)
#define MAX_CONN_INTERVAL               MSEC_TO_UNITS(200, UNIT_1_25_MS)
#define SLAVE_LATENCY                   0
#define CONN_SUP_TIMEOUT                MSEC_TO_UNITS(4000, UNIT_10_MS)

#define FIRST_CONN_PARAMS_UPDATE_DELAY  APP_TIMER_TICKS(20000)
#define NEXT_CONN_PARAMS_UPDATE_DELAY   APP_TIMER_TICKS(5000)
#define MAX_CONN_PARAMS_UPDATE_COUNT    3

#define BUTTON_DETECTION_DELAY          APP_TIMER_TICKS(50)
#define DEAD_BEEF                       0xDEADBEEF

#define AUTH_TIMEOUT_INTERVAL           APP_TIMER_TICKS(30000)
#define FIXED_AUTH_ID                   000000

// Custom UUID base (shared by auth + sensor services)
#define CUSTOM_UUID_BASE                {0x23, 0xD1, 0xBC, 0xEA, 0x5F, 0x78, 0x23, 0x15, \
                                         0xDE, 0xEF, 0x12, 0x12, 0x00, 0x00, 0x00, 0x00}
#define AUTH_SERVICE_UUID               0x1523
#define AUTH_CHAR_UUID                  0x1524

// Sensor Service UUIDs (same base)
#define SENSOR_SERVICE_UUID             0x1525
#define LUX_CHAR_UUID                   0x1526
#define DB_CHAR_UUID                    0x1527
#define TEMP_CHAR_UUID                  0x1530

// Flash Data Service UUIDs (same base)
#define FLASH_DATA_SERVICE_UUID         0x1528
#define FLASH_COUNT_CHAR_UUID           0x1529
#define FLASH_TRANSFER_CHAR_UUID        0x152A
#define FLASH_RECORD_CHAR_UUID          0x152B
#define FLASH_TIMESYNC_CHAR_UUID        0x152C


// ==================== Sensor Defines ====================
// APDS-9306 I2C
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
#define APDS9306_GAIN_3X        0x01
#define APDS9306_ALS_DATA_STATUS (1 << 3)

// TWI (I2C) pins for light sensor
#define TWI_SCL_PIN             27
#define TWI_SDA_PIN             26

// PDM Microphone pins
#define PDM_CLK_PIN             7
#define PDM_DIN_PIN             8

// PDM buffer size (samples per buffer)
#define PDM_BUFFER_SIZE         256

// Sensor read interval (60s)
#define SENSOR_READ_INTERVAL    APP_TIMER_TICKS(60000)

// PDM pre-wake: start PDM 300ms before sensor read to fill buffer
#define PDM_PREWAKE_INTERVAL    APP_TIMER_TICKS(59700)  // 60s - 300ms

// GPIO interrupt pin (hall sensor)
#define GPIO_INT_PIN            28

// USB cable detection pin
#define USB_DETECT_PIN          30

// ADC channel 0: MCP9700 temperature sensor (P0.29 = AIN5)
#define ADC_CHANNEL_TEMP        0
#define ADC_AIN_TEMP            NRF_SAADC_INPUT_AIN5

// ADC channel 1: Battery voltage (P0.31 = AIN7), external voltage divider x2
#define ADC_CHANNEL_BATT        1
#define ADC_AIN_BATT            NRF_SAADC_INPUT_AIN7


// Custom LED pins for battery indicator
#define LED_GREEN_PIN           22
#define LED_BLUE_PIN            23
#define LED_RED_PIN             24

#define VBAT_EN_PIN 15 //VBATPROBE_EN

// Battery thresholds (mV, after x2 multiplier)
#define BATT_LOW_THRESHOLD_MV   3300
#define BATT_FULL_THRESHOLD_MV  4000

// LED display duration after hall sensor trigger
#define LED_DISPLAY_DURATION    APP_TIMER_TICKS(5000)

// Battery read interval (1 minute)
#define BATT_READ_INTERVAL      APP_TIMER_TICKS(60000)

// BLE fast advertising duration on trigger (10 seconds)
#define BLE_ACTIVE_DURATION     APP_TIMER_TICKS(10000)

// Flash sensor storage (circular buffer, no metadata page)
#define FLASH_SENSOR_START      0x26000     // Page-aligned, 10 pages for data
#define FLASH_SENSOR_END        0x2FFFF
#define FLASH_PAGE_SIZE         4096
#define FLASH_DATA_ADDR         FLASH_SENSOR_START
#define FLASH_DATA_SIZE         (10 * FLASH_PAGE_SIZE)          // 10 pages = 40960 bytes
#define SENSOR_RECORD_SIZE      20                              // 20 bytes per record
#define RECORDS_PER_PAGE        (FLASH_PAGE_SIZE / SENSOR_RECORD_SIZE)  // 204
#define SENSOR_MAX_RECORDS      (RECORDS_PER_PAGE * 10)                 // 2040

// Battery Service (standard BLE BAS, UUID 0x180F)
#define BAS_SERVICE_UUID            0x180F
#define BAS_BATT_LEVEL_CHAR_UUID    0x2A19

// Vibrator motor pin
#define VIBRATOR_PIN                13      // P0.13

// Vibrator Service UUIDs (same custom base)
#define VIBRATOR_SERVICE_UUID       0x152D
#define VIB_CONTROL_CHAR_UUID       0x152E   // Write 1 byte: 0=stop, 1=start
#define VIB_INTENSITY_CHAR_UUID     0x1531   // Write 1 byte: 0-100 duty cycle %
#define VIB_TIMER_CHAR_UUID         0x1532   // Write 4 bytes: countdown seconds (0=disable)
#define VIB_STATUS_CHAR_UUID        0x152F   // Read/Notify 1 byte: current mode

// Vibrator modes
#define VIB_MODE_STOP               0
#define VIB_MODE_RUNNING            1   // Motor running (manual start or timer triggered)
#define VIB_MODE_TIMER              2   // Timer countdown active (motor not yet running)

// PWM top value: 0-100 maps directly to duty cycle percent
#define VIB_PWM_TOP_VALUE           100

// Countdown timer tick interval (60 seconds)
#define VIB_COUNTDOWN_TICK          APP_TIMER_TICKS(60000)

// Sensor reading (20 bytes, word-aligned)
typedef struct {
    int32_t  temp_x10;  // Temperature in 0.1°C units (integer)
    int32_t  lux_x100;  // Lux in centilux (integer, /100 for lux)
    int32_t  db;        // Sound level dB (integer)
    uint32_t seq_num;   // Sequence number (for boot scan)
    uint32_t timestamp; // Seconds since boot (< 1B) or Unix epoch (>= 1B)
} sensor_reading_t;


// ==================== BLE Variables ====================
APP_TIMER_DEF(m_auth_timer_id);
APP_TIMER_DEF(m_sensor_timer_id);
APP_TIMER_DEF(m_pdm_prewake_timer_id);
APP_TIMER_DEF(m_led_off_timer_id);
APP_TIMER_DEF(m_batt_timer_id);
APP_TIMER_DEF(m_ble_active_timer_id);

// BLE_LBS_DEF(m_lbs);  // LBS commented out
NRF_BLE_GATT_DEF(m_gatt);
NRF_BLE_QWR_DEF(m_qwr);

static uint16_t m_conn_handle = BLE_CONN_HANDLE_INVALID;

static uint32_t m_unique_id = 0;
static bool     m_authenticated = false;

static uint16_t                  m_auth_service_handle;
static ble_gatts_char_handles_t  m_auth_char_handles;
static uint8_t                   m_custom_uuid_type;

static uint8_t m_adv_handle = BLE_GAP_ADV_SET_HANDLE_NOT_SET;
static uint8_t m_enc_advdata[BLE_GAP_ADV_SET_DATA_SIZE_MAX];
static uint8_t m_enc_scan_response_data[BLE_GAP_ADV_SET_DATA_SIZE_MAX];

static ble_gap_adv_data_t m_adv_data =
{
    .adv_data      = { .p_data = m_enc_advdata,            .len = BLE_GAP_ADV_SET_DATA_SIZE_MAX },
    .scan_rsp_data = { .p_data = m_enc_scan_response_data, .len = BLE_GAP_ADV_SET_DATA_SIZE_MAX }
};

// Sensor Service BLE handles
static uint16_t                  m_sensor_service_handle;
static ble_gatts_char_handles_t  m_lux_char_handles;
static ble_gatts_char_handles_t  m_db_char_handles;
static ble_gatts_char_handles_t  m_temp_char_handles;

// Battery Service BLE handles
static uint16_t                  m_bas_service_handle;
static ble_gatts_char_handles_t  m_bas_batt_level_handles;

// Vibrator Service BLE handles
static uint16_t                  m_vibrator_service_handle;
static ble_gatts_char_handles_t  m_vib_control_char_handles;
static ble_gatts_char_handles_t  m_vib_intensity_char_handles;
static ble_gatts_char_handles_t  m_vib_timer_char_handles;
static ble_gatts_char_handles_t  m_vib_status_char_handles;

// Flash Data Service BLE handles
static uint16_t                  m_flash_data_service_handle;
static ble_gatts_char_handles_t  m_flash_count_char_handles;
static ble_gatts_char_handles_t  m_flash_transfer_char_handles;
static ble_gatts_char_handles_t  m_flash_record_char_handles;
static ble_gatts_char_handles_t  m_flash_timesync_char_handles;

// Flash transfer state
static volatile bool     m_flash_transfer_active = false;
static volatile bool     m_flash_tx_ready        = true;
static uint32_t          m_flash_transfer_index  = 0;
static uint32_t          m_flash_transfer_count  = 0;

// Time tracking
static uint32_t m_boot_seconds           = 0;     // Seconds since boot (+=60 each reading)
static uint32_t m_time_sync_epoch        = 0;     // Unix epoch received from phone
static uint32_t m_time_sync_boot_seconds = 0;     // m_boot_seconds at time of sync
static bool     m_time_synced            = false;  // Whether phone has synced time


// ==================== Sensor Variables ====================
static const nrfx_twi_t m_twi = NRFX_TWI_INSTANCE(0);

static int16_t           m_pdm_buffer[2][PDM_BUFFER_SIZE];
static uint8_t           m_pdm_buffer_idx = 0;
static volatile int64_t  m_sound_mean_sq  = 0;
static volatile bool     m_pdm_wake_pending    = false;
static volatile bool     m_sensor_read_pending = false;
static volatile bool     m_gpio_int_triggered  = false;
static volatile bool     m_usb_detect_triggered = false;
static bool              m_ble_fast_mode        = false;
static volatile bool     m_ble_sleep_pending    = false;
static volatile bool     m_batt_read_pending   = false;
static volatile int32_t  m_batt_mv             = 0;  // Last measured battery voltage (mV, after x2)
// static nrf_saadc_value_t m_adc_buffer;  // Currently unused
static volatile int16_t  m_adc_value = 0;

// ==================== Vibrator / PWM Variables ====================
static nrfx_pwm_t m_pwm0 = NRFX_PWM_INSTANCE(0);
static nrf_pwm_values_common_t m_pwm_duty;
static nrf_pwm_sequence_t m_pwm_seq;

static uint8_t  m_vib_mode = VIB_MODE_STOP;
static uint8_t  m_vib_intensity = 50;                    // Duty cycle % (default 50, settable via BLE)
static volatile bool m_vib_timer_expired  = false;
static volatile bool m_vib_stop_pending   = false;
static volatile int32_t m_vib_countdown_remaining = 0;  // Seconds remaining (countdown mode)
static uint32_t m_vib_timer_value = 0;                   // Original timer value for repeating

APP_TIMER_DEF(m_vib_countdown_timer_id);
APP_TIMER_DEF(m_vib_duration_timer_id);



// ============================================================
//                    APDS-9306 Light Sensor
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

    err = apds9306_write_reg(APDS9306_ALS_GAIN, APDS9306_GAIN_3X);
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

// Lux = raw * 0.153  (18-bit res, 100ms, Gain 3x)
// Integer version: lux_x100 = raw * 153 / 1000 (centilux for precision)
static uint32_t apds9306_get_lux_x100(uint32_t als_data)
{
    return (als_data * 153) / 1000;
}


// ============================================================
//                    PDM Microphone
// ============================================================

static void pdm_event_handler(nrfx_pdm_evt_t const * p_evt)
{
    if (p_evt->buffer_released != NULL)
    {
        int16_t *buf = (int16_t *)p_evt->buffer_released;
        int64_t sum_sq = 0;
        for (int i = 0; i < PDM_BUFFER_SIZE; i++)
        {
            int32_t s = (int32_t)buf[i];
            sum_sq += s * s;
        }
        m_sound_mean_sq = sum_sq / PDM_BUFFER_SIZE;
    }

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
    config.edge       = NRF_PDM_EDGE_LEFTFALLING;
    config.clock_freq = NRF_PDM_FREQ_1032K;
    config.gain_l     = 0x28;   // Default gain
    config.gain_r     = 0x28;

    ret_code_t err_code = nrfx_pdm_init(&config, pdm_event_handler);
    APP_ERROR_CHECK(err_code);
    NRF_LOG_INFO("PDM initialized");
}

// Integer log2 approximation: returns log2(x) * 256 (8.8 fixed-point)
// Used to compute dB without libm float math
static uint32_t ilog2_fixed(int64_t x)
{
    if (x <= 0) return 0;
    // Find integer part (bit position of MSB)
    uint32_t msb = 0;
    int64_t tmp = x;
    while (tmp > 1) { tmp >>= 1; msb++; }
    // Fractional part: linear interpolation between powers of 2
    // frac = (x - 2^msb) / 2^msb, scaled to 0-255
    int64_t power = ((int64_t)1 << msb);
    uint32_t frac = 0;
    if (msb > 0)
    {
        frac = (uint32_t)(((x - power) * 256) / power);
    }
    return (msb << 8) | (frac & 0xFF);
}

// Convert mean-of-squares to approximate dB (relative, not calibrated SPL)
// dB = 10 * log10(mean_sq) = 10 * log2(mean_sq) / log2(10)
// log2(10) ≈ 3.3219, so dB ≈ 10 * log2(mean_sq) / 3.3219 ≈ log2(mean_sq) * 3.0103
// Using fixed-point: dB = ilog2_fixed(mean_sq) * 3010 / (256 * 1000)
//                       = ilog2_fixed(mean_sq) * 3010 / 256000
// Simplified: dB ≈ ilog2_fixed * 3 / 256 (±1 dB accuracy)
static uint8_t compute_db(void)
{
    int64_t mean_sq = m_sound_mean_sq;
    if (mean_sq <= 0) return 0;

    uint32_t log2_fp = ilog2_fixed(mean_sq);
    // dB = log2(mean_sq) * 10 / log2(10) = log2_fp * 3010 / 256000
    uint32_t db = (log2_fp * 3010UL) / 256000UL;
    if (db > 120) db = 120;
    return (uint8_t)db;
}

static void leds_all_off(void)
{
    nrf_gpio_pin_set(LED_GREEN_PIN);
    nrf_gpio_pin_set(LED_BLUE_PIN);
    nrf_gpio_pin_set(LED_RED_PIN);
}


// ============================================================
//                    Vibrator Motor (PWM on P0.13)
// ============================================================

static void vib_status_notify(uint8_t status)
{
    if (m_conn_handle == BLE_CONN_HANDLE_INVALID) return;

    ble_gatts_value_t gatts_value;
    memset(&gatts_value, 0, sizeof(gatts_value));
    gatts_value.len     = 1;
    gatts_value.p_value = &status;
    sd_ble_gatts_value_set(m_conn_handle, m_vib_status_char_handles.value_handle, &gatts_value);

    uint16_t len = 1;
    ble_gatts_hvx_params_t hvx = {0};
    hvx.handle = m_vib_status_char_handles.value_handle;
    hvx.type   = BLE_GATT_HVX_NOTIFICATION;
    hvx.p_len  = &len;
    hvx.p_data = &status;
    sd_ble_gatts_hvx(m_conn_handle, &hvx);
}

static void pwm_init(void)
{
    nrfx_pwm_config_t config = {
        .output_pins  = { VIBRATOR_PIN, NRFX_PWM_PIN_NOT_USED,
                          NRFX_PWM_PIN_NOT_USED, NRFX_PWM_PIN_NOT_USED },
        .irq_priority = APP_IRQ_PRIORITY_LOWEST,
        .base_clock   = NRF_PWM_CLK_1MHz,
        .count_mode   = NRF_PWM_MODE_UP,
        .top_value    = VIB_PWM_TOP_VALUE,
        .load_mode    = NRF_PWM_LOAD_COMMON,
        .step_mode    = NRF_PWM_STEP_AUTO,
    };

    nrfx_err_t err = nrfx_pwm_init(&m_pwm0, &config, NULL);
    APP_ERROR_CHECK(err);

    m_pwm_duty = 0;
    m_pwm_seq.values.p_common = &m_pwm_duty;
    m_pwm_seq.length          = NRF_PWM_VALUES_LENGTH(m_pwm_duty);
    m_pwm_seq.repeats         = 0;
    m_pwm_seq.end_delay       = 0;

    NRF_LOG_INFO("PWM initialized on P0.13");
}

static void vibrator_start(uint8_t duty_cycle)
{
    if (duty_cycle == 0) duty_cycle = 1;
    if (duty_cycle > 100) duty_cycle = 100;

    m_pwm_duty = duty_cycle;
    nrfx_pwm_simple_playback(&m_pwm0, &m_pwm_seq, 1, NRFX_PWM_FLAG_LOOP);
    NRF_LOG_INFO("Vibrator ON: duty=%d%%", duty_cycle);
}

static void vibrator_stop(void)
{
    nrfx_pwm_stop(&m_pwm0, false);
    app_timer_stop(m_vib_countdown_timer_id);
    app_timer_stop(m_vib_duration_timer_id);
    m_vib_mode = VIB_MODE_STOP;
    m_vib_countdown_remaining = 0;
    m_vib_timer_value = 0;
    vib_status_notify(VIB_MODE_STOP);
    NRF_LOG_INFO("Vibrator OFF");
}

static void vibrator_start_countdown(uint32_t seconds)
{
    if (seconds <= 500)
    {
        m_vib_countdown_remaining = 0;
        app_timer_start(m_vib_countdown_timer_id,
                        APP_TIMER_TICKS(seconds * 1000), NULL);
    }
    else
    {
        m_vib_countdown_remaining = (int32_t)seconds;
        app_timer_start(m_vib_countdown_timer_id,
                        VIB_COUNTDOWN_TICK, NULL);
    }
}


// ============================================================
//                    GPIO Interrupt (P0.28)
// ============================================================

static void gpio_int_handler(nrf_drv_gpiote_pin_t pin, nrf_gpiote_polarity_t action)
{
    if (pin == GPIO_INT_PIN)
    {
        m_gpio_int_triggered = true;
    }
    else if (pin == USB_DETECT_PIN)
    {
        m_usb_detect_triggered = true;
    }
}

static void gpio_int_init(void)
{
    ret_code_t err_code;

    if (!nrf_drv_gpiote_is_init())
    {
        err_code = nrf_drv_gpiote_init();
        APP_ERROR_CHECK(err_code);
    }

    nrf_drv_gpiote_in_config_t config = GPIOTE_CONFIG_IN_SENSE_TOGGLE(true);
    config.pull = NRF_GPIO_PIN_PULLUP;

    err_code = nrf_drv_gpiote_in_init(GPIO_INT_PIN, &config, gpio_int_handler);
    APP_ERROR_CHECK(err_code);

    nrf_drv_gpiote_in_event_enable(GPIO_INT_PIN, true);
    NRF_LOG_INFO("GPIO interrupt on P0.28 initialized");

    // USB cable detection on P0.30
    nrf_drv_gpiote_in_config_t usb_config = GPIOTE_CONFIG_IN_SENSE_TOGGLE(true);
    usb_config.pull = NRF_GPIO_PIN_NOPULL;

    err_code = nrf_drv_gpiote_in_init(USB_DETECT_PIN, &usb_config, gpio_int_handler);
    APP_ERROR_CHECK(err_code);

    nrf_drv_gpiote_in_event_enable(USB_DETECT_PIN, true);
    NRF_LOG_INFO("GPIO interrupt on P0.30 (USB detect) initialized");
}


// ============================================================
//                    ADC (Temp on AIN5 + Battery on AIN7)
// ============================================================

static void saadc_callback(nrf_drv_saadc_evt_t const * p_evt)
{
    if (p_evt->type == NRF_DRV_SAADC_EVT_DONE)
    {
        m_adc_value = p_evt->data.done.p_buffer[0];
    }
}

static void adc_init(void)
{
    ret_code_t err_code;

    nrf_saadc_channel_config_t temp_ch_config =
        NRF_DRV_SAADC_DEFAULT_CHANNEL_CONFIG_SE(ADC_AIN_TEMP);

    nrf_saadc_channel_config_t batt_ch_config =
        NRF_DRV_SAADC_DEFAULT_CHANNEL_CONFIG_SE(ADC_AIN_BATT);

    err_code = nrf_drv_saadc_init(NULL, saadc_callback);
    APP_ERROR_CHECK(err_code);

    err_code = nrf_drv_saadc_channel_init(ADC_CHANNEL_TEMP, &temp_ch_config);
    APP_ERROR_CHECK(err_code);

    err_code = nrf_drv_saadc_channel_init(ADC_CHANNEL_BATT, &batt_ch_config);
    APP_ERROR_CHECK(err_code);

    NRF_LOG_INFO("ADC init: Temp=P0.29(AIN5), Batt=P0.31(AIN7)");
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

// Read battery ADC with VBAT_EN toggling, store result in m_batt_mv
static void battery_measure(void)
{
    nrf_gpio_pin_clear(VBAT_EN_PIN);   // Enable voltage divider
    nrf_delay_ms(5);                    // Let it settle

    int16_t batt_raw = adc_read_channel(ADC_CHANNEL_BATT);

    nrf_gpio_pin_set(VBAT_EN_PIN);     // Disable voltage divider

    int32_t batt_mv_measured = (batt_raw * 3600) / 1024;
    m_batt_mv = batt_mv_measured * 2;  // x2 for voltage divider

    NRF_LOG_INFO("Battery measured: %d.%02d V (%d mV)",
                 m_batt_mv / 1000, (m_batt_mv % 1000) / 10, m_batt_mv);
}

// Show LED color based on last stored battery voltage, auto-off after 5s
static void battery_show_led(void)
{
    int32_t batt_mv = m_batt_mv;

    NRF_LOG_INFO("Battery: %d.%02d V (%d mV)", batt_mv / 1000, (batt_mv % 1000) / 10, batt_mv);

    // Turn off all LEDs first
    leds_all_off();

    if (batt_mv < BATT_LOW_THRESHOLD_MV)
    {
        nrf_gpio_pin_clear(LED_RED_PIN);
        NRF_LOG_INFO("Battery: LOW (red)");
    }
    else if (batt_mv >= BATT_FULL_THRESHOLD_MV)
    {
        nrf_gpio_pin_clear(LED_GREEN_PIN);
        NRF_LOG_INFO("Battery: FULL (green)");
    }
    else
    {
        nrf_gpio_pin_clear(LED_RED_PIN);
        nrf_gpio_pin_clear(LED_GREEN_PIN);
        nrf_gpio_pin_clear(LED_BLUE_PIN);
        NRF_LOG_INFO("Battery: MEDIUM (white)");
    }

    // Start 5-second timer to turn off LEDs
    app_timer_stop(m_led_off_timer_id);
    app_timer_start(m_led_off_timer_id, LED_DISPLAY_DURATION, NULL);
}


// ============================================================
//                    Flash Sensor Storage (Circular Buffer)
// ============================================================

static volatile bool m_flash_busy = false;
static uint32_t      m_write_index = 0;    // Next slot to write (0..999)
static uint32_t      m_next_seq    = 1;    // Next sequence number to assign
static uint32_t      m_total_count = 0;    // Total records stored (capped at MAX)

// Non-blocking flash write state machine
typedef enum {
    FLASH_STATE_IDLE,
    FLASH_STATE_ERASING,       // Page erase in progress
    FLASH_STATE_WRITING,       // Record write in progress
} flash_state_t;

static volatile flash_state_t m_flash_state = FLASH_STATE_IDLE;
static sensor_reading_t       m_pending_reading;   // Buffered for async write
static uint32_t               m_pending_write_addr;

// Forward declaration for use in callback (defined below via NRF_FSTORAGE_DEF)
extern nrf_fstorage_t m_sensor_fs;

static void sensor_fs_evt_handler(nrf_fstorage_evt_t * p_evt)
{
    m_flash_busy = false;

    if (p_evt->result != NRF_SUCCESS)
    {
        m_flash_state = FLASH_STATE_IDLE;
        return;
    }

    if (m_flash_state == FLASH_STATE_ERASING)
    {
        // Erase done, now write the record
        m_flash_busy = true;
        ret_code_t err = nrf_fstorage_write(&m_sensor_fs, m_pending_write_addr,
                                             &m_pending_reading, sizeof(m_pending_reading), NULL);
        if (err == NRF_SUCCESS)
        {
            m_flash_state = FLASH_STATE_WRITING;
        }
        else
        {
            m_flash_state = FLASH_STATE_IDLE;
        }
    }
    else if (m_flash_state == FLASH_STATE_WRITING)
    {
        // Write complete
        m_flash_state = FLASH_STATE_IDLE;
    }
}

NRF_FSTORAGE_DEF(nrf_fstorage_t m_sensor_fs) =
{
    .evt_handler = sensor_fs_evt_handler,
    .start_addr  = FLASH_SENSOR_START,
    .end_addr    = FLASH_SENSOR_END,
};

static void wait_for_flash(void)
{
    while (m_flash_busy)
    {
        sd_app_evt_wait();
    }
}

static uint32_t record_addr(uint32_t index)
{
    uint32_t page = index / RECORDS_PER_PAGE;
    uint32_t slot = index % RECORDS_PER_PAGE;
    return FLASH_DATA_ADDR + (page * FLASH_PAGE_SIZE) + (slot * SENSOR_RECORD_SIZE);
}

static uint32_t get_current_timestamp(void)
{
    if (m_time_synced)
    {
        return m_time_sync_epoch + (m_boot_seconds - m_time_sync_boot_seconds);
    }
    return m_boot_seconds;
}

static void flash_sensor_init(void)
{
    ret_code_t err_code;

    err_code = nrf_fstorage_init(&m_sensor_fs, &nrf_fstorage_sd, NULL);
    APP_ERROR_CHECK(err_code);

    // Fast boot: scan first record of each page to find pages with data,
    // then scan only the page with the highest sequence number.
    // Max reads: 10 (page scan) + 204 (slot scan) = 214 instead of 2040.
    uint32_t max_seq       = 0;
    uint32_t max_idx       = 0;
    bool     found_any     = false;
    int      best_page     = -1;
    uint32_t page_max_seq  = 0;

    // Phase 1: scan first record of each page
    for (uint32_t p = 0; p < 10; p++)
    {
        sensor_reading_t rec;
        uint32_t first_idx = p * RECORDS_PER_PAGE;
        uint32_t addr = record_addr(first_idx);
        err_code = nrf_fstorage_read(&m_sensor_fs, addr, &rec, sizeof(rec));
        if (err_code != NRF_SUCCESS) continue;
        if (rec.seq_num == 0xFFFFFFFF || rec.seq_num == 0) continue;

        found_any = true;
        if (rec.seq_num > page_max_seq)
        {
            page_max_seq = rec.seq_num;
            best_page = (int)p;
        }
    }

    if (found_any)
    {
        // Phase 2: scan all slots in the best page and the next page
        // (the highest seq may be in the next page if it just wrapped)
        for (int pp = 0; pp < 2; pp++)
        {
            int page = (best_page + pp) % 10;
            for (uint32_t s = 0; s < RECORDS_PER_PAGE; s++)
            {
                uint32_t idx = page * RECORDS_PER_PAGE + s;
                sensor_reading_t rec;
                uint32_t addr = record_addr(idx);
                err_code = nrf_fstorage_read(&m_sensor_fs, addr, &rec, sizeof(rec));
                if (err_code != NRF_SUCCESS) continue;
                if (rec.seq_num == 0xFFFFFFFF || rec.seq_num == 0) continue;

                if (rec.seq_num > max_seq)
                {
                    max_seq = rec.seq_num;
                    max_idx = idx;
                }
            }
        }

        m_write_index = (max_idx + 1) % SENSOR_MAX_RECORDS;
        m_next_seq    = max_seq + 1;
        m_total_count = (max_seq >= SENSOR_MAX_RECORDS) ? SENSOR_MAX_RECORDS : max_seq;
        NRF_LOG_INFO("Flash: restored idx=%d seq=%d count=%d", m_write_index, max_seq, m_total_count);
    }
    else
    {
        // First boot — erase all pages
        m_write_index = 0;
        m_next_seq    = 1;
        m_total_count = 0;

        for (uint32_t addr = FLASH_SENSOR_START; addr <= FLASH_SENSOR_END; addr += FLASH_PAGE_SIZE)
        {
            m_flash_busy = true;
            err_code = nrf_fstorage_erase(&m_sensor_fs, addr, 1, NULL);
            APP_ERROR_CHECK(err_code);
            wait_for_flash();
        }
        NRF_LOG_INFO("Flash: initialized fresh (erased all pages)");
    }
}

static void flash_sensor_store(int32_t temp_x10, int32_t lux_x100, int32_t db)
{
    ret_code_t err_code;

    sensor_reading_t reading = {
        .temp_x10  = temp_x10,
        .lux_x100  = lux_x100,
        .db        = db,
        .seq_num   = m_next_seq,
        .timestamp = get_current_timestamp(),
    };

    // Page-safe addressing (no record crosses a page boundary)
    uint32_t page = m_write_index / RECORDS_PER_PAGE;
    uint32_t slot = m_write_index % RECORDS_PER_PAGE;
    uint32_t write_addr = record_addr(m_write_index);

    // Store for async callback
    m_pending_reading    = reading;
    m_pending_write_addr = write_addr;

    // Erase the page when we start writing to a new page (non-blocking)
    if (slot == 0)
    {
        m_flash_busy = true;
        uint32_t page_addr = FLASH_DATA_ADDR + (page * FLASH_PAGE_SIZE);
        m_flash_state = FLASH_STATE_ERASING;
        err_code = nrf_fstorage_erase(&m_sensor_fs, page_addr, 1, NULL);
        APP_ERROR_CHECK(err_code);
        // Write will happen in callback after erase completes
    }
    else
    {
        // Write the sensor reading directly (non-blocking)
        m_flash_busy = true;
        m_flash_state = FLASH_STATE_WRITING;
        err_code = nrf_fstorage_write(&m_sensor_fs, write_addr, &m_pending_reading,
                                       sizeof(m_pending_reading), NULL);
        APP_ERROR_CHECK(err_code);
    }

    // Advance
    uint32_t prev_idx = m_write_index;
    m_write_index = (m_write_index + 1) % SENSOR_MAX_RECORDS;
    m_next_seq++;
    if (m_total_count < SENSOR_MAX_RECORDS) m_total_count++;

    int32_t t_w = temp_x10 / 10;
    int32_t t_f = (temp_x10 >= 0) ? (temp_x10 % 10) : ((-temp_x10) % 10);
    NRF_LOG_INFO("Flash: stored #%d (idx=%d) T=%d.%d dB=%d",
                 m_next_seq - 1, prev_idx, t_w, t_f, db);
}

static uint32_t flash_sensor_get_count(void)
{
    return m_total_count;
}

static bool flash_sensor_read(uint32_t index, sensor_reading_t *out)
{
    if (index >= m_total_count) return false;

    uint32_t actual_idx;
    if (m_total_count >= SENSOR_MAX_RECORDS)
    {
        // Buffer full — oldest is at m_write_index
        actual_idx = (m_write_index + index) % SENSOR_MAX_RECORDS;
    }
    else
    {
        actual_idx = index;
    }

    uint32_t read_addr = record_addr(actual_idx);
    return nrf_fstorage_read(&m_sensor_fs, read_addr, out, sizeof(sensor_reading_t)) == NRF_SUCCESS;
}


// ============================================================
//                    TWI (I2C) Init
// ============================================================

static void twi_init(void)
{
    nrfx_twi_config_t config = {
        .scl                = TWI_SCL_PIN,
        .sda                = TWI_SDA_PIN,
        .frequency          = NRF_TWI_FREQ_100K,
        .interrupt_priority = APP_IRQ_PRIORITY_HIGH,
        .hold_bus_uninit    = false
    };
    APP_ERROR_CHECK(nrfx_twi_init(&m_twi, &config, NULL, NULL));
    nrfx_twi_enable(&m_twi);
}


// ============================================================
//                    BLE: Core Functions
// ============================================================

void assert_nrf_callback(uint16_t line_num, const uint8_t * p_file_name)
{
    app_error_handler(DEAD_BEEF, line_num, p_file_name);
}

static void leds_init(void)
{
    bsp_board_init(BSP_INIT_LEDS);

    // Custom battery indicator LEDs (active-low, off by default = HIGH)
    nrf_gpio_cfg_output(LED_GREEN_PIN);
    nrf_gpio_cfg_output(LED_BLUE_PIN);
    nrf_gpio_cfg_output(LED_RED_PIN);
    nrf_gpio_pin_set(LED_GREEN_PIN);
    nrf_gpio_pin_set(LED_BLUE_PIN);
    nrf_gpio_pin_set(LED_RED_PIN);
}


// static void generate_unique_id(void)
// {
//     uint32_t random_value;
//     NRF_RNG->TASKS_START = 1;
//
//     while (NRF_RNG->EVENTS_VALRDY == 0);
//     random_value = NRF_RNG->VALUE;
//     NRF_RNG->EVENTS_VALRDY = 0;
//
//     while (NRF_RNG->EVENTS_VALRDY == 0);
//     random_value |= ((uint32_t)NRF_RNG->VALUE) << 8;
//     NRF_RNG->EVENTS_VALRDY = 0;
//
//     while (NRF_RNG->EVENTS_VALRDY == 0);
//     random_value |= ((uint32_t)NRF_RNG->VALUE) << 16;
//     NRF_RNG->EVENTS_VALRDY = 0;
//
//     NRF_RNG->TASKS_STOP = 1;
//     m_unique_id = 100000 + (random_value % 900000);
//     NRF_LOG_INFO("Generated Unique ID: %06d", m_unique_id);
// }


// ============================================================
//                    BLE: Timer Handlers
// ============================================================

static void auth_timeout_handler(void * p_context)
{
    UNUSED_PARAMETER(p_context);
    if (!m_authenticated && m_conn_handle != BLE_CONN_HANDLE_INVALID)
    {
        NRF_LOG_INFO("Auth timeout - disconnecting");
        sd_ble_gap_disconnect(m_conn_handle, BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
    }
}

static void pdm_prewake_timer_handler(void * p_context)
{
    UNUSED_PARAMETER(p_context);
    m_pdm_wake_pending = true;
}

static void sensor_timer_handler(void * p_context)
{
    UNUSED_PARAMETER(p_context);
    m_sensor_read_pending = true;
}

static void led_off_timer_handler(void * p_context)
{
    UNUSED_PARAMETER(p_context);
    leds_all_off();
    NRF_LOG_INFO("Battery LEDs off (5s elapsed)");
}

static void batt_timer_handler(void * p_context)
{
    UNUSED_PARAMETER(p_context);
    m_batt_read_pending = true;
}

static void ble_active_timeout_handler(void * p_context)
{
    UNUSED_PARAMETER(p_context);
    m_ble_sleep_pending = true;
}

static void vib_countdown_timer_handler(void * p_context)
{
    UNUSED_PARAMETER(p_context);
    if (m_vib_countdown_remaining <= 0)
    {
        // Final expiry
        m_vib_timer_expired = true;
        return;
    }

    // Decrement by 60s (this handler fires every 60s for long countdowns)
    m_vib_countdown_remaining -= 60;

    if (m_vib_countdown_remaining <= 0)
    {
        // Countdown done
        m_vib_countdown_remaining = 0;
        m_vib_timer_expired = true;
    }
    else if (m_vib_countdown_remaining <= 500)
    {
        // Remaining time fits in a single app_timer shot - schedule precisely
        app_timer_start(m_vib_countdown_timer_id,
                        APP_TIMER_TICKS(m_vib_countdown_remaining * 1000), NULL);
        m_vib_countdown_remaining = 0;  // Next fire is the final one
    }
    else
    {
        // Still a long wait - restart 60s tick
        app_timer_start(m_vib_countdown_timer_id, VIB_COUNTDOWN_TICK, NULL);
    }
}

static void vib_duration_timer_handler(void * p_context)
{
    UNUSED_PARAMETER(p_context);
    m_vib_stop_pending = true;
}

static void timers_init(void)
{
    ret_code_t err_code = app_timer_init();
    APP_ERROR_CHECK(err_code);

    err_code = app_timer_create(&m_auth_timer_id,
                                APP_TIMER_MODE_SINGLE_SHOT,
                                auth_timeout_handler);
    APP_ERROR_CHECK(err_code);

    err_code = app_timer_create(&m_pdm_prewake_timer_id,
                                APP_TIMER_MODE_REPEATED,
                                pdm_prewake_timer_handler);
    APP_ERROR_CHECK(err_code);

    err_code = app_timer_create(&m_sensor_timer_id,
                                APP_TIMER_MODE_REPEATED,
                                sensor_timer_handler);
    APP_ERROR_CHECK(err_code);

    err_code = app_timer_create(&m_led_off_timer_id,
                                APP_TIMER_MODE_SINGLE_SHOT,
                                led_off_timer_handler);
    APP_ERROR_CHECK(err_code);

    err_code = app_timer_create(&m_batt_timer_id,
                                APP_TIMER_MODE_REPEATED,
                                batt_timer_handler);
    APP_ERROR_CHECK(err_code);

    err_code = app_timer_create(&m_ble_active_timer_id,
                                APP_TIMER_MODE_SINGLE_SHOT,
                                ble_active_timeout_handler);
    APP_ERROR_CHECK(err_code);

    err_code = app_timer_create(&m_vib_countdown_timer_id,
                                APP_TIMER_MODE_SINGLE_SHOT,
                                vib_countdown_timer_handler);
    APP_ERROR_CHECK(err_code);

    err_code = app_timer_create(&m_vib_duration_timer_id,
                                APP_TIMER_MODE_SINGLE_SHOT,
                                vib_duration_timer_handler);
    APP_ERROR_CHECK(err_code);
}


// ============================================================
//                    BLE: GAP / GATT / Advertising
// ============================================================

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
    APP_ERROR_CHECK(nrf_ble_gatt_init(&m_gatt, NULL));
}

static void advertising_init(void)
{
    ret_code_t    err_code;
    ble_advdata_t advdata;
    ble_advdata_t srdata;

    // Advertise the Auth Service UUID (primary custom service)
    ble_uuid_t adv_uuids[] = {{AUTH_SERVICE_UUID, m_custom_uuid_type}};

    memset(&advdata, 0, sizeof(advdata));
    advdata.name_type          = BLE_ADVDATA_FULL_NAME;
    advdata.include_appearance = true;
    advdata.flags              = BLE_GAP_ADV_FLAGS_LE_ONLY_GENERAL_DISC_MODE;

    memset(&srdata, 0, sizeof(srdata));
    srdata.uuids_complete.uuid_cnt = sizeof(adv_uuids) / sizeof(adv_uuids[0]);
    srdata.uuids_complete.p_uuids  = adv_uuids;

    err_code = ble_advdata_encode(&advdata, m_adv_data.adv_data.p_data,
                                  &m_adv_data.adv_data.len);
    APP_ERROR_CHECK(err_code);

    err_code = ble_advdata_encode(&srdata, m_adv_data.scan_rsp_data.p_data,
                                  &m_adv_data.scan_rsp_data.len);
    APP_ERROR_CHECK(err_code);

    ble_gap_adv_params_t adv_params;
    memset(&adv_params, 0, sizeof(adv_params));
    adv_params.primary_phy     = BLE_GAP_PHY_1MBPS;
    adv_params.duration        = APP_ADV_DURATION;
    adv_params.properties.type = BLE_GAP_ADV_TYPE_CONNECTABLE_SCANNABLE_UNDIRECTED;
    adv_params.p_peer_addr     = NULL;
    adv_params.filter_policy   = BLE_GAP_ADV_FP_ANY;
    adv_params.interval        = APP_ADV_INTERVAL_SLOW;  // Boot in slow mode

    err_code = sd_ble_gap_adv_set_configure(&m_adv_handle, &m_adv_data, &adv_params);
    APP_ERROR_CHECK(err_code);
}

static void advertising_set_interval(uint16_t interval)
{
    // Stop current advertising (ignore error if not advertising)
    sd_ble_gap_adv_stop(m_adv_handle);

    ble_gap_adv_params_t adv_params;
    memset(&adv_params, 0, sizeof(adv_params));
    adv_params.primary_phy     = BLE_GAP_PHY_1MBPS;
    adv_params.duration        = APP_ADV_DURATION;
    adv_params.properties.type = BLE_GAP_ADV_TYPE_CONNECTABLE_SCANNABLE_UNDIRECTED;
    adv_params.p_peer_addr     = NULL;
    adv_params.filter_policy   = BLE_GAP_ADV_FP_ANY;
    adv_params.interval        = interval;

    ret_code_t err_code = sd_ble_gap_adv_set_configure(&m_adv_handle, &m_adv_data, &adv_params);
    APP_ERROR_CHECK(err_code);

    err_code = sd_ble_gap_adv_start(m_adv_handle, APP_BLE_CONN_CFG_TAG);
    APP_ERROR_CHECK(err_code);
}

static void ble_wake(void)
{
    if (m_conn_handle != BLE_CONN_HANDLE_INVALID)
    {
        // Already connected, just restart the timer
        app_timer_stop(m_ble_active_timer_id);
        app_timer_start(m_ble_active_timer_id, BLE_ACTIVE_DURATION, NULL);
        return;
    }

    advertising_set_interval(APP_ADV_INTERVAL_FAST);
    m_ble_fast_mode = true;
    bsp_board_led_on(ADVERTISING_LED);
    NRF_LOG_INFO("BLE: fast advertising (40ms)");

    app_timer_stop(m_ble_active_timer_id);
    app_timer_start(m_ble_active_timer_id, BLE_ACTIVE_DURATION, NULL);
}


// ============================================================
//                    BLE: Auth Service
// ============================================================

static void nrf_qwr_error_handler(uint32_t nrf_error)
{
    APP_ERROR_HANDLER(nrf_error);
}

static void auth_write_handler(uint8_t const * p_data, uint16_t length)
{
    if (length == 6)
    {
        uint32_t received_id = 0;
        bool valid = true;

        for (int i = 0; i < 6; i++)
        {
            if (p_data[i] >= '0' && p_data[i] <= '9')
                received_id = received_id * 10 + (p_data[i] - '0');
            else
            {
                valid = false;
                break;
            }
        }

        if (valid && received_id == m_unique_id)
        {
            m_authenticated = true;
            app_timer_stop(m_auth_timer_id);
            NRF_LOG_INFO("Auth successful! ID: %06d", received_id);
            bsp_board_led_on(CONNECTED_LED);
        }
        else
        {
            NRF_LOG_WARNING("Auth failed! Expected: %06d, Got: %06d",
                            m_unique_id, received_id);
            if (m_conn_handle != BLE_CONN_HANDLE_INVALID)
            {
                sd_ble_gap_disconnect(m_conn_handle,
                                      BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
            }
        }
    }
    else
    {
        NRF_LOG_WARNING("Invalid auth data length: %d (expected 6)", length);
    }
}

static void auth_service_init(void)
{
    ret_code_t            err_code;
    ble_uuid_t            ble_uuid;
    ble_uuid128_t         base_uuid = {CUSTOM_UUID_BASE};
    ble_add_char_params_t add_char_params;

    // Add custom base UUID (shared with sensor service)
    err_code = sd_ble_uuid_vs_add(&base_uuid, &m_custom_uuid_type);
    APP_ERROR_CHECK(err_code);

    ble_uuid.type = m_custom_uuid_type;
    ble_uuid.uuid = AUTH_SERVICE_UUID;

    err_code = sd_ble_gatts_service_add(BLE_GATTS_SRVC_TYPE_PRIMARY,
                                        &ble_uuid,
                                        &m_auth_service_handle);
    APP_ERROR_CHECK(err_code);

    memset(&add_char_params, 0, sizeof(add_char_params));
    add_char_params.uuid                = AUTH_CHAR_UUID;
    add_char_params.uuid_type           = m_custom_uuid_type;
    add_char_params.max_len             = 6;
    add_char_params.init_len            = 0;
    add_char_params.is_var_len          = true;
    add_char_params.char_props.write         = 1;
    add_char_params.char_props.write_wo_resp = 1;
    add_char_params.read_access         = SEC_OPEN;
    add_char_params.write_access        = SEC_OPEN;

    err_code = characteristic_add(m_auth_service_handle,
                                  &add_char_params,
                                  &m_auth_char_handles);
    APP_ERROR_CHECK(err_code);

    NRF_LOG_INFO("Auth service initialized");
}


// ============================================================
//                    BLE: Sensor Service
// ============================================================

static void sensor_service_init(void)
{
    ret_code_t            err_code;
    ble_uuid_t            ble_uuid;
    ble_add_char_params_t add_char_params;

    // Add sensor service (reuses m_custom_uuid_type from auth service)
    ble_uuid.type = m_custom_uuid_type;
    ble_uuid.uuid = SENSOR_SERVICE_UUID;

    err_code = sd_ble_gatts_service_add(BLE_GATTS_SRVC_TYPE_PRIMARY,
                                        &ble_uuid,
                                        &m_sensor_service_handle);
    APP_ERROR_CHECK(err_code);

    // Lux characteristic: read + notify, 2 bytes (uint16_t)
    memset(&add_char_params, 0, sizeof(add_char_params));
    add_char_params.uuid              = LUX_CHAR_UUID;
    add_char_params.uuid_type         = m_custom_uuid_type;
    add_char_params.max_len           = 2;
    add_char_params.init_len          = 2;
    add_char_params.char_props.read   = 1;
    add_char_params.char_props.notify = 1;
    add_char_params.read_access       = SEC_OPEN;
    add_char_params.cccd_write_access = SEC_OPEN;

    err_code = characteristic_add(m_sensor_service_handle,
                                  &add_char_params,
                                  &m_lux_char_handles);
    APP_ERROR_CHECK(err_code);

    // dB characteristic: read + notify, 1 byte (uint8_t)
    memset(&add_char_params, 0, sizeof(add_char_params));
    add_char_params.uuid              = DB_CHAR_UUID;
    add_char_params.uuid_type         = m_custom_uuid_type;
    add_char_params.max_len           = 1;
    add_char_params.init_len          = 1;
    add_char_params.char_props.read   = 1;
    add_char_params.char_props.notify = 1;
    add_char_params.read_access       = SEC_OPEN;
    add_char_params.cccd_write_access = SEC_OPEN;

    err_code = characteristic_add(m_sensor_service_handle,
                                  &add_char_params,
                                  &m_db_char_handles);
    APP_ERROR_CHECK(err_code);

    // Temperature characteristic: read + notify, 2 bytes (int16_t, 0.1°C units)
    memset(&add_char_params, 0, sizeof(add_char_params));
    add_char_params.uuid              = TEMP_CHAR_UUID;
    add_char_params.uuid_type         = m_custom_uuid_type;
    add_char_params.max_len           = 2;
    add_char_params.init_len          = 2;
    add_char_params.char_props.read   = 1;
    add_char_params.char_props.notify = 1;
    add_char_params.read_access       = SEC_OPEN;
    add_char_params.cccd_write_access = SEC_OPEN;

    err_code = characteristic_add(m_sensor_service_handle,
                                  &add_char_params,
                                  &m_temp_char_handles);
    APP_ERROR_CHECK(err_code);

    NRF_LOG_INFO("Sensor service initialized");
}

// ============================================================
//                    BLE: Battery Service (BAS)
// ============================================================

static void battery_service_init(void)
{
    ret_code_t            err_code;
    ble_uuid_t            ble_uuid;
    ble_add_char_params_t add_char_params;

    // Standard BLE Battery Service (UUID 0x180F)
    BLE_UUID_BLE_ASSIGN(ble_uuid, BAS_SERVICE_UUID);

    err_code = sd_ble_gatts_service_add(BLE_GATTS_SRVC_TYPE_PRIMARY,
                                        &ble_uuid,
                                        &m_bas_service_handle);
    APP_ERROR_CHECK(err_code);

    // Battery Level characteristic (UUID 0x2A19): read + notify, 1 byte (0-100%)
    memset(&add_char_params, 0, sizeof(add_char_params));
    add_char_params.uuid              = BAS_BATT_LEVEL_CHAR_UUID;
    add_char_params.uuid_type         = BLE_UUID_TYPE_BLE;
    add_char_params.max_len           = 1;
    add_char_params.init_len          = 1;
    add_char_params.char_props.read   = 1;
    add_char_params.char_props.notify = 1;
    add_char_params.read_access       = SEC_OPEN;
    add_char_params.cccd_write_access = SEC_OPEN;

    err_code = characteristic_add(m_bas_service_handle,
                                  &add_char_params,
                                  &m_bas_batt_level_handles);
    APP_ERROR_CHECK(err_code);

    NRF_LOG_INFO("Battery service initialized");
}

// Convert battery mV to percentage (linear mapping: 3000mV=0%, 4200mV=100%)
static uint8_t battery_mv_to_percent(int32_t mv)
{
    if (mv <= 3000) return 0;
    if (mv >= 4200) return 100;
    return (uint8_t)((mv - 3000) * 100 / 1200);
}

static void battery_update_ble(void)
{
    if (m_conn_handle == BLE_CONN_HANDLE_INVALID) return;

    uint8_t level = battery_mv_to_percent(m_batt_mv);

    ble_gatts_value_t gatts_value;
    memset(&gatts_value, 0, sizeof(gatts_value));
    gatts_value.len     = 1;
    gatts_value.p_value = &level;
    sd_ble_gatts_value_set(m_conn_handle, m_bas_batt_level_handles.value_handle, &gatts_value);

    uint16_t len = 1;
    ble_gatts_hvx_params_t hvx = {0};
    hvx.handle = m_bas_batt_level_handles.value_handle;
    hvx.type   = BLE_GATT_HVX_NOTIFICATION;
    hvx.p_len  = &len;
    hvx.p_data = &level;
    sd_ble_gatts_hvx(m_conn_handle, &hvx);
}


// ============================================================
//                    BLE: Flash Data Service
// ============================================================

static void flash_data_service_init(void)
{
    ret_code_t            err_code;
    ble_uuid_t            ble_uuid;
    ble_add_char_params_t add_char_params;

    ble_uuid.type = m_custom_uuid_type;
    ble_uuid.uuid = FLASH_DATA_SERVICE_UUID;

    err_code = sd_ble_gatts_service_add(BLE_GATTS_SRVC_TYPE_PRIMARY,
                                        &ble_uuid,
                                        &m_flash_data_service_handle);
    APP_ERROR_CHECK(err_code);

    // Record Count characteristic: read, 4 bytes (uint32_t)
    memset(&add_char_params, 0, sizeof(add_char_params));
    add_char_params.uuid              = FLASH_COUNT_CHAR_UUID;
    add_char_params.uuid_type         = m_custom_uuid_type;
    add_char_params.max_len           = 4;
    add_char_params.init_len          = 4;
    add_char_params.char_props.read   = 1;
    add_char_params.read_access       = SEC_OPEN;

    err_code = characteristic_add(m_flash_data_service_handle,
                                  &add_char_params,
                                  &m_flash_count_char_handles);
    APP_ERROR_CHECK(err_code);

    // Transfer Control characteristic: write 1 byte (any value starts transfer)
    memset(&add_char_params, 0, sizeof(add_char_params));
    add_char_params.uuid                     = FLASH_TRANSFER_CHAR_UUID;
    add_char_params.uuid_type                = m_custom_uuid_type;
    add_char_params.max_len                  = 1;
    add_char_params.init_len                 = 0;
    add_char_params.is_var_len               = true;
    add_char_params.char_props.write         = 1;
    add_char_params.char_props.write_wo_resp = 1;
    add_char_params.read_access              = SEC_OPEN;
    add_char_params.write_access             = SEC_OPEN;

    err_code = characteristic_add(m_flash_data_service_handle,
                                  &add_char_params,
                                  &m_flash_transfer_char_handles);
    APP_ERROR_CHECK(err_code);

    // Record Data characteristic: notify, up to 240 bytes (batched sensor records)
    memset(&add_char_params, 0, sizeof(add_char_params));
    add_char_params.uuid              = FLASH_RECORD_CHAR_UUID;
    add_char_params.uuid_type         = m_custom_uuid_type;
    add_char_params.max_len           = 12 * SENSOR_RECORD_SIZE;  // 240 bytes max batch
    add_char_params.init_len          = sizeof(sensor_reading_t);
    add_char_params.is_var_len        = true;
    add_char_params.char_props.read   = 1;
    add_char_params.char_props.notify = 1;
    add_char_params.read_access       = SEC_OPEN;
    add_char_params.cccd_write_access = SEC_OPEN;

    err_code = characteristic_add(m_flash_data_service_handle,
                                  &add_char_params,
                                  &m_flash_record_char_handles);
    APP_ERROR_CHECK(err_code);

    // Time Sync characteristic: write, 4 bytes (Unix epoch from phone)
    memset(&add_char_params, 0, sizeof(add_char_params));
    add_char_params.uuid                     = FLASH_TIMESYNC_CHAR_UUID;
    add_char_params.uuid_type                = m_custom_uuid_type;
    add_char_params.max_len                  = 4;
    add_char_params.init_len                 = 0;
    add_char_params.is_var_len               = true;
    add_char_params.char_props.write         = 1;
    add_char_params.char_props.write_wo_resp = 1;
    add_char_params.read_access              = SEC_OPEN;
    add_char_params.write_access             = SEC_OPEN;

    err_code = characteristic_add(m_flash_data_service_handle,
                                  &add_char_params,
                                  &m_flash_timesync_char_handles);
    APP_ERROR_CHECK(err_code);

    NRF_LOG_INFO("Flash data service initialized");
}


// ============================================================
//                    BLE: Vibrator Service
// ============================================================

static void vibrator_service_init(void)
{
    ret_code_t            err_code;
    ble_uuid_t            ble_uuid;
    ble_add_char_params_t add_char_params;

    ble_uuid.type = m_custom_uuid_type;
    ble_uuid.uuid = VIBRATOR_SERVICE_UUID;

    err_code = sd_ble_gatts_service_add(BLE_GATTS_SRVC_TYPE_PRIMARY,
                                        &ble_uuid,
                                        &m_vibrator_service_handle);
    APP_ERROR_CHECK(err_code);

    // 1. Control characteristic: write 1 byte (0=stop, 1=start vibrator now)
    memset(&add_char_params, 0, sizeof(add_char_params));
    add_char_params.uuid                     = VIB_CONTROL_CHAR_UUID;
    add_char_params.uuid_type                = m_custom_uuid_type;
    add_char_params.max_len                  = 1;
    add_char_params.init_len                 = 1;
    add_char_params.char_props.write         = 1;
    add_char_params.char_props.write_wo_resp = 1;
    add_char_params.read_access              = SEC_OPEN;
    add_char_params.write_access             = SEC_OPEN;

    err_code = characteristic_add(m_vibrator_service_handle,
                                  &add_char_params,
                                  &m_vib_control_char_handles);
    APP_ERROR_CHECK(err_code);

    // 2. Intensity characteristic: read + write 1 byte (0-100 duty cycle %)
    memset(&add_char_params, 0, sizeof(add_char_params));
    add_char_params.uuid                     = VIB_INTENSITY_CHAR_UUID;
    add_char_params.uuid_type                = m_custom_uuid_type;
    add_char_params.max_len                  = 1;
    add_char_params.init_len                 = 1;
    add_char_params.char_props.read          = 1;
    add_char_params.char_props.write         = 1;
    add_char_params.char_props.write_wo_resp = 1;
    add_char_params.read_access              = SEC_OPEN;
    add_char_params.write_access             = SEC_OPEN;

    err_code = characteristic_add(m_vibrator_service_handle,
                                  &add_char_params,
                                  &m_vib_intensity_char_handles);
    APP_ERROR_CHECK(err_code);

    // 3. Timer characteristic: write 4 bytes (uint32_t seconds, 0=disable timer)
    memset(&add_char_params, 0, sizeof(add_char_params));
    add_char_params.uuid                     = VIB_TIMER_CHAR_UUID;
    add_char_params.uuid_type                = m_custom_uuid_type;
    add_char_params.max_len                  = 4;
    add_char_params.init_len                 = 4;
    add_char_params.char_props.write         = 1;
    add_char_params.char_props.write_wo_resp = 1;
    add_char_params.read_access              = SEC_OPEN;
    add_char_params.write_access             = SEC_OPEN;

    err_code = characteristic_add(m_vibrator_service_handle,
                                  &add_char_params,
                                  &m_vib_timer_char_handles);
    APP_ERROR_CHECK(err_code);

    // 4. Status characteristic: read + notify, 1 byte (current mode)
    memset(&add_char_params, 0, sizeof(add_char_params));
    add_char_params.uuid              = VIB_STATUS_CHAR_UUID;
    add_char_params.uuid_type         = m_custom_uuid_type;
    add_char_params.max_len           = 1;
    add_char_params.init_len          = 1;
    add_char_params.char_props.read   = 1;
    add_char_params.char_props.notify = 1;
    add_char_params.read_access       = SEC_OPEN;
    add_char_params.cccd_write_access = SEC_OPEN;

    err_code = characteristic_add(m_vibrator_service_handle,
                                  &add_char_params,
                                  &m_vib_status_char_handles);
    APP_ERROR_CHECK(err_code);

    NRF_LOG_INFO("Vibrator service initialized");
}


static void flash_data_update_count(void)
{
    if (m_conn_handle == BLE_CONN_HANDLE_INVALID) return;

    uint32_t count = flash_sensor_get_count();
    ble_gatts_value_t gatts_value;
    memset(&gatts_value, 0, sizeof(gatts_value));
    gatts_value.len     = sizeof(count);
    gatts_value.p_value = (uint8_t *)&count;
    sd_ble_gatts_value_set(m_conn_handle, m_flash_count_char_handles.value_handle, &gatts_value);
}

static void flash_transfer_start(void)
{
    m_flash_transfer_count = flash_sensor_get_count();
    m_flash_transfer_index = 0;
    m_flash_tx_ready       = true;

    if (m_flash_transfer_count == 0)
    {
        NRF_LOG_INFO("Flash BLE: no records to send");
        return;
    }

    m_flash_transfer_active = true;
    NRF_LOG_INFO("Flash BLE: starting transfer of %d records", m_flash_transfer_count);
}

static void flash_transfer_send_next(void)
{
    if (!m_flash_transfer_active || !m_flash_tx_ready) return;
    if (m_conn_handle == BLE_CONN_HANDLE_INVALID)
    {
        m_flash_transfer_active = false;
        return;
    }

    // Get current effective MTU and calculate how many records fit
    uint16_t eff_mtu = nrf_ble_gatt_eff_mtu_get(&m_gatt, m_conn_handle);
    if (eff_mtu < 23) eff_mtu = 23;
    uint16_t max_payload = eff_mtu - 3;  // ATT notification overhead
    uint16_t records_per_pkt = max_payload / SENSOR_RECORD_SIZE;
    if (records_per_pkt == 0) records_per_pkt = 1;

    // Calculate how many records remain
    uint32_t remaining = m_flash_transfer_count - m_flash_transfer_index;
    if (remaining == 0)
    {
        m_flash_transfer_active = false;
        NRF_LOG_INFO("Flash BLE: transfer done");
        return;
    }
    uint16_t batch = (remaining < records_per_pkt) ? (uint16_t)remaining : records_per_pkt;

    // Read batch into temporary buffer (max ~12 records at MTU 247)
    uint8_t batch_buf[12 * SENSOR_RECORD_SIZE];  // 240 bytes max
    if (batch > 12) batch = 12;

    for (uint16_t i = 0; i < batch; i++)
    {
        sensor_reading_t reading = {0};
        if (!flash_sensor_read(m_flash_transfer_index + i, &reading))
        {
            batch = i;
            break;
        }
        memcpy(&batch_buf[i * SENSOR_RECORD_SIZE], &reading, SENSOR_RECORD_SIZE);
    }

    if (batch == 0)
    {
        m_flash_transfer_active = false;
        NRF_LOG_INFO("Flash BLE: transfer done");
        return;
    }

    uint16_t len = batch * SENSOR_RECORD_SIZE;
    ble_gatts_hvx_params_t hvx = {0};
    hvx.handle = m_flash_record_char_handles.value_handle;
    hvx.type   = BLE_GATT_HVX_NOTIFICATION;
    hvx.p_len  = &len;
    hvx.p_data = batch_buf;

    ret_code_t err = sd_ble_gatts_hvx(m_conn_handle, &hvx);
    if (err == NRF_ERROR_RESOURCES)
    {
        m_flash_tx_ready = false;
        return;
    }

    m_flash_transfer_index += batch;
    if (m_flash_transfer_index >= m_flash_transfer_count)
    {
        m_flash_transfer_active = false;
        NRF_LOG_INFO("Flash BLE: sent all %d records (%d per pkt)", m_flash_transfer_count, batch);
    }
}


static void sensor_update_ble(uint16_t lux_value, uint8_t db_value, int16_t temp_value)
{
    if (m_conn_handle == BLE_CONN_HANDLE_INVALID)
        return;

    ble_gatts_value_t gatts_value;

    // Update lux in GATT database
    memset(&gatts_value, 0, sizeof(gatts_value));
    gatts_value.len     = sizeof(lux_value);
    gatts_value.p_value = (uint8_t *)&lux_value;
    sd_ble_gatts_value_set(m_conn_handle, m_lux_char_handles.value_handle, &gatts_value);

    // Update dB in GATT database
    memset(&gatts_value, 0, sizeof(gatts_value));
    gatts_value.len     = sizeof(db_value);
    gatts_value.p_value = &db_value;
    sd_ble_gatts_value_set(m_conn_handle, m_db_char_handles.value_handle, &gatts_value);

    // Update temperature in GATT database
    memset(&gatts_value, 0, sizeof(gatts_value));
    gatts_value.len     = sizeof(temp_value);
    gatts_value.p_value = (uint8_t *)&temp_value;
    sd_ble_gatts_value_set(m_conn_handle, m_temp_char_handles.value_handle, &gatts_value);

    // Send lux notification (errors ignored if not subscribed)
    {
        uint16_t len = sizeof(lux_value);
        ble_gatts_hvx_params_t hvx = {0};
        hvx.handle = m_lux_char_handles.value_handle;
        hvx.type   = BLE_GATT_HVX_NOTIFICATION;
        hvx.p_len  = &len;
        hvx.p_data = (uint8_t *)&lux_value;
        sd_ble_gatts_hvx(m_conn_handle, &hvx);
    }

    // Send dB notification
    {
        uint16_t len = sizeof(db_value);
        ble_gatts_hvx_params_t hvx = {0};
        hvx.handle = m_db_char_handles.value_handle;
        hvx.type   = BLE_GATT_HVX_NOTIFICATION;
        hvx.p_len  = &len;
        hvx.p_data = &db_value;
        sd_ble_gatts_hvx(m_conn_handle, &hvx);
    }

    // Send temperature notification
    {
        uint16_t len = sizeof(temp_value);
        ble_gatts_hvx_params_t hvx = {0};
        hvx.handle = m_temp_char_handles.value_handle;
        hvx.type   = BLE_GATT_HVX_NOTIFICATION;
        hvx.p_len  = &len;
        hvx.p_data = (uint8_t *)&temp_value;
        sd_ble_gatts_hvx(m_conn_handle, &hvx);
    }
}


// ============================================================
//                    BLE: LED Write Handler (LBS commented out)
// ============================================================

// static void led_write_handler(uint16_t conn_handle, ble_lbs_t * p_lbs, uint8_t led_state)
// {
//     if (led_state)
//     {
//         bsp_board_led_on(LEDBUTTON_LED);
//         NRF_LOG_INFO("LED ON");
//     }
//     else
//     {
//         bsp_board_led_off(LEDBUTTON_LED);
//         NRF_LOG_INFO("LED OFF");
//     }
// }


// ============================================================
//                    BLE: Services Init
// ============================================================

static void services_init(void)
{
    ret_code_t         err_code;
    nrf_ble_qwr_init_t qwr_init = {0};

    qwr_init.error_handler = nrf_qwr_error_handler;
    err_code = nrf_ble_qwr_init(&m_qwr, &qwr_init);
    APP_ERROR_CHECK(err_code);

    // LBS commented out: no physical button/LED on real PCB
    // ble_lbs_init_t lbs_init = {0};
    // lbs_init.led_write_handler = led_write_handler;
    // err_code = ble_lbs_init(&m_lbs, &lbs_init);
    // APP_ERROR_CHECK(err_code);

    auth_service_init();
    sensor_service_init();
    battery_service_init();
    flash_data_service_init();
    vibrator_service_init();
}


// ============================================================
//                    BLE: Connection Parameters
// ============================================================

static void on_conn_params_evt(ble_conn_params_evt_t * p_evt)
{
    if (p_evt->evt_type == BLE_CONN_PARAMS_EVT_FAILED)
    {
        ret_code_t err_code = sd_ble_gap_disconnect(m_conn_handle,
                                                     BLE_HCI_CONN_INTERVAL_UNACCEPTABLE);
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


// ============================================================
//                    BLE: Advertising Start
// ============================================================

static void advertising_start(void)
{
    ret_code_t err_code = sd_ble_gap_adv_start(m_adv_handle, APP_BLE_CONN_CFG_TAG);
    APP_ERROR_CHECK(err_code);
    bsp_board_led_on(ADVERTISING_LED);
}


// ============================================================
//                    BLE: Event Handler
// ============================================================

static void ble_evt_handler(ble_evt_t const * p_ble_evt, void * p_context)
{
    ret_code_t err_code;

    switch (p_ble_evt->header.evt_id)
    {
        case BLE_GAP_EVT_CONNECTED:
            NRF_LOG_INFO("Connected - standard mode");
            bsp_board_led_on(CONNECTED_LED);
            bsp_board_led_off(ADVERTISING_LED);
            m_conn_handle = p_ble_evt->evt.gap_evt.conn_handle;
            err_code = nrf_ble_qwr_conn_handle_assign(&m_qwr, m_conn_handle);
            APP_ERROR_CHECK(err_code);

            // Stop fast-mode timer, stay connected as long as needed
            app_timer_stop(m_ble_active_timer_id);
            m_ble_fast_mode = false;

            flash_data_update_count();

            m_authenticated = false;
            err_code = app_timer_start(m_auth_timer_id, AUTH_TIMEOUT_INTERVAL, NULL);
            APP_ERROR_CHECK(err_code);
            NRF_LOG_INFO("Auth timer started - 30s to authenticate");
            break;

        case BLE_GAP_EVT_DISCONNECTED:
            NRF_LOG_INFO("Disconnected");
            bsp_board_led_off(CONNECTED_LED);
            m_conn_handle = BLE_CONN_HANDLE_INVALID;
            m_flash_transfer_active = false;

            app_timer_stop(m_auth_timer_id);
            m_authenticated = false;

            // Always restart advertising in slow mode after disconnect
            advertising_set_interval(APP_ADV_INTERVAL_SLOW);
            NRF_LOG_INFO("BLE: slow advertising (2s)");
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

        case BLE_GATTS_EVT_WRITE:
        {
            ble_gatts_evt_write_t const * p_evt_write =
                &p_ble_evt->evt.gatts_evt.params.write;

            if (p_evt_write->handle == m_auth_char_handles.value_handle)
            {
                auth_write_handler(p_evt_write->data, p_evt_write->len);
            }
            else if (p_evt_write->handle == m_flash_transfer_char_handles.value_handle)
            {
                flash_transfer_start();
            }
            else if (p_evt_write->handle == m_flash_timesync_char_handles.value_handle
                     && p_evt_write->len == 4)
            {
                memcpy(&m_time_sync_epoch, p_evt_write->data, 4);
                m_time_sync_boot_seconds = m_boot_seconds;
                m_time_synced = true;
                NRF_LOG_INFO("Time synced: epoch=%d at boot_sec=%d",
                             m_time_sync_epoch, m_time_sync_boot_seconds);
            }
            // --- Vibrator: Control (0x152E) ---
            else if (p_evt_write->handle == m_vib_control_char_handles.value_handle
                     && p_evt_write->len == 1)
            {
                uint8_t cmd = p_evt_write->data[0];
                if (cmd == 0)
                {
                    // Stop vibrator and any running timer
                    vibrator_stop();
                    NRF_LOG_INFO("Vibrator: stopped via control");
                }
                else
                {
                    // Start vibrator immediately at current intensity
                    nrfx_pwm_stop(&m_pwm0, false);
                    app_timer_stop(m_vib_countdown_timer_id);
                    app_timer_stop(m_vib_duration_timer_id);
                    vibrator_start(m_vib_intensity);
                    m_vib_mode = VIB_MODE_RUNNING;
                    vib_status_notify(VIB_MODE_RUNNING);
                    NRF_LOG_INFO("Vibrator: started at %d%%", m_vib_intensity);
                }
            }
            // --- Vibrator: Intensity (0x1531) ---
            else if (p_evt_write->handle == m_vib_intensity_char_handles.value_handle
                     && p_evt_write->len == 1)
            {
                uint8_t intensity = p_evt_write->data[0];
                if (intensity > 100) intensity = 100;
                m_vib_intensity = intensity;

                // Update GATT value so phone can read it back
                ble_gatts_value_t gatts_value;
                memset(&gatts_value, 0, sizeof(gatts_value));
                gatts_value.len     = 1;
                gatts_value.p_value = &m_vib_intensity;
                sd_ble_gatts_value_set(m_conn_handle,
                                       m_vib_intensity_char_handles.value_handle,
                                       &gatts_value);

                // If motor is currently running, update duty cycle live
                if (m_vib_mode == VIB_MODE_RUNNING)
                {
                    vibrator_start(m_vib_intensity);
                }
                NRF_LOG_INFO("Vibrator: intensity set to %d%%", m_vib_intensity);
            }
            // --- Vibrator: Timer (0x1532) ---
            else if (p_evt_write->handle == m_vib_timer_char_handles.value_handle
                     && p_evt_write->len == 4)
            {
                uint32_t seconds = 0;
                memcpy(&seconds, p_evt_write->data, 4);
                if (seconds > 86400) seconds = 86400;

                // Stop current cycle
                nrfx_pwm_stop(&m_pwm0, false);
                app_timer_stop(m_vib_countdown_timer_id);
                app_timer_stop(m_vib_duration_timer_id);

                if (seconds == 0)
                {
                    m_vib_mode = VIB_MODE_STOP;
                    m_vib_timer_value = 0;
                    vib_status_notify(VIB_MODE_STOP);
                    NRF_LOG_INFO("Vibrator: timer disabled");
                }
                else
                {
                    m_vib_mode = VIB_MODE_TIMER;
                    m_vib_timer_value = seconds;
                    vibrator_start_countdown(seconds);
                    vib_status_notify(VIB_MODE_TIMER);
                    NRF_LOG_INFO("Vibrator: timer set to %d seconds", seconds);
                }
            }
        } break;

        case BLE_GATTS_EVT_HVN_TX_COMPLETE:
            m_flash_tx_ready = true;
            break;

        case BLE_GATTS_EVT_SYS_ATTR_MISSING:
            err_code = sd_ble_gatts_sys_attr_set(m_conn_handle, NULL, 0, 0);
            APP_ERROR_CHECK(err_code);
            break;

        case BLE_GATTC_EVT_TIMEOUT:
            NRF_LOG_DEBUG("GATT Client Timeout.");
            err_code = sd_ble_gap_disconnect(p_ble_evt->evt.gattc_evt.conn_handle,
                                             BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
            APP_ERROR_CHECK(err_code);
            break;

        case BLE_GATTS_EVT_TIMEOUT:
            NRF_LOG_DEBUG("GATT Server Timeout.");
            err_code = sd_ble_gap_disconnect(p_ble_evt->evt.gatts_evt.conn_handle,
                                             BLE_HCI_REMOTE_USER_TERMINATED_CONNECTION);
            APP_ERROR_CHECK(err_code);
            break;

        default:
            break;
    }
}


// ============================================================
//                    BLE: Stack Init
// ============================================================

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


// ============================================================
//                    Button Handler (LBS commented out)
// ============================================================

// static void button_event_handler(uint8_t pin_no, uint8_t button_action)
// {
//     ret_code_t err_code;
//     switch (pin_no)
//     {
//         case LEDBUTTON_BUTTON:
//             NRF_LOG_INFO("Send button state change.");
//             err_code = ble_lbs_on_button_change(m_conn_handle, &m_lbs, button_action);
//             if (err_code != NRF_SUCCESS &&
//                 err_code != BLE_ERROR_INVALID_CONN_HANDLE &&
//                 err_code != NRF_ERROR_INVALID_STATE &&
//                 err_code != BLE_ERROR_GATTS_SYS_ATTR_MISSING)
//             {
//                 APP_ERROR_CHECK(err_code);
//             }
//             break;
//         default:
//             APP_ERROR_HANDLER(pin_no);
//             break;
//     }
// }

// static void buttons_init(void)
// {
//     static app_button_cfg_t buttons[] =
//     {
//         {LEDBUTTON_BUTTON, false, BUTTON_PULL, button_event_handler}
//     };
//     APP_ERROR_CHECK(app_button_init(buttons, ARRAY_SIZE(buttons),
//                                     BUTTON_DETECTION_DELAY));
// }


// ============================================================
//                    Misc Init
// ============================================================

static void log_init(void)
{
    ret_code_t err_code = NRF_LOG_INIT(NULL);
    APP_ERROR_CHECK(err_code);
    NRF_LOG_DEFAULT_BACKENDS_INIT();
}

static void power_management_init(void)
{
    APP_ERROR_CHECK(nrf_pwr_mgmt_init());
}

static void idle_state_handle(void)
{
    if (NRF_LOG_PROCESS() == false)
    {
        nrf_pwr_mgmt_run();
    }
}


// ============================================================
//                    Sensor Read & Update
// ============================================================

static void read_and_update_sensors(void)
{
    m_boot_seconds += 60;  // Track elapsed time (60s per reading)

    uint16_t lux_int = 0;
    uint32_t lux_x100 = 0;
    uint8_t  db_val  = 0;

    // Read ambient light sensor
    if (apds9306_data_ready())
    {
        uint32_t als_raw;
        if (apds9306_read_als(&als_raw))
        {
            lux_x100 = apds9306_get_lux_x100(als_raw);
            lux_int = (lux_x100 > 6553500UL) ? 65535 : (uint16_t)(lux_x100 / 100);

            NRF_LOG_INFO("Light: %d.%02d lux", lux_x100 / 100, lux_x100 % 100);
        }
    }

    // Compute dB from PDM microphone
    db_val = compute_db();
    NRF_LOG_INFO("Sound: %d dB (relative)", db_val);

    // Read MCP9700 temperature sensor on P0.29
    // MCP9700: Vout = TC * Ta + V0c, where TC = 10 mV/C, V0c = 500 mV
    // Ta = (Vout_mV - 500) / 10
    int16_t adc_raw = adc_read_channel(ADC_CHANNEL_TEMP);
    int32_t mv = (adc_raw * 3600) / 1024;
    int32_t temp_c_x10 = (mv - 500);  // x10 to keep one decimal place
    int32_t temp_whole = temp_c_x10 / 10;
    int32_t temp_frac  = (temp_c_x10 >= 0) ? (temp_c_x10 % 10) : ((-temp_c_x10) % 10);
    NRF_LOG_INFO("Temp: %d.%d C (%d mV)", temp_whole, temp_frac, mv);

    // Print last measured battery voltage (updated every 1 min by battery timer)
    NRF_LOG_INFO("Battery: %d.%02d V (%d mV)", m_batt_mv / 1000, (m_batt_mv % 1000) / 10, m_batt_mv);

    // Store sensor readings to flash circular buffer (integer values)
    flash_sensor_store(temp_c_x10, (int32_t)lux_x100, (int32_t)db_val);
    flash_data_update_count();

    // Update BLE characteristics and send notifications (temp in 0.1°C units)
    sensor_update_ble(lux_int, db_val, (int16_t)temp_c_x10);
}


// ============================================================
//                    Main
// ============================================================

int main(void)
{

    nrf_gpio_cfg_output(20);
    nrf_gpio_pin_clear(20);          // P0.20 LOW at firmware start

    nrf_gpio_cfg_output(VBAT_EN_PIN);
    nrf_gpio_pin_set(VBAT_EN_PIN);   // Disabled by default, battery_measure() toggles it
    // Initialize core
    log_init();
    NRF_LOG_INFO(">> log_init done");  NRF_LOG_FLUSH();
    leds_init();
    NRF_LOG_INFO(">> leds_init done"); NRF_LOG_FLUSH();
    timers_init();
    NRF_LOG_INFO(">> timers_init done"); NRF_LOG_FLUSH();
    // buttons_init();  // LBS commented out
    // NRF_LOG_INFO(">> buttons_init done"); NRF_LOG_FLUSH();
    power_management_init();
    NRF_LOG_INFO(">> power_mgmt done"); NRF_LOG_FLUSH();

    // Initialize BLE
    ble_stack_init();
    NRF_LOG_INFO(">> ble_stack done"); NRF_LOG_FLUSH();
    gap_params_init();
    NRF_LOG_INFO(">> gap done"); NRF_LOG_FLUSH();
    gatt_init();
    NRF_LOG_INFO(">> gatt done"); NRF_LOG_FLUSH();
    services_init();
    NRF_LOG_INFO(">> services done"); NRF_LOG_FLUSH();
    advertising_init();
    NRF_LOG_INFO(">> adv done"); NRF_LOG_FLUSH();
    conn_params_init();
    NRF_LOG_INFO(">> conn_params done"); NRF_LOG_FLUSH();

    // Initialize sensors
    twi_init();
    NRF_LOG_INFO(">> twi done"); NRF_LOG_FLUSH();
    if (!apds9306_init())
    {
        NRF_LOG_ERROR("APDS-9306 init failed!");
    }
    NRF_LOG_INFO(">> apds done"); NRF_LOG_FLUSH();

    pdm_init_sensor();
    NRF_LOG_INFO(">> pdm done"); NRF_LOG_FLUSH();
    // PDM starts on-demand before each sensor read (not continuous)

    gpio_int_init();
    NRF_LOG_INFO(">> gpio_int done"); NRF_LOG_FLUSH();

    adc_init();
    NRF_LOG_INFO(">> adc done"); NRF_LOG_FLUSH();

    pwm_init();
    NRF_LOG_INFO(">> pwm done"); NRF_LOG_FLUSH();

    flash_sensor_init();
    NRF_LOG_INFO(">> flash_sensor done"); NRF_LOG_FLUSH();

    // Set authentication ID
    m_unique_id = FIXED_AUTH_ID;
    NRF_LOG_INFO("Auth ID: %06d", m_unique_id);

    // Take initial battery measurement
    battery_measure();

    // Start advertising in slow mode and timers
    NRF_LOG_INFO("Smart Charger started");
    advertising_start();  // Starts with slow interval (configured in advertising_init)
    APP_ERROR_CHECK(app_timer_start(m_pdm_prewake_timer_id, PDM_PREWAKE_INTERVAL, NULL));
    APP_ERROR_CHECK(app_timer_start(m_sensor_timer_id, SENSOR_READ_INTERVAL, NULL));
    APP_ERROR_CHECK(app_timer_start(m_batt_timer_id, BATT_READ_INTERVAL, NULL));

    // Do an initial PDM start for the first sensor read
    nrfx_pdm_start();

    // Main loop
    for (;;)
    {
        if (m_gpio_int_triggered)
        {
            m_gpio_int_triggered = false;
            uint32_t pin_state = nrf_gpio_pin_read(GPIO_INT_PIN);
            NRF_LOG_INFO("Hall sensor P0.28: %d", pin_state);

            battery_show_led();
            ble_wake();
        }
        if (m_usb_detect_triggered)
        {
            m_usb_detect_triggered = false;
            uint32_t usb_state = nrf_gpio_pin_read(USB_DETECT_PIN);
            NRF_LOG_INFO("USB cable P0.30: %s", usb_state ? "HIGH" : "LOW");

            battery_show_led();
            ble_wake();
        }
        if (m_ble_sleep_pending)
        {
            m_ble_sleep_pending = false;
            m_ble_fast_mode = false;
            if (m_conn_handle == BLE_CONN_HANDLE_INVALID)
            {
                advertising_set_interval(APP_ADV_INTERVAL_SLOW);
                bsp_board_led_off(ADVERTISING_LED);
            }
            NRF_LOG_INFO("BLE: slow advertising (2s)");
        }
        if (m_batt_read_pending)
        {
            m_batt_read_pending = false;
            battery_measure();
            battery_update_ble();
        }
        if (m_pdm_wake_pending)
        {
            m_pdm_wake_pending = false;
            nrfx_pdm_start();
            NRF_LOG_DEBUG("PDM: started (pre-wake)");
        }
        if (m_sensor_read_pending)
        {
            m_sensor_read_pending = false;
            read_and_update_sensors();
            nrfx_pdm_stop();
            NRF_LOG_DEBUG("PDM: stopped (post-read)");
        }
        if (m_flash_transfer_active)
        {
            flash_transfer_send_next();
        }
        if (m_vib_timer_expired)
        {
            m_vib_timer_expired = false;
            // Countdown finished: vibrate at current intensity for 5 seconds
            vibrator_start(m_vib_intensity);
            m_vib_mode = VIB_MODE_RUNNING;
            vib_status_notify(VIB_MODE_RUNNING);
            app_timer_start(m_vib_duration_timer_id, APP_TIMER_TICKS(5000), NULL);
            NRF_LOG_INFO("Vibrator: countdown expired, running 5s at %d%%", m_vib_intensity);
        }
        if (m_vib_stop_pending)
        {
            m_vib_stop_pending = false;
            nrfx_pwm_stop(&m_pwm0, false);

            if (m_vib_mode == VIB_MODE_TIMER && m_vib_timer_value > 0)
            {
                // Restart countdown for repeating timer mode
                vibrator_start_countdown(m_vib_timer_value);
                vib_status_notify(VIB_MODE_TIMER);
                NRF_LOG_INFO("Vibrator: restarting countdown %d seconds", m_vib_timer_value);
            }
            else
            {
                vibrator_stop();
            }
        }
        idle_state_handle();
    }
}
