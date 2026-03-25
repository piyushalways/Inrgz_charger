#ifndef PIN_CONFIG_H
#define PIN_CONFIG_H

#include "nrf_saadc.h"

/* PDM microphone (T3902) */
#define PIN_PDM_CLK         7
#define PIN_PDM_DIN         8
#define PIN_PDM_SELECT      6   /* LOW = RIGHT channel */

/* Haptic motor — PWM0 ch0 */
#define PIN_HAPTIC_PWM      13

/* Always-on probe enables (outputs held HIGH at boot) */
#define PIN_VBAT_EN         15
#define PIN_VBUS_EN         20

/* Boost converter enable — HIGH = DUSQ device charging */
#define PIN_BOOST_EN        11

/* LED outputs (active-low sink: pin_clear = ON, pin_set = OFF) */
#define PIN_LED_GREEN       22
#define PIN_LED_BLUE        23
#define PIN_LED_RED         24

/* I2C — APDS-9306 ambient light sensor */
#define PIN_I2C_SDA         26
#define PIN_I2C_SCL         27

/* Hall effect sensor — GPIOTE toggle sense, pullup */
#define PIN_HALL            28

/* MCP9700 temperature — SAADC AIN5 (P0.29) */
#define PIN_TEMP_AIN        NRF_SAADC_INPUT_AIN5

/* USB cable detection — GPIOTE toggle sense, no pull */
#define PIN_USB_DETECT      30

/* Battery voltage — SAADC AIN7 (P0.31), 2:1 divider */
#define PIN_BATT_AIN        NRF_SAADC_INPUT_AIN7

#endif /* PIN_CONFIG_H */
