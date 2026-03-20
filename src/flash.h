#ifndef FLASH_H
#define FLASH_H

#include <stdint.h>
#include "sensors.h"

void     flash_init(void);
void     flash_write_record(const sensor_record_t * p_rec);
uint32_t flash_record_count(void);
void     flash_start_transfer(uint16_t conn_handle);
void     flash_send_next(void);

#endif /* FLASH_H */
