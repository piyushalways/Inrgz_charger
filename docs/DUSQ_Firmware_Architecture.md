# DUSQ Smart Charger — Firmware Architecture

**MCU:** nRF52810 (ARM Cortex-M4, no FPU)
**BLE Stack:** SoftDevice S112 v7.x (peripheral only)
**SDK:** nRF5 SDK 17.x
**Source:** `main.c` (single-file firmware, ~2083 lines)

---

## 1. System Block Diagram

```
┌─────────────────────────────────────────────────────────────────────┐
│                        nRF52810 MCU                                 │
│                                                                     │
│  ┌──────────────────────────────────────────────────────────────┐   │
│  │                    APPLICATION LAYER                          │   │
│  │                                                              │   │
│  │  ┌─────────────┐  ┌─────────────┐  ┌──────────────────────┐ │   │
│  │  │ Sensor       │  │ Flash       │  │ Vibrator             │ │   │
│  │  │ Manager      │  │ Storage     │  │ Controller           │ │   │
│  │  │              │  │             │  │                      │ │   │
│  │  │ - Light(I2C) │  │ - Circular  │  │ - PWM drive          │ │   │
│  │  │ - Sound(PDM) │  │   buffer    │  │ - Countdown timer    │ │   │
│  │  │ - Temp(ADC)  │  │ - 2040 rec  │  │ - Repeating mode     │ │   │
│  │  │ - Batt(ADC)  │  │ - Read/Write│  │                      │ │   │
│  │  └──────┬───────┘  └──────┬──────┘  └──────────┬───────────┘ │   │
│  │         │                 │                     │             │   │
│  │  ┌──────┴─────────────────┴─────────────────────┴───────────┐ │   │
│  │  │                    MAIN LOOP                              │ │   │
│  │  │  Flag-driven event processing + idle sleep                │ │   │
│  │  └──────┬────────────────────────────────────────────────────┘ │   │
│  │         │                                                     │   │
│  │  ┌──────┴────────────────────────────────────────────────────┐ │   │
│  │  │                 BLE SERVICES LAYER                         │ │   │
│  │  │                                                            │ │   │
│  │  │  Auth     Sensor    Flash Data    Vibrator     LBS         │ │   │
│  │  │  Service  Service   Service       Service      Service     │ │   │
│  │  │  (0x1523) (0x1525)  (0x1528)      (0x152D)    (SDK)       │ │   │
│  │  └──────┬────────────────────────────────────────────────────┘ │   │
│  └─────────┼────────────────────────────────────────────────────┘   │
│            │                                                         │
│  ┌─────────┴────────────────────────────────────────────────────┐   │
│  │              nRF5 SDK + SoftDevice S112                       │   │
│  │                                                               │   │
│  │  BLE Stack │ app_timer │ nrf_fstorage │ GPIOTE │ SAADC │ PWM │   │
│  │  (RTC1)    │ (RTC1)    │ (flash)      │        │       │     │   │
│  └──────────────────────────────────────────────────────────────┘   │
│                                                                     │
│  ┌──────────────────────────────────────────────────────────────┐   │
│  │                    HARDWARE PERIPHERALS                       │   │
│  │                                                               │   │
│  │  TWI0(I2C) │ PDM │ SAADC │ PWM0 │ GPIOTE │ GPIO │ RTC1      │   │
│  └──────────────────────────────────────────────────────────────┘   │
└─────────────────────────────────────────────────────────────────────┘
         │           │          │         │         │
    ┌────┴───┐  ┌────┴───┐  ┌──┴──┐  ┌───┴──┐  ┌──┴───────┐
    │APDS9306│  │PDM Mic │  │MCP  │  │Motor │  │Hall/USB  │
    │(Light) │  │        │  │9700 │  │(Vib) │  │Sensors   │
    └────────┘  └────────┘  └─────┘  └──────┘  └──────────┘
```

---

## 2. Software Layers

### Layer 1: Hardware Peripherals (nRF52810 on-chip)

