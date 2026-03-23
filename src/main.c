/**
 * DUSQ Smart Charger — Firmware
 *
 * nRF52810 · S112 SoftDevice · nRF5 SDK 17.x · Bare-metal (no RTOS)
 *
 * Architecture: hybrid state machine — 7 system states, event-flag driven main loop.
 * Peripherals:  SAADC (temp + batt), TWI (APDS-9306 light), PDM (mic), GPIOTE (hall + USB),
 *               PWM0 (haptic), nrf_fstorage_sd (flash circular buffer), WDT (5 s).
 */

#include <stdint.h>
#include <string.h>
#include <stdbool.h>

/* nRF5 SDK */
#include "nordic_common.h"
#include "nrf.h"
#include "nrf_atomic.h"
#include "app_error.h"
#include "app_scheduler.h"
#include "app_timer.h"
#include "ble.h"
#include "nrf_sdh.h"
#include "nrf_sdh_ble.h"
#include "nrf_sdh_soc.h"
#include "nrf_pwr_mgmt.h"
#include "nrf_drv_wdt.h"
#include "nrf_log.h"
#include "nrf_log_ctrl.h"
#include "nrf_log_default_backends.h"

/* Application modules */
#include "app_config.h"
#include "pin_config.h"
#include "ble_config.h"
#include "io.h"
#include "sensors.h"
#include "flash.h"
#include "ble_svc.h"

static sys_state_t g_sys_state = SYS_INIT;

static nrf_atomic_u32_t g_events;

void app_evt_set(uint32_t evt_mask)
{
    nrf_atomic_u32_or(&g_events, evt_mask);
}

/* -------------------------------------------------------------------------
 * Timers
 * ---------------------------------------------------------------------- */
APP_TIMER_DEF(m_sensor_timer);
APP_TIMER_DEF(m_mic_start_timer);
APP_TIMER_DEF(m_haptic_timer);
APP_TIMER_DEF(m_auth_timer);
APP_TIMER_DEF(m_led_off_timer);
APP_TIMER_DEF(m_ble_adv_timer);
APP_TIMER_DEF(m_boost_off_timer);

/* Haptic buzz pattern state */
static uint8_t  m_buzz_remaining = 0u;   /* buzzes left in current pattern */
static bool     m_buzz_motor_on  = false; /* is motor currently on during pattern */

static void sensor_timer_handler(void * ctx)     { (void)ctx; app_evt_set(EVT_SENSOR_TICK);     NRF_LOG_DEBUG("[TMR] sensor     TRIGGERED (60s)"); }
static void mic_start_timer_handler(void * ctx)  { (void)ctx; app_evt_set(EVT_MIC_START);       NRF_LOG_DEBUG("[TMR] mic-pre    TRIGGERED (55s)"); }
static void haptic_timer_handler(void * ctx)     { (void)ctx; app_evt_set(EVT_HAPTIC_TICK);     NRF_LOG_DEBUG("[TMR] haptic     TRIGGERED"); }
static void auth_timer_handler(void * ctx)       { (void)ctx; app_evt_set(EVT_AUTH_TIMEOUT);    NRF_LOG_INFO ("[TMR] auth       TRIGGERED (30s) -> disconnect"); }
static void led_off_timer_handler(void * ctx)    { (void)ctx; app_evt_set(EVT_LED_OFF);         NRF_LOG_DEBUG("[TMR] led-off    TRIGGERED (5s)"); }
static void ble_adv_timer_handler(void * ctx)    { (void)ctx; app_evt_set(EVT_BLE_ADV_TIMEOUT); NRF_LOG_INFO ("[TMR] adv-fast   TRIGGERED (10s) -> slow adv"); }
static void boost_off_timer_handler(void * ctx)  { (void)ctx; app_evt_set(EVT_BOOST_OFF);       NRF_LOG_INFO ("[TMR] boost-off  TRIGGERED (7200s) -> BOOST OFF"); }

