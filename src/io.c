#include "io.h"
#include "pin_config.h"
#include "app_config.h"

#include "nrf_gpio.h"
#include "nrfx_gpiote.h"
#include "nrfx_pwm.h"
#include "app_error.h"
#include "nrf_log.h"

/* -------------------------------------------------------------------------
 * PWM0 — haptic motor
 * ---------------------------------------------------------------------- */
static nrfx_pwm_t m_pwm = NRFX_PWM_INSTANCE(0);

/* Single common-mode duty-cycle value.
 * nRF PWM is active-low: compare = TOP - duty.
 * top_value = 100, so compare 0 = always HIGH, compare 100 = always LOW. */
static nrf_pwm_values_common_t m_pwm_duty;

static const nrf_pwm_sequence_t m_pwm_seq = {
    .values.p_common = &m_pwm_duty,
    .length          = NRF_PWM_VALUES_LENGTH(m_pwm_duty),
    .repeats         = 0,
    .end_delay       = 0,
};

static bool m_boost_active = false;

/* -------------------------------------------------------------------------
 * GPIOTE handlers — called from interrupt context
 * ---------------------------------------------------------------------- */
static void hall_handler(nrfx_gpiote_pin_t pin, nrf_gpiote_polarity_t action)
{
    (void)pin; (void)action;
    app_evt_set(EVT_HALL_CHANGE);
}

static void usb_detect_handler(nrfx_gpiote_pin_t pin, nrf_gpiote_polarity_t action)
{
    (void)pin; (void)action;
    app_evt_set(EVT_USB_CHANGE);
}

/* -------------------------------------------------------------------------
 * io_init
 * ---------------------------------------------------------------------- */
void io_init(void)
{
    NRF_LOG_INFO("[IO]    ---- init ----");
    /* --- Static outputs -------------------------------------------------- */
    /* VBAT_EN, VBUS_EN: keep probes powered at boot */
    nrf_gpio_cfg_output(PIN_VBAT_EN);
    nrf_gpio_pin_set(PIN_VBAT_EN);

    nrf_gpio_cfg_output(PIN_VBUS_EN);
    nrf_gpio_pin_set(PIN_VBUS_EN);

    /* BOOST_EN: off at boot — enabled when lid closes */
    nrf_gpio_cfg_output(PIN_BOOST_EN);
    nrf_gpio_pin_clear(PIN_BOOST_EN);

    /* --- LEDs (active-low sink: clear = ON, set = OFF) ------------------- */
    nrf_gpio_cfg_output(PIN_LED_RED);
    nrf_gpio_pin_set(PIN_LED_RED);      /* OFF */

    nrf_gpio_cfg_output(PIN_LED_GREEN);
    nrf_gpio_pin_set(PIN_LED_GREEN);    /* OFF */

    nrf_gpio_cfg_output(PIN_LED_BLUE);
    nrf_gpio_pin_set(PIN_LED_BLUE);     /* OFF */

    /* --- GPIOTE ----------------------------------------------------------- */
    APP_ERROR_CHECK(nrfx_gpiote_init());

    /* Hall sensor: pullup, toggle sense, low-power PORT event */
    nrfx_gpiote_in_config_t hall_cfg = NRFX_GPIOTE_CONFIG_IN_SENSE_TOGGLE(false);
    hall_cfg.pull = NRF_GPIO_PIN_PULLUP;
    APP_ERROR_CHECK(nrfx_gpiote_in_init(PIN_HALL, &hall_cfg, hall_handler));
    nrfx_gpiote_in_event_enable(PIN_HALL, true);

    /* USB detect: no pull, toggle sense, low-power PORT event */
    nrfx_gpiote_in_config_t usb_cfg = NRFX_GPIOTE_CONFIG_IN_SENSE_TOGGLE(false);
    usb_cfg.pull = NRF_GPIO_PIN_NOPULL;
    APP_ERROR_CHECK(nrfx_gpiote_in_init(PIN_USB_DETECT, &usb_cfg, usb_detect_handler));
    nrfx_gpiote_in_event_enable(PIN_USB_DETECT, true);

    /* --- PWM0 — haptic motor --------------------------------------------- */
    nrfx_pwm_config_t pwm_cfg = {
        .output_pins = {
            PIN_HAPTIC_PWM,
            NRFX_PWM_PIN_NOT_USED,
            NRFX_PWM_PIN_NOT_USED,
            NRFX_PWM_PIN_NOT_USED,
        },
        .irq_priority = APP_IRQ_PRIORITY_LOWEST,
        .base_clock   = NRF_PWM_CLK_1MHz,   /* 1 MHz base */
        .count_mode   = NRF_PWM_MODE_UP,
        .top_value    = 100u,                /* period = 100 µs = 10 kHz */
        .load_mode    = NRF_PWM_LOAD_COMMON,
        .step_mode    = NRF_PWM_STEP_AUTO,
    };
    APP_ERROR_CHECK(nrfx_pwm_init(&m_pwm, &pwm_cfg, NULL));

    NRF_LOG_INFO("[IO] Init complete");
}