| Peripheral | Instance | Usage | Config |
|------------|----------|-------|--------|
| TWI (I2C) | TWI0 | APDS-9306 light sensor | 100 KHz, P0.26/P0.27 |
| PDM | — | Digital microphone | 1.032 MHz clock, mono, P0.07/P0.08 |
| SAADC | Ch0, Ch1 | Temperature (AIN5) + Battery (AIN7) | 10-bit, 3.6V ref |
| PWM | PWM0 | Vibrator motor | 1 MHz base, 0-100% duty, P0.13 |
| GPIOTE | Ch0, Ch1 | Hall sensor (P0.28) + USB detect (P0.30) | Toggle sense |
| GPIO | — | LEDs (P0.22/23/24), VBAT_EN (P0.15), P0.20 | Output |
| RTC1 | — | app_timer (7 virtual timers) | 32.768 kHz |

### Layer 2: nRF5 SDK Modules

| Module | Purpose |
|--------|---------|
| `nrf_sdh` / `nrf_sdh_ble` | SoftDevice host, BLE event dispatching |
| `app_timer` | Virtual timers on RTC1 (7 timers used) |
| `nrf_fstorage` + `nrf_fstorage_sd` | Flash read/write/erase via SoftDevice |
| `ble_conn_params` | Connection parameter negotiation |
| `nrf_ble_gatt` | GATT MTU management |
| `nrf_ble_qwr` | Queued Write module (long writes) |
| `ble_lbs` | LED Button Service (SDK example service) |
| `nrf_pwr_mgmt` | Power management (System ON sleep) |
| `nrf_log` + RTT backend | Debug logging via SEGGER RTT |
| `app_button` | Debounced button input |

### Layer 3: Application Modules

| Module | Lines | Functions | Responsibility |
|--------|-------|-----------|----------------|
| **Light Sensor** | 300–388 | `apds9306_init`, `apds9306_read_als`, `apds9306_get_lux` | I2C driver for APDS-9306, lux conversion |
| **PDM Microphone** | 395–441 | `pdm_init_sensor`, `pdm_event_handler`, `compute_db` | Sound capture, RMS→dB conversion |
| **Vibrator Controller** | 452–535 | `pwm_init`, `vibrator_start`, `vibrator_stop`, `vibrator_start_countdown` | PWM motor control, countdown logic |
| **GPIO Interrupts** | 542–582 | `gpio_int_init`, `gpio_int_handler` | Hall sensor + USB cable detection |
| **ADC Manager** | 589–681 | `adc_init`, `adc_read_channel`, `battery_measure`, `battery_show_led` | Temperature + battery voltage reading, LED display |
| **Flash Storage** | 688–851 | `flash_sensor_init`, `flash_sensor_store`, `flash_sensor_read` | Circular buffer in internal flash |
| **BLE Services** | 1149–1498 | Auth, Sensor, Flash Data, Vibrator service init + handlers | GATT service registration, notifications, write handling |
| **Main Loop** | 1937–2082 | `main()` | Init sequence, event-driven main loop |

### Layer 4: BLE Services

```
┌─────────────────────────────────────────────────────────────────┐
│                     GATT Server                                  │
│                                                                  │
│  ┌──────────────┐  ┌──────────────┐  ┌────────────────────────┐ │
│  │ Auth Service  │  │ Sensor Svc   │  │ Flash Data Service     │ │
│  │ UUID: 0x1523  │  │ UUID: 0x1525 │  │ UUID: 0x1528           │ │
│  │               │  │              │  │                        │ │
│  │ Auth Char     │  │ Lux Char     │  │ Count Char    [R]      │ │
│  │ 0x1524 [W]    │  │ 0x1526 [R/N] │  │ 0x1529                │ │
│  │               │  │              │  │                        │ │
│  │ 6-digit PIN   │  │ dB Char      │  │ Transfer Char [W]      │ │
│  │ → auth gate   │  │ 0x1527 [R/N] │  │ 0x152A                │ │
│  │               │  │              │  │                        │ │
│  └──────────────┘  └──────────────┘  │ Record Char   [R/N]    │ │
│                                       │ 0x152B (20 bytes)      │ │
│  ┌──────────────┐  ┌──────────────┐  │                        │ │
│  │ Vibrator Svc  │  │ LBS (SDK)    │  │ TimeSync Char [W]     │ │
│  │ UUID: 0x152D  │  │              │  │ 0x152C (4 bytes)       │ │
│  │               │  │ LED Char [W] │  └────────────────────────┘ │
│  │ Cmd Char      │  │ Btn Char [N] │                             │
│  │ 0x152E [W]    │  │              │                             │
│  │ (4B seconds)  │  └──────────────┘                             │
│  │               │                                               │
│  │ Status Char   │     [W] = Write  [R] = Read  [N] = Notify    │
│  │ 0x152F [R/N]  │                                               │
│  └──────────────┘                                                │
│                                                                  │
│  All custom services share UUID base:                            │
│  {23D1BCEA-5F78-2315-DEEF-121200000000}                         │
└─────────────────────────────────────────────────────────────────┘
```