static void timers_init(void)
{
    APP_ERROR_CHECK(app_timer_init());
    APP_ERROR_CHECK(app_timer_create(&m_sensor_timer,    APP_TIMER_MODE_REPEATED,    sensor_timer_handler));
    APP_ERROR_CHECK(app_timer_create(&m_mic_start_timer, APP_TIMER_MODE_SINGLE_SHOT, mic_start_timer_handler));
    APP_ERROR_CHECK(app_timer_create(&m_haptic_timer,    APP_TIMER_MODE_SINGLE_SHOT, haptic_timer_handler));
    APP_ERROR_CHECK(app_timer_create(&m_auth_timer,      APP_TIMER_MODE_SINGLE_SHOT, auth_timer_handler));
    APP_ERROR_CHECK(app_timer_create(&m_led_off_timer,   APP_TIMER_MODE_SINGLE_SHOT, led_off_timer_handler));
    APP_ERROR_CHECK(app_timer_create(&m_ble_adv_timer,   APP_TIMER_MODE_SINGLE_SHOT, ble_adv_timer_handler));
    APP_ERROR_CHECK(app_timer_create(&m_boost_off_timer, APP_TIMER_MODE_SINGLE_SHOT, boost_off_timer_handler));
}

/* (Re)start boost-off timer — cancel if running, then start fresh */
static void boost_timer_reset(void)
{
    app_timer_stop(m_boost_off_timer);
    APP_ERROR_CHECK(app_timer_start(m_boost_off_timer, APP_TIMER_TICKS(BOOST_OFF_MS), NULL));
    NRF_LOG_INFO("[TMR] boost-off RESET  7200s (2hr)");
}

static void event_led_flash_start(void)
{
    app_timer_stop(m_led_off_timer);
    APP_ERROR_CHECK(app_timer_start(m_led_off_timer, APP_TIMER_TICKS(LED_OFF_MS), NULL));
    NRF_LOG_DEBUG("[TMR] led-off   START  5s");
}

/* -------------------------------------------------------------------------
 * WDT
 * ---------------------------------------------------------------------- */
static nrf_drv_wdt_channel_id m_wdt_channel;

static void wdt_event_handler(void)
{
    NRF_LOG_ERROR("[WDT] Timeout! state=%d", (int)g_sys_state);
    NRF_LOG_FLUSH();
}

static void wdt_init(void)
{
    nrf_drv_wdt_config_t cfg = NRF_DRV_WDT_DEAFULT_CONFIG;
    cfg.reload_value = WDT_TIMEOUT_MS;
    cfg.behaviour    = NRF_WDT_BEHAVIOUR_PAUSE_SLEEP_HALT; /* don't tick during sd_app_evt_wait() */
    APP_ERROR_CHECK(nrf_drv_wdt_init(&cfg, wdt_event_handler));
    APP_ERROR_CHECK(nrf_drv_wdt_channel_alloc(&m_wdt_channel));
    nrf_drv_wdt_enable();
}

/* -------------------------------------------------------------------------
 * Timestamp
 * ---------------------------------------------------------------------- */
static uint32_t g_boot_seconds  = 0;
static uint32_t g_sync_epoch    = 0;
static uint32_t g_sync_boot_sec = 0;
static bool     g_time_synced   = false;

uint32_t app_timestamp_now(void)
{
    if (g_time_synced) {
        return g_sync_epoch + (g_boot_seconds - g_sync_boot_sec);
    }
    return g_boot_seconds;
}

void app_time_sync(uint32_t epoch)
{
    g_sync_epoch    = epoch;
    g_sync_boot_sec = g_boot_seconds;
    g_time_synced   = true;
}

/* -------------------------------------------------------------------------
 * State machine helpers
 * ---------------------------------------------------------------------- */
static void led_show_battery_level(void)
{
    uint8_t pct = sensors_batt_percent();
    io_led_all_off();
    if (pct < 20u) {
        io_led_set(LED_RED, true);
    } else if (pct < 80u) {
        io_led_set(LED_BLUE, true);
    } else {
        io_led_set(LED_GREEN, true);
    }
    event_led_flash_start();
}

