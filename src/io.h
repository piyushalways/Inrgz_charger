#ifndef IO_H
#define IO_H

#include <stdint.h>
#include <stdbool.h>

typedef enum {
    LED_RED   = 0,
    LED_GREEN = 1,
    LED_BLUE  = 2,
} led_color_t;

void io_init(void);
void io_led_set(led_color_t color, bool on);
void io_led_all_off(void);
void io_boost_enable(bool en);
bool io_boost_is_enabled(void);
bool io_hall_is_closed(void);
bool io_usb_is_connected(void);
void io_haptic_start(uint8_t intensity_pct, uint32_t duration_ms);
void io_haptic_stop(void);
void io_haptic_set_intensity(uint8_t intensity_pct);

#endif /* IO_H */