---

## 3. Boot Sequence

```
main()
  │
  ├── 1. GPIO Pre-init
  │     ├── P0.20 → OUTPUT LOW
  │     └── VBAT_EN (P0.15) → OUTPUT HIGH (divider off)
  │
  ├── 2. Core Init
  │     ├── log_init()           → RTT logging backend
  │     ├── leds_init()          → BSP LEDs + RGB (P0.22/23/24 HIGH = off)
  │     ├── timers_init()        → RTC1 + 7 app_timers created
  │     ├── buttons_init()       → Dev board button (debounced)
  │     └── power_management_init()
  │
  ├── 3. BLE Init
  │     ├── ble_stack_init()     → Enable SoftDevice, register BLE observer
  │     ├── gap_params_init()    → Device name "DUSQ_CHARGER", conn params
  │     ├── gatt_init()          → GATT module
  │     ├── services_init()      → QWR + LBS + Auth + Sensor + Flash + Vibrator
  │     ├── advertising_init()   → Adv data, scan response, slow interval (2s)
  │     └── conn_params_init()   → Auto conn param negotiation
  │
  ├── 4. Sensor Init
  │     ├── twi_init()           → I2C bus at 100 KHz
  │     ├── apds9306_init()      → Light sensor: reset, config, enable
  │     ├── pdm_init_sensor()    → Microphone config
  │     ├── nrfx_pdm_start()     → Start continuous sampling
  │     ├── gpio_int_init()      → Hall (P0.28) + USB (P0.30) interrupts
  │     ├── adc_init()           → SAADC: Temp(Ch0) + Batt(Ch1)
  │     ├── pwm_init()           → PWM0 for vibrator motor
  │     └── flash_sensor_init()  → Scan 2040 slots, restore write index
  │
  ├── 5. Startup
  │     ├── m_unique_id = 000000 → Set fixed auth PIN
  │     ├── battery_measure()    → First battery reading
  │     ├── advertising_start()  → Begin slow BLE advertising
  │     ├── Start sensor timer   → 60s repeated
  │     └── Start battery timer  → 60s repeated
  │
  └── 6. Enter Main Loop ──────────────────→ (see section 4)
```

---

## 4. Main Loop Architecture

The firmware uses a **flag-driven cooperative scheduler**. ISRs and timer callbacks set `volatile bool` flags. The main loop checks each flag, processes the event, then sleeps until the next interrupt.