static void enter_slow_adv(void)
{
    g_sys_state = SYS_SLOW_ADV;
    ble_svc_advertising_start_slow();
    NRF_LOG_INFO("[SM] -> SYS_SLOW_ADV");
}

static void enter_fast_adv(void)
{
    g_sys_state = SYS_FAST_ADV;
    ble_svc_advertising_start_fast();
    app_timer_stop(m_ble_adv_timer);
    APP_ERROR_CHECK(app_timer_start(m_ble_adv_timer, APP_TIMER_TICKS(ADV_FAST_MS), NULL));
    NRF_LOG_INFO("[TMR] adv-fast  START  10s");
    NRF_LOG_INFO("[SM] -> SYS_FAST_ADV");
}

/* -------------------------------------------------------------------------
 * State machine
 * ---------------------------------------------------------------------- */
static void state_machine_process(uint32_t evts)
{
    /* Physical events */
    if (evts & EVT_HALL_CHANGE)
    {
        bool closed = io_hall_is_closed();
        NRF_LOG_INFO("[SM] Hall: %s", closed ? "CLOSED" : "OPEN");
        if (closed) {
            io_boost_enable(true);
            boost_timer_reset();
        } else {
            app_timer_stop(m_boost_off_timer);
            io_boost_enable(false);
        }
        led_show_battery_level();
        if (g_sys_state == SYS_SLOW_ADV || g_sys_state == SYS_FAST_ADV) {
            enter_fast_adv();
        }
    }

    if (evts & EVT_USB_CHANGE)
    {
        NRF_LOG_INFO("[SM] USB: %s", io_usb_is_connected() ? "IN" : "OUT");
        led_show_battery_level();
        if (g_sys_state == SYS_SLOW_ADV || g_sys_state == SYS_FAST_ADV) {
            enter_fast_adv();
        }
    }

    /* Sensor cycle */
    if (evts & EVT_MIC_START)
    {
        sensors_start_mic();
    }

    if (evts & EVT_SENSOR_TICK)
    {
        g_boot_seconds += (SENSOR_PERIOD_MS / 1000u);
        NRF_LOG_INFO("[SENS]  ---- t=%u s ----", g_boot_seconds);

        /* Restart mic pre-start for next cycle */
        app_timer_stop(m_mic_start_timer);
        APP_ERROR_CHECK(app_timer_start(m_mic_start_timer, APP_TIMER_TICKS(MIC_PRESTART_MS), NULL));
        NRF_LOG_DEBUG("[TMR] mic-pre   RESTART 55s");

        sensor_record_t rec;
        sensors_read_all(&rec, app_timestamp_now());
        flash_write_record(&rec);
        ble_svc_update_flash_count();

        if (g_sys_state == SYS_AUTHENTICATED || g_sys_state == SYS_FLASH_TRANSFER) {
            ble_svc_notify_sensor(&rec, sensors_batt_percent());
        }

        NRF_LOG_INFO("[SM] Sensor: ts=%u temp=%d db=%u lux=%u batt=%u%%",
                     rec.timestamp, (int)rec.temp, rec.db, rec.lux,
                     sensors_batt_percent());
    }

    if (evts & EVT_MIC_DONE)
    {
        /* dB value is ready in the PDM buffer — used by next sensors_read_all() */
    }

    /* BLE / auth */
    if (evts & EVT_AUTH_TIMEOUT)
    {
        NRF_LOG_INFO("[SM] Auth timeout — disconnecting");
        ble_svc_disconnect();
    }

    if (evts & EVT_BLE_ADV_TIMEOUT)
    {
        if (g_sys_state == SYS_FAST_ADV) {
            enter_slow_adv();
        }
    }

    if (evts & EVT_BLE_WRITE)
    {
        ble_svc_notify_status();
    }

    if (evts & EVT_FLASH_TX)
    {
        if (g_sys_state == SYS_FLASH_TRANSFER) {
            flash_send_next();
        }
    }

    /* Timers */
    if (evts & EVT_BOOST_OFF)
    {
        io_boost_enable(false);
        NRF_LOG_INFO("[SM] BOOST OFF (2 hr timer)");
    }

    if (evts & EVT_LED_OFF)
    {
        io_led_all_off();
    }

    if (evts & EVT_HAPTIC_TICK)
    {
        if (m_buzz_remaining == 0u) {
            /* Countdown just expired — begin buzz pattern */
            m_buzz_remaining = HAPTIC_BUZZ_COUNT;
            io_haptic_start(ble_svc_haptic_intensity(), 0u);
            m_buzz_motor_on = true;
            ble_svc_haptic_notify_status(1u);
            APP_ERROR_CHECK(app_timer_start(m_haptic_timer,
                            APP_TIMER_TICKS(HAPTIC_BUZZ_DURATION_MS), NULL));
            NRF_LOG_INFO("[HAPTIC] buzz %u/%u ON", HAPTIC_BUZZ_COUNT - m_buzz_remaining + 1u, HAPTIC_BUZZ_COUNT);
        } else if (m_buzz_motor_on) {
            /* Buzz duration over — stop motor */
            io_haptic_stop();
            m_buzz_motor_on = false;
            m_buzz_remaining--;
            if (m_buzz_remaining > 0u) {
                /* Start pause before next buzz */
                APP_ERROR_CHECK(app_timer_start(m_haptic_timer,
                                APP_TIMER_TICKS(HAPTIC_BUZZ_PAUSE_MS), NULL));
                NRF_LOG_DEBUG("[HAPTIC] pause 2s");
            } else {
                /* All buzzes done */
                ble_svc_haptic_notify_status(0u);
                NRF_LOG_INFO("[HAPTIC] pattern done");
            }
        } else {
            /* Pause over — start next buzz */
            io_haptic_start(ble_svc_haptic_intensity(), 0u);
            m_buzz_motor_on = true;
            ble_svc_haptic_notify_status(1u);
            APP_ERROR_CHECK(app_timer_start(m_haptic_timer,
                            APP_TIMER_TICKS(HAPTIC_BUZZ_DURATION_MS), NULL));
            NRF_LOG_INFO("[HAPTIC] buzz %u/%u ON", HAPTIC_BUZZ_COUNT - m_buzz_remaining + 1u, HAPTIC_BUZZ_COUNT);
        }
    }
}

