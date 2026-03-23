#ifndef BLE_SVC_H
#define BLE_SVC_H

#include <stdint.h>
#include <stdbool.h>
#include "sensors.h"

void ble_svc_init(void);
void ble_svc_advertising_start_slow(void);
void ble_svc_advertising_start_fast(void);
void ble_svc_advertising_stop(void);
bool ble_svc_is_authenticated(void);
uint16_t ble_svc_conn_handle(void);
void ble_svc_notify_sensor(const sensor_record_t * p_rec, uint8_t batt_pct);
void ble_svc_notify_status(void);
void ble_svc_flash_notify_record(const uint8_t * p_data, uint16_t len);
void ble_svc_update_flash_count(void);
void ble_svc_haptic_notify_status(uint8_t status);
uint8_t ble_svc_haptic_intensity(void);
void ble_svc_bas_update(uint8_t pct);
void ble_svc_disconnect(void);

#endif /* BLE_SVC_H */