```
┌─────────────────────────────────────────────────────────────────┐
│                       MAIN LOOP (for ;;)                        │
│                                                                  │
│  ┌────────────────────────────────────────────────────────────┐  │
│  │ Event Source          │ Flag                │ Handler       │  │
│  ├───────────────────────┼─────────────────────┼───────────────┤  │
│  │ GPIOTE IRQ (P0.28)   │ m_gpio_int_triggered│ battery_show_ │  │
│  │ Hall sensor toggle    │                     │ led() +       │  │
│  │                       │                     │ ble_wake()    │  │
│  ├───────────────────────┼─────────────────────┼───────────────┤  │
│  │ GPIOTE IRQ (P0.30)   │ m_usb_detect_       │ battery_show_ │  │
│  │ USB cable toggle      │ triggered           │ led() +       │  │
│  │                       │                     │ ble_wake()    │  │
│  ├───────────────────────┼─────────────────────┼───────────────┤  │
│  │ app_timer (10s)       │ m_ble_sleep_pending │ Switch to     │  │
│  │ BLE active timeout    │                     │ slow adv (2s) │  │
│  ├───────────────────────┼─────────────────────┼───────────────┤  │
│  │ app_timer (60s)       │ m_batt_read_pending │ battery_      │  │
│  │ Battery timer         │                     │ measure()     │  │
│  ├───────────────────────┼─────────────────────┼───────────────┤  │
│  │ app_timer (60s)       │ m_sensor_read_      │ read_and_     │  │
│  │ Sensor timer          │ pending             │ update_       │  │
│  │                       │                     │ sensors()     │  │
│  ├───────────────────────┼─────────────────────┼───────────────┤  │
│  │ BLE write to          │ m_flash_transfer_   │ flash_transfer│  │
│  │ transfer char         │ active              │ _send_next()  │  │
│  ├───────────────────────┼─────────────────────┼───────────────┤  │
│  │ app_timer (variable)  │ m_vib_timer_expired │ vibrator_     │  │
│  │ Vibrator countdown    │                     │ start(50%)    │  │
│  ├───────────────────────┼─────────────────────┼───────────────┤  │
│  │ app_timer (5s)        │ m_vib_stop_pending  │ PWM stop +    │  │
│  │ Vibration duration    │                     │ restart or    │  │
│  │                       │                     │ full stop     │  │
│  └───────────────────────┴─────────────────────┴───────────────┘  │
│                                                                    │
│  idle_state_handle()  →  NRF_LOG_PROCESS() → nrf_pwr_mgmt_run()  │
│                          (flush RTT logs)     (System ON sleep)    │
└─────────────────────────────────────────────────────────────────┘
```

**Why flags?** Timer callbacks and GPIOTE handlers run in ISR context. I2C, flash, and BLE SoftDevice calls cannot be made from ISRs — they require main thread context. So ISRs only set flags, and the main loop does the actual work.

---

## 5. Timer Architecture

All 7 timers share the single RTC1 peripheral via the `app_timer` module.

```
Hardware: RTC1 (32.768 kHz crystal)
              │
Software: app_timer module
              │
  ┌───────────┴──────────────────────────────────────────────────┐
  │ Timer ID               │ Mode      │ Interval  │ Callback    │
  ├────────────────────────┼───────────┼───────────┼─────────────┤
  │ m_sensor_timer_id      │ REPEATED  │ 60s       │ Sets flag:  │
  │                        │           │           │ m_sensor_   │
  │                        │           │           │ read_pending│
  ├────────────────────────┼───────────┼───────────┼─────────────┤
  │ m_batt_timer_id        │ REPEATED  │ 60s       │ Sets flag:  │
  │                        │           │           │ m_batt_read │
  │                        │           │           │ _pending    │
  ├────────────────────────┼───────────┼───────────┼─────────────┤
  │ m_auth_timer_id        │ ONE-SHOT  │ 30s       │ Disconnect  │
  │                        │           │           │ if not      │
  │                        │           │           │ authenticated│
  ├────────────────────────┼───────────┼───────────┼─────────────┤
  │ m_led_off_timer_id     │ ONE-SHOT  │ 5s        │ Turn off    │
  │                        │           │           │ RGB LEDs    │
  ├────────────────────────┼───────────┼───────────┼─────────────┤
  │ m_ble_active_timer_id  │ ONE-SHOT  │ 10s       │ Sets flag:  │
  │                        │           │           │ m_ble_sleep │
  │                        │           │           │ _pending    │
  ├────────────────────────┼───────────┼───────────┼─────────────┤
  │ m_vib_countdown_timer  │ ONE-SHOT  │ variable  │ Sets flag:  │
  │ _id                    │           │ (60s tick │ m_vib_timer │
  │                        │           │ or final) │ _expired    │
  ├────────────────────────┼───────────┼───────────┼─────────────┤
  │ m_vib_duration_timer   │ ONE-SHOT  │ 5s        │ Sets flag:  │
  │ _id                    │           │           │ m_vib_stop  │
  │                        │           │           │ _pending    │
  └────────────────────────┴───────────┴───────────┴─────────────┘
```