/* -------------------------------------------------------------------------
 * LED control
 * ---------------------------------------------------------------------- */
void io_led_set(led_color_t color, bool on)
{
    uint32_t pin;
    switch (color) {
        case LED_RED:   pin = PIN_LED_RED;   break;
        case LED_GREEN: pin = PIN_LED_GREEN; break;
        case LED_BLUE:  pin = PIN_LED_BLUE;  break;
        default: return;
    }
    /* Active-low: on → clear, off → set */
    if (on) {
        nrf_gpio_pin_clear(pin);
    } else {
        nrf_gpio_pin_set(pin);
    }
}

void io_led_all_off(void)
{
    nrf_gpio_pin_set(PIN_LED_RED);
    nrf_gpio_pin_set(PIN_LED_GREEN);
    nrf_gpio_pin_set(PIN_LED_BLUE);
}

/* -------------------------------------------------------------------------
 * Boost converter
 * ---------------------------------------------------------------------- */
void io_boost_enable(bool en)
{
    if (en) {
        nrf_gpio_pin_set(PIN_BOOST_EN);
    } else {
        nrf_gpio_pin_clear(PIN_BOOST_EN);
    }
    m_boost_active = en;
    NRF_LOG_INFO("[IO] BOOST %s", en ? "ON" : "OFF");
}

bool io_boost_is_enabled(void)
{
    return m_boost_active;
}

/* -------------------------------------------------------------------------
 * Sensor state reads
 * ---------------------------------------------------------------------- */
bool io_hall_is_closed(void)
{
    /* Hall sensor is active-low (pullup): pin LOW = magnet present = lid closed */
    return (nrf_gpio_pin_read(PIN_HALL) == 0u);
}

bool io_usb_is_connected(void)
{
    /* USB detect is active-high */
    return (nrf_gpio_pin_read(PIN_USB_DETECT) == 1u);
}

/* -------------------------------------------------------------------------
 * Haptic motor (PWM0)
 * ---------------------------------------------------------------------- */
void io_haptic_start(uint8_t intensity_pct, uint32_t duration_ms)
{
    (void)duration_ms;  /* duration managed by m_haptic_timer in main.c */

    if (intensity_pct == 0u) {
        io_haptic_stop();
        return;
    }
    if (intensity_pct > 100u) {
        intensity_pct = 100u;
    }

    /* nRF PWM active-low default: compare = TOP - duty
     * duty=100 → compare=0   → pin always HIGH → 3.0V
     * duty=50  → compare=50  → pin 50% HIGH    → 1.5V */
    m_pwm_duty = (nrf_pwm_values_common_t)(100u - intensity_pct);
    nrfx_pwm_simple_playback(&m_pwm, &m_pwm_seq, 1, NRFX_PWM_FLAG_LOOP);
    NRF_LOG_INFO("[IO] Haptic START %u%%", intensity_pct);
}

void io_haptic_stop(void)
{
    nrfx_pwm_stop(&m_pwm, false);
    nrf_gpio_pin_clear(PIN_HAPTIC_PWM);  /* force pin LOW after stop */
    NRF_LOG_INFO("[IO] Haptic STOP");
}

void io_haptic_set_intensity(uint8_t intensity_pct)
{
    if (intensity_pct > 100u) { intensity_pct = 100u; }
    m_pwm_duty = (nrf_pwm_values_common_t)(100u - intensity_pct);
}
