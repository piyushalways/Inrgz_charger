#ifndef BLE_CONFIG_H
#define BLE_CONFIG_H

#include "app_util.h"

/* Device identity */
#define BLE_DEVICE_NAME             "DUSQ_CHARGER"

/* Advertising intervals */
#define BLE_ADV_INTERVAL_SLOW       MSEC_TO_UNITS(2000, UNIT_0_625_MS)  /* 2 s */
#define BLE_ADV_INTERVAL_FAST       MSEC_TO_UNITS(40,   UNIT_0_625_MS)  /* 40 ms */
#define BLE_ADV_DURATION_UNLIMITED  0

/* MTU and Data Length Extension */
#define BLE_MTU_SIZE                185u
#define BLE_DLE_MAX_OCTETS          251u

/* Connection parameters */
#define BLE_MIN_CONN_INTERVAL       MSEC_TO_UNITS(100, UNIT_1_25_MS)
#define BLE_MAX_CONN_INTERVAL       MSEC_TO_UNITS(200, UNIT_1_25_MS)
#define BLE_SLAVE_LATENCY           0u
#define BLE_CONN_SUP_TIMEOUT        MSEC_TO_UNITS(4000, UNIT_10_MS)

/* Connection parameter update — timer ticks computed in ble_svc.c */
#define BLE_FIRST_CONN_PARAMS_UPDATE_DELAY_MS  5000u
#define BLE_NEXT_CONN_PARAMS_UPDATE_DELAY_MS   30000u
#define BLE_MAX_CONN_PARAMS_UPDATE_COUNT       3u

/* SoftDevice / BLE stack tags */
#define APP_BLE_CONN_CFG_TAG        1u
#define APP_BLE_OBSERVER_PRIO       3u

/* Custom base UUID: 23D1BCEA-5F78-2315-DEEF-1212-xxxx-0000
 * Stored little-endian (LSB first) for sd_ble_uuid_vs_add().
 * The 12th/13th bytes (index 2/3) are the 16-bit UUID field — set to 0x0000 as placeholder.
 */
#define BLE_BASE_UUID               {{0x00, 0x00, 0x12, 0x12, 0xEF, 0xDE, 0x15, 0x23, \
                                       0x78, 0x5F, 0xEA, 0xBC, 0xD1, 0x23, 0x00, 0x00}}

/* Service UUIDs (16-bit shorts within the custom base)
 * Sequential: 0x1523–0x1533 */

/* Auth Service */
#define UUID_AUTH_SERVICE           0x1523u
#define UUID_AUTH_CHAR              0x1524u

/* Sensor Service */
#define UUID_SENSOR_SERVICE         0x1525u
#define UUID_LUX_CHAR               0x1526u
#define UUID_DB_CHAR                0x1527u
#define UUID_TEMP_CHAR              0x1528u
#define UUID_STATUS_CHAR            0x1529u  /* debug status — 10 bytes packed */

/* Flash Data Service */
#define UUID_FLASH_SERVICE          0x152Au
#define UUID_COUNT_CHAR             0x152Bu
/* 0x152C reserved (Transfer removed — merged into Record) */
#define UUID_RECORD_CHAR            0x152Du
#define UUID_TIMESYNC_CHAR          0x152Eu

/* Haptic Motor Service */
#define UUID_HAPTIC_SERVICE         0x152Fu
#define UUID_HAPTIC_CTL_CHAR        0x1530u
#define UUID_HAPTIC_INTENSITY_CHAR  0x1531u
#define UUID_HAPTIC_TIMER_CHAR      0x1532u
#define UUID_HAPTIC_STATUS_CHAR     0x1533u

/* Standard Battery Service (SIG) */
#define UUID_BATT_SERVICE           0x180Fu
#define UUID_BATT_LEVEL_CHAR        0x2A19u

#endif /* BLE_CONFIG_H */