---

## 6. Data Flow

### 6.1 Sensor Data Path (every 60 seconds)

```
Sensors                     Processing               Storage              BLE
────────                    ──────────               ───────              ───

APDS-9306 ──I2C──► raw ALS ──► × 0.153 ──► lux (float) ──┐
                                                           │
PDM Mic ──DMA──► buffer ──► Σ(x²)/N ──► log10 ──► dB ────┤
                                                           ├──► sensor_reading_t
MCP9700 ──ADC──► raw ──► (mV-500)/10 ──► temp (float) ────┤      │
                                                           │      │
boot_seconds + epoch ──────────────────► timestamp ────────┘      │
                                                                   │
                                              ┌────────────────────┤
                                              ▼                    ▼
                                     nrf_fstorage_write()   sensor_update_ble()
                                     (circular buffer)      (GATT value + notify)
                                     slot → page → flash    Lux: uint16, dB: uint8
```

### 6.2 BLE Connection Flow

```
                    IDLE
                      │
            ┌─────────┴─────────┐
            ▼                   ▼
    Slow Advertising      Hall/USB trigger
    (2s interval)               │
            │                   ▼
            │           Fast Advertising
            │           (40ms, 10s timeout)
            │                   │
            └────────┬──────────┘
                     │
              Phone connects
                     │
                     ▼
            ┌─────────────────┐
            │ BLE_GAP_EVT_    │
            │ CONNECTED       │
            │                 │
            │ • Store conn    │
            │   handle        │
            │ • Enable button │
            │ • Update flash  │
            │   count char    │
            │ • Start 30s     │
            │   auth timer    │
            └────────┬────────┘
                     │
                     ▼
            ┌─────────────────┐     Timeout (30s)
            │ WAITING FOR     │────────────────────► Disconnect
            │ AUTHENTICATION  │
            │                 │     Wrong PIN
            │ Write to 0x1524 │────────────────────► Disconnect
            └────────┬────────┘
                     │ Correct PIN "000000"
                     ▼
            ┌─────────────────┐
            │ AUTHENTICATED   │
            │                 │
            │ Full access to: │
            │ • Sensor notify │
            │ • Flash download│
            │ • Vibrator ctrl │
            │ • Time sync     │
            └────────┬────────┘
                     │ Phone disconnects
                     ▼
            ┌─────────────────┐
            │ BLE_GAP_EVT_    │
            │ DISCONNECTED    │
            │                 │
            │ • Reset auth    │
            │ • Stop transfer │
            │ • Stop auth tmr │
            │ • Resume slow   │
            │   advertising   │
            └─────────────────┘
```

### 6.3 Flash Bulk Transfer Flow

```
Phone writes to Transfer Char (0x152A)
        │
        ▼
flash_transfer_start()
  m_flash_transfer_count = total records
  m_flash_transfer_index = 0
  m_flash_transfer_active = true
        │
        ▼
  ┌─────────────────────────────────────────┐
  │ Main loop: flash_transfer_send_next()   │◄──────────────┐
  │                                         │               │
  │ Read record[index] from flash           │               │
  │ Send as BLE notification (20 bytes)     │               │
  │         │                               │               │
  │         ├── Success → index++           │               │
  │         │   └── if index >= count       │               │
  │         │       → transfer complete     │               │
  │         │                               │               │
  │         └── NRF_ERROR_RESOURCES         │               │
  │             (TX buffer full)            │               │
  │             → m_flash_tx_ready = false  │               │
  │                     │                   │               │
  └─────────────────────┼───────────────────┘               │
                        │                                    │
                        ▼                                    │
           BLE_GATTS_EVT_HVN_TX_COMPLETE ───────────────────┘
           (SoftDevice freed a TX buffer)
           m_flash_tx_ready = true
```

