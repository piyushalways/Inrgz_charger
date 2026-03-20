#ifndef APP_CONFIG_H
#define APP_CONFIG_H

/* System states — shared between main.c and ble_svc.c */
typedef enum {
    SYS_INIT            = 0,
    SYS_SLOW_ADV        = 1,
    SYS_FAST_ADV        = 2,
    SYS_CONNECTED       = 3,
    SYS_AUTHENTICATED   = 4,
    SYS_FLASH_TRANSFER  = 5,
    SYS_ERROR           = 6,
} sys_state_t;

sys_state_t app_sys_state(void);

/* Flash layout — nRF52810 (192 KB, 4 KB pages)
 * Pages 0–24  : SoftDevice S112
 * Pages 25–38 : Application code  (0x19000–0x26FFF, 56 KB)
 * Page  39    : Metadata           (0x27000–0x27FFF,  4 KB)
 * Pages 40–47 : Sensor data        (0x28000–0x2FFFF, 32 KB)
 */
#define FLASH_PAGE_SIZE             4096u
#define FLASH_META_PAGE             39u
#define FLASH_DATA_FIRST_PAGE       40u
#define FLASH_DATA_LAST_PAGE        47u
#define FLASH_META_ADDR             (FLASH_META_PAGE       * FLASH_PAGE_SIZE)  /* 0x27000 */
#define FLASH_DATA_START_ADDR       (FLASH_DATA_FIRST_PAGE * FLASH_PAGE_SIZE)  /* 0x28000 */
#define FLASH_DATA_END_ADDR         ((FLASH_DATA_LAST_PAGE + 1u) * FLASH_PAGE_SIZE) /* 0x30000 */
#define FLASH_DATA_PAGE_COUNT       (FLASH_DATA_LAST_PAGE - FLASH_DATA_FIRST_PAGE + 1u) /* 8 */
#define FLASH_RECORD_SIZE           8u      /* sizeof(sensor_record_t) */
#define FLASH_RECORDS_PER_PAGE      (FLASH_PAGE_SIZE / FLASH_RECORD_SIZE)      /* 512 */
#define FLASH_RECORD_COUNT_MAX      (FLASH_DATA_PAGE_COUNT * FLASH_RECORDS_PER_PAGE) /* 4096 */

/* Metadata format */
#define FLASH_META_VERSION          1u

/* Timer intervals */
#define SENSOR_PERIOD_MS            60000u  /* 60 s */
#define MIC_PRESTART_MS             55000u  /* 55 s — PDM starts 5s before sensor read */
#define AUTH_TIMEOUT_MS             30000u  /* 30 s */
#define LED_OFF_MS                  5000u   /* 5 s */
#define ADV_FAST_MS                 10000u  /* 10 s fast-adv window */
#define BOOST_OFF_MS                7200000u /* 2 h */

/* WDT */
#define WDT_TIMEOUT_MS              5000u

/* Battery thresholds (mV) */
#define BATT_FULL_MV                4200u
#define BATT_EMPTY_MV               3300u
#define BATT_LOW_MV                 3500u
#define BATT_CRITICAL_MV            3300u
#define BATT_USB_CHARGING_THRESH_MV 4000u  /* below = charging, above = full */

/* Authentication PIN (6 raw bytes: 0x00 0x00 0x00 0x00 0x00 0x00) */
#define AUTH_PIN_LEN                6u
static const uint8_t AUTH_PIN[AUTH_PIN_LEN] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00};

/* BLE bulk transfer */
#define FLASH_TX_RECORDS_PER_PKT    22u     /* 22 * 8 = 176 bytes < 182 byte payload */

/* Scheduler */
#define SCHED_MAX_EVENT_DATA_SIZE   4u
#define SCHED_QUEUE_SIZE            16u

/* -------------------------------------------------------------------------
 * Event flags — set atomically from ISR / timer callbacks, cleared in main loop
 * ---------------------------------------------------------------------- */
#define EVT_HALL_CHANGE     (1u << 0)
#define EVT_USB_CHANGE      (1u << 1)
#define EVT_SENSOR_TICK     (1u << 2)
#define EVT_MIC_START       (1u << 3)
#define EVT_BLE_ADV_TIMEOUT (1u << 4)
#define EVT_HAPTIC_TICK     (1u << 5)
#define EVT_BLE_WRITE       (1u << 6)
#define EVT_FLASH_TX        (1u << 7)
#define EVT_AUTH_TIMEOUT    (1u << 8)
#define EVT_LED_OFF         (1u << 9)
#define EVT_MIC_DONE        (1u << 10)
#define EVT_BOOST_OFF       (1u << 11)

/* Posted atomically from ISR context — defined in main.c */
void app_evt_set(uint32_t evt_mask);

#endif /* APP_CONFIG_H */