/* -------------------------------------------------------------------------
 * Callbacks from ble.c
 * ---------------------------------------------------------------------- */
void app_on_ble_connected(uint16_t conn_handle)
{
    (void)conn_handle;
    g_sys_state = SYS_CONNECTED;
    app_timer_stop(m_ble_adv_timer);
    APP_ERROR_CHECK(app_timer_start(m_auth_timer, APP_TIMER_TICKS(AUTH_TIMEOUT_MS), NULL));
    NRF_LOG_INFO("[TMR] auth      START  30s");
    NRF_LOG_INFO("[SM] BLE connected -> SYS_CONNECTED");
}

void app_on_ble_authenticated(void)
{
    g_sys_state = SYS_AUTHENTICATED;
    app_timer_stop(m_auth_timer);
    ble_svc_notify_status();
    ble_svc_update_flash_count();
    NRF_LOG_INFO("[SM] Auth OK -> SYS_AUTHENTICATED");
    app_evt_set(EVT_BLE_WRITE);
}

void app_on_flash_transfer_start(void)
{
    g_sys_state = SYS_FLASH_TRANSFER;
    flash_start_transfer(ble_svc_conn_handle());
    flash_send_next();  /* kick first batch — HVN_TX_COMPLETE drives the rest */
    NRF_LOG_INFO("[SM] Flash transfer start");
}

void app_on_flash_transfer_done(void)
{
    if (g_sys_state == SYS_FLASH_TRANSFER) {
        g_sys_state = SYS_AUTHENTICATED;
        NRF_LOG_INFO("[SM] Flash transfer done");
    }
}

void app_on_ble_disconnected(void)
{
    app_timer_stop(m_auth_timer);
    enter_slow_adv();
    NRF_LOG_INFO("[SM] BLE disconnected");
}