### 6.4 Vibrator Timer Flow

```
Phone writes seconds to Cmd Char (0x152E)
        │
        ├── seconds = 0 → vibrator_stop() → DONE
        │
        └── seconds > 0
              │
              ▼
        m_vib_mode = VIB_MODE_TIMER
        m_vib_timer_value = seconds
              │
              ▼
        vibrator_start_countdown(seconds)
              │
              ├── seconds <= 500 → single app_timer shot
              │
              └── seconds > 500  → 60s ticks, decrement
                                    until remaining <= 500
                                    then final precise shot
              │
         Timer expires
              │
              ▼
        m_vib_timer_expired = true  (ISR flag)
              │
              ▼
        Main loop: vibrator_start(50%)   ← 50% PWM duty
                   Start 5s duration timer
              │
         5 seconds
              │
              ▼
        m_vib_stop_pending = true  (ISR flag)
              │
              ▼
        Main loop: PWM stop
              │
              ├── VIB_MODE_TIMER active?
              │     → YES: restart countdown (repeat cycle)
              │     → NO:  vibrator_stop()
              │
              ▼
           (cycle continues until phone sends 0)
```

---

## 7. Interrupt Priority Map

| Priority | Source | Handler | Action |
|----------|--------|---------|--------|
| 0 (highest) | SoftDevice | (internal) | BLE radio, timing critical |
| 2 | SoftDevice | (internal) | BLE stack events |
| 3 | BLE observer | `ble_evt_handler` | Connection, write, disconnect events |
| 6 (APP_IRQ_PRIORITY_HIGH) | TWI0 | (blocking mode) | I2C transactions |
| 7 (APP_IRQ_PRIORITY_LOWEST) | GPIOTE | `gpio_int_handler` | Hall/USB flag set |
| 7 | PDM | `pdm_event_handler` | Sound buffer swap + RMS calc |
| 7 | PWM0 | (none, NULL handler) | Vibrator motor |
| 7 | RTC1 | app_timer | Timer expiry callbacks |
| 7 | SAADC | `saadc_callback` | ADC conversion done |

---

## 8. State Variables

### Global State (main context)

| Variable | Type | Purpose |
|----------|------|---------|
| `m_conn_handle` | `uint16_t` | Active BLE connection (or `INVALID`) |
| `m_authenticated` | `bool` | PIN verified for current connection |
| `m_unique_id` | `uint32_t` | Auth PIN (fixed: 000000) |
| `m_ble_fast_mode` | `bool` | Currently in fast advertising |
| `m_boot_seconds` | `uint32_t` | Elapsed time since boot (+=60 each sensor read) |
| `m_time_sync_epoch` | `uint32_t` | Unix epoch from phone |
| `m_time_synced` | `bool` | Phone has sent time sync |
| `m_batt_mv` | `int32_t` | Last battery reading (mV, after x2) |
| `m_write_index` | `uint32_t` | Next flash write slot (0–2039) |
| `m_next_seq` | `uint32_t` | Next sequence number |
| `m_total_count` | `uint32_t` | Total stored records |
| `m_vib_mode` | `uint8_t` | Vibrator state (STOP / TIMER) |
| `m_vib_timer_value` | `uint32_t` | Countdown seconds (for repeat) |

### ISR Flags (set in interrupt, cleared in main loop)

| Flag | Set By | Cleared In | Triggers |
|------|--------|------------|----------|
| `m_gpio_int_triggered` | GPIOTE IRQ (P0.28) | Main loop | LED + fast BLE |
| `m_usb_detect_triggered` | GPIOTE IRQ (P0.30) | Main loop | LED + fast BLE |
| `m_sensor_read_pending` | Sensor timer (60s) | Main loop | Full sensor read cycle |
| `m_batt_read_pending` | Battery timer (60s) | Main loop | ADC battery measure |
| `m_ble_sleep_pending` | BLE active timer (10s) | Main loop | Switch to slow adv |
| `m_vib_timer_expired` | Countdown timer | Main loop | Start 5s vibration |
| `m_vib_stop_pending` | Duration timer (5s) | Main loop | Stop PWM, maybe restart |
| `m_flash_busy` | fstorage write/erase | fstorage callback | Blocking wait |
| `m_flash_tx_ready` | BLE TX complete event | flash_transfer | Flow control |

