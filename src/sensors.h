#ifndef SENSORS_H
#define SENSORS_H

#include <stdint.h>

typedef struct __attribute__((packed)) {
    uint32_t timestamp;   /* Unix epoch or boot_seconds */
    int8_t   temp;        /* °C  — error marker: 127 */
    uint8_t  db;          /* dB  — error marker: 0xFF */
    uint16_t lux;         /* lux — error marker: 0xFFFF */
} sensor_record_t;

void sensors_init(void);
void sensors_start_mic(void);
void sensors_read_all(sensor_record_t * p_out, uint32_t timestamp);
uint8_t sensors_batt_percent(void);

#endif /* SENSORS_H */