void app_on_time_sync(uint32_t epoch)
{
    app_time_sync(epoch);
    NRF_LOG_INFO("[SM] Time synced: epoch=%u", epoch);
}

/* Forward declaration — used by app_on_haptic_manual */
void app_on_haptic_cancel(void);

void app_on_haptic_manual(bool on)
{
    app_on_haptic_cancel();
    if (on) {
        io_haptic_start(ble_svc_haptic_intensity(), 0u);
        ble_svc_haptic_notify_status(1u);
    } else {
        io_haptic_stop();
        ble_svc_haptic_notify_status(0u);
    }
}

void app_on_haptic_countdown(uint32_t duration_s)
{
    app_on_haptic_cancel();
    APP_ERROR_CHECK(app_timer_start(m_haptic_timer,
                    APP_TIMER_TICKS(duration_s * 1000u), NULL));
    NRF_LOG_INFO("[TMR] haptic countdown START %u s", duration_s);
}

void app_on_haptic_cancel(void)
{
    app_timer_stop(m_haptic_timer);
    io_haptic_stop();
    m_buzz_remaining = 0u;
    m_buzz_motor_on  = false;
    ble_svc_haptic_notify_status(0u);
}

sys_state_t app_sys_state(void)
{
    return g_sys_state;
}

/* -------------------------------------------------------------------------
 * Error handler
 * ---------------------------------------------------------------------- */
void app_error_fault_handler(uint32_t id, uint32_t pc, uint32_t info)
{
    io_boost_enable(false);
    io_led_all_off();
    io_led_set(LED_RED, true);
    g_sys_state = SYS_ERROR;
    NRF_LOG_ERROR("[ERR] Fault id=0x%08x pc=0x%08x info=0x%08x", id, pc, info);
    NRF_LOG_FLUSH();
    for (;;) { __WFI(); }  /* WDT resets in <=5 s */
}

/* -------------------------------------------------------------------------
 * main()
 * ---------------------------------------------------------------------- */
static uint32_t log_timestamp(void)
{
    return NRF_RTC1->COUNTER;   /* 32.768 kHz ticks — logger formats as seconds */
}

int main(void)
{
    APP_ERROR_CHECK(NRF_LOG_INIT(log_timestamp));
    NRF_LOG_DEFAULT_BACKENDS_INIT();
    NRF_LOG_INFO("========================================");
    NRF_LOG_INFO("  DUSQ Charger starting");
    NRF_LOG_INFO("========================================");

    APP_SCHED_INIT(SCHED_MAX_EVENT_DATA_SIZE, SCHED_QUEUE_SIZE);

    timers_init();
    io_init();
    flash_init();
    sensors_init();

    /* BLE stack — must precede WDT so SoftDevice RAM is locked in first */
    ble_svc_init();

    /* WDT started after SoftDevice enable */
    wdt_init();

    /* Launch 60 s sensor cycle */
    APP_ERROR_CHECK(app_timer_start(m_sensor_timer,
                                    APP_TIMER_TICKS(SENSOR_PERIOD_MS), NULL));
    APP_ERROR_CHECK(app_timer_start(m_mic_start_timer,
                                    APP_TIMER_TICKS(MIC_PRESTART_MS), NULL));

    /* Boot-time lid detection */
    if (io_hall_is_closed()) {
        io_boost_enable(true);
        boost_timer_reset();
        NRF_LOG_INFO("[BOOT] Lid closed — BOOST ON, 2hr timer started");
    } else {
        io_boost_enable(false);
        NRF_LOG_INFO("[BOOT] Lid open — BOOST OFF");
    }

    enter_slow_adv();

    NRF_LOG_INFO("[BOOT] Init complete");
    NRF_LOG_FLUSH();

    /* Main event loop */
    for (;;)
    {
        nrf_drv_wdt_channel_feed(m_wdt_channel);
        app_sched_execute();

        uint32_t evts = nrf_atomic_u32_fetch_store(&g_events, 0u);
        if (evts != 0u) {
            state_machine_process(evts);
        }

        NRF_LOG_FLUSH();
        nrf_pwr_mgmt_run();
    }
}