---

## 9. Error Handling Strategy

| Scenario | Handling | Impact |
|----------|----------|--------|
| Peripheral init failure | `APP_ERROR_CHECK` → system reset | Device reboots |
| Flash write/erase failure | `APP_ERROR_CHECK` → system reset | Device reboots, data preserved |
| BLE notification failure | Error code ignored (not subscribed) | Silent, no impact |
| BLE TX buffer full | `m_flash_tx_ready = false`, retry on TX_COMPLETE | Transfer pauses, resumes |
| I2C read failure | Returns 0 / false, logged | Sensor reads zero |
| Conn param negotiation fail | Disconnect | Phone must reconnect |
| Auth timeout (30s) | Disconnect | Phone must reconnect |

---

## 10. Function Call Map

```
main()
  ├── log_init() → NRF_LOG_INIT, NRF_LOG_DEFAULT_BACKENDS_INIT
  ├── leds_init() → bsp_board_init, nrf_gpio_cfg_output × 3
  ├── timers_init() → app_timer_init, app_timer_create × 7
  ├── buttons_init() → app_button_init
  ├── power_management_init() → nrf_pwr_mgmt_init
  ├── ble_stack_init() → nrf_sdh_enable_request, nrf_sdh_ble_enable
  ├── gap_params_init() → sd_ble_gap_device_name_set, sd_ble_gap_ppcp_set
  ├── gatt_init() → nrf_ble_gatt_init
  ├── services_init()
  │     ├── nrf_ble_qwr_init()
  │     ├── ble_lbs_init()
  │     ├── auth_service_init() → sd_ble_uuid_vs_add, sd_ble_gatts_service_add, characteristic_add
  │     ├── sensor_service_init() → sd_ble_gatts_service_add, characteristic_add × 2
  │     ├── flash_data_service_init() → sd_ble_gatts_service_add, characteristic_add × 4
  │     └── vibrator_service_init() → sd_ble_gatts_service_add, characteristic_add × 2
  ├── advertising_init() → ble_advdata_encode × 2, sd_ble_gap_adv_set_configure
  ├── conn_params_init() → ble_conn_params_init
  ├── twi_init() → nrfx_twi_init, nrfx_twi_enable
  ├── apds9306_init() → I2C reset + config sequence
  ├── pdm_init_sensor() → nrfx_pdm_init
  ├── nrfx_pdm_start()
  ├── gpio_int_init() → nrf_drv_gpiote_init, nrf_drv_gpiote_in_init × 2
  ├── adc_init() → nrf_drv_saadc_init, nrf_drv_saadc_channel_init × 2
  ├── pwm_init() → nrfx_pwm_init
  ├── flash_sensor_init() → nrf_fstorage_init, scan/erase loop
  ├── battery_measure() → GPIO toggle + ADC read
  ├── advertising_start() → sd_ble_gap_adv_start
  └── Main Loop
        ├── [flag] → battery_show_led() + ble_wake()
        ├── [flag] → battery_measure()
        ├── [flag] → read_and_update_sensors()
        │              ├── apds9306_read_als() → apds9306_get_lux()
        │              ├── compute_db()
        │              ├── adc_read_channel() → temp conversion
        │              ├── flash_sensor_store() → nrf_fstorage_write
        │              └── sensor_update_ble() → sd_ble_gatts_hvx × 2
        ├── [flag] → flash_transfer_send_next()
        ├── [flag] → vibrator_start(50) + duration timer
        ├── [flag] → nrfx_pwm_stop + maybe restart countdown
        └── idle_state_handle() → nrf_pwr_mgmt_run (sleep)
```

---

*Document generated from firmware source analysis (main.c, ~2083 lines)*
