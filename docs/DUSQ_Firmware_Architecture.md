# DUSQ Smart Charger — Firmware Architecture

**MCU:** nRF52810 (ARM Cortex-M4, no FPU)
**BLE Stack:** SoftDevice S112 v7.x (peripheral only)
**SDK:** nRF5 SDK 17.x
**Source:** `main.c` (single-file firmware)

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
│  │  │ - Sound(PDM) │  │   buffer    │  │ - Variable intensity │ │   │
│  │  │ - Temp(ADC)  │  │ - 2040 rec  │  │ - Countdown timer    │ │   │
│  │  │ - Batt(ADC)  │  │ - Non-block │  │ - Repeating mode     │ │   │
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
│  │  │  Auth     Sensor    Battery   Flash Data    Vibrator       │ │   │
│  │  │  Service  Service   Service   Service       Service        │ │   │
│  │  │  (0x1523) (0x1525)  (0x180F)  (0x1528)      (0x152D)      │ │   │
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
| PDM | — | Digital microphone (on-demand) | 1.032 MHz clock, mono, P0.07/P0.08 |
| SAADC | Ch0, Ch1 | Temperature (AIN5) + Battery (AIN7) | 10-bit, 3.6V ref |
| PWM | PWM0 | Vibrator motor | 1 MHz base, 0-100% duty, P0.13 |
| GPIOTE | Ch0, Ch1 | Hall sensor (P0.28) + USB detect (P0.30) | Toggle sense |
| GPIO | — | LEDs (P0.22/23/24), VBAT_EN (P0.15), VBUSPROBE_EN (P0.20) | Output |
| RTC1 | — | app_timer (8 virtual timers) | 32.768 kHz |

### Layer 2: nRF5 SDK Modules

| Module | Purpose |
|--------|---------|
| `nrf_sdh` / `nrf_sdh_ble` | SoftDevice host, BLE event dispatching |
| `app_timer` | Virtual timers on RTC1 (8 timers used) |
| `nrf_fstorage` + `nrf_fstorage_sd` | Non-blocking flash read/write/erase via SoftDevice |
| `ble_conn_params` | Connection parameter negotiation |
| `nrf_ble_gatt` | GATT MTU management |
| `nrf_ble_qwr` | Queued Write module (long writes) |
| `nrf_pwr_mgmt` | Power management (System ON sleep) |
| `nrf_log` + RTT backend | Debug logging via SEGGER RTT |

### Layer 3: Application Modules

| Module | Responsibility |
|--------|----------------|
| **Light Sensor** | I2C driver for APDS-9306. Integer lux conversion: `lux_x100 = raw * 153 / 1000` |
| **PDM Microphone** | On-demand sound capture. Starts 300ms before each 60s read, stops after. Integer dB via `ilog2` approximation (no libm) |
| **Vibrator Controller** | PWM motor with variable intensity (0–100%), countdown timer, repeating mode |
| **GPIO Interrupts** | Hall sensor (P0.28) + USB cable (P0.30) detection via GPIOTE |
| **ADC Manager** | Temperature (MCP9700) + battery voltage reading. Battery-to-percent mapping for BAS |
| **Flash Storage** | Circular buffer in internal flash. Non-blocking erase→write state machine. Fast boot via page-header scan |
| **BLE Services** | Auth, Sensor, Battery (BAS), Flash Data, Vibrator — GATT registration, notifications, write handling |
| **Main Loop** | Init sequence, flag-driven event loop, idle sleep |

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
│  └──────────────┘  │ Temp Char    │  │ Record Char   [R/N]    │ │
│                     │ 0x1530 [R/N] │  │ 0x152B (batched,       │ │
│  ┌──────────────┐  │ (int16, 0.1C)│  │  up to 240 bytes)      │ │
│  │ Battery Svc   │  └──────────────┘  │                        │ │
│  │ UUID: 0x180F  │                     │ TimeSync Char [W]     │ │
│  │ (Standard BAS)│  ┌──────────────┐  │ 0x152C (4 bytes)       │ │
│  │               │  │ Vibrator Svc  │  └────────────────────────┘ │
│  │ Battery Level │  │ UUID: 0x152D  │                             │
│  │ 0x2A19 [R/N]  │  │               │                             │
│  │ (0-100%)      │  │ Control Char  │                             │
│  │               │  │ 0x152E [W]    │   [W] = Write              │
│  └──────────────┘  │ (1B: 0=stop,  │   [R] = Read               │
│                     │  1=start)     │   [N] = Notify             │
│                     │               │                             │
│                     │ Intensity Chr │                             │
│                     │ 0x1531 [R/W]  │                             │
│                     │ (1B: 0-100%)  │                             │
│                     │               │                             │
│                     │ Timer Char    │                             │
│                     │ 0x1532 [W]    │                             │
│                     │ (4B: seconds) │                             │
│                     │               │                             │
│                     │ Status Char   │                             │
│                     │ 0x152F [R/N]  │                             │
│                     │ (1B: mode)    │                             │
│                     └──────────────┘                              │
│                                                                  │
│  Custom services share UUID base:                                │
│  {23D1BCEA-5F78-2315-DEEF-121200000000}                         │
│  Battery Service uses standard BLE UUID (0x180F / 0x2A19)        │
└─────────────────────────────────────────────────────────────────┘
```

---

## 3. Boot Sequence

```
main()
  │
  ├── 1. GPIO Pre-init
  │     ├── P0.20 (VBUSPROBE_EN) → OUTPUT LOW (enable USB voltage divider)
  │     └── VBAT_EN (P0.15) → OUTPUT HIGH (battery divider off)
  │
  ├── 2. Core Init
  │     ├── log_init()           → RTT logging backend
  │     ├── leds_init()          → BSP LEDs + RGB (P0.22/23/24 HIGH = off)
  │     ├── timers_init()        → RTC1 + 8 app_timers created
  │     └── power_management_init()
  │
  ├── 3. BLE Init
  │     ├── ble_stack_init()     → Enable SoftDevice, register BLE observer
  │     ├── gap_params_init()    → Device name "DUSQ_CHARGER", conn params
  │     ├── gatt_init()          → GATT module
  │     ├── services_init()      → QWR + Auth + Sensor + BAS + Flash + Vibrator
  │     ├── advertising_init()   → Adv data with Auth Service UUID, slow (2s)
  │     └── conn_params_init()   → Auto conn param negotiation
  │
  ├── 4. Sensor Init
  │     ├── twi_init()           → I2C bus at 100 KHz
  │     ├── apds9306_init()      → Light sensor: reset, config, enable
  │     ├── pdm_init_sensor()    → Microphone config (not started yet)
  │     ├── gpio_int_init()      → Hall (P0.28) + USB (P0.30) interrupts
  │     ├── adc_init()           → SAADC: Temp(Ch0) + Batt(Ch1)
  │     ├── pwm_init()           → PWM0 for vibrator motor
  │     └── flash_sensor_init()  → Fast page-header scan → restore write index
  │
  ├── 5. Startup
  │     ├── m_unique_id = 000000 → Set fixed auth PIN
  │     ├── battery_measure()    → First battery reading
  │     ├── advertising_start()  → Begin slow BLE advertising
  │     ├── Start PDM pre-wake timer  → 59.7s repeated
  │     ├── Start sensor timer        → 60s repeated
  │     ├── Start battery timer       → 60s repeated
  │     └── nrfx_pdm_start()    → Initial PDM start for first read
  │
  └── 6. Enter Main Loop
```

---

## 4. Main Loop Architecture

The firmware uses a **flag-driven cooperative scheduler**. ISRs and timer callbacks set `volatile bool` flags. The main loop checks each flag, processes the event, then enters System ON sleep until the next interrupt.

```
┌─────────────────────────────────────────────────────────────────┐
│                       MAIN LOOP (for ;;)                        │
│                                                                  │
│  Event Source          │ Flag                │ Handler            │
│  ──────────────────────┼─────────────────────┼────────────────── │
│  GPIOTE IRQ (P0.28)   │ m_gpio_int_         │ battery_show_led() │
│  Hall sensor toggle    │ triggered           │ + ble_wake()       │
│  ──────────────────────┼─────────────────────┼────────────────── │
│  GPIOTE IRQ (P0.30)   │ m_usb_detect_       │ battery_show_led() │
│  USB cable toggle      │ triggered           │ + ble_wake()       │
│  ──────────────────────┼─────────────────────┼────────────────── │
│  app_timer (10s)       │ m_ble_sleep_pending │ Switch to slow     │
│  BLE active timeout    │                     │ advertising (2s)   │
│  ──────────────────────┼─────────────────────┼────────────────── │
│  app_timer (60s)       │ m_batt_read_pending │ battery_measure()  │
│  Battery timer         │                     │ + battery_update_  │
│                        │                     │   ble() (BAS)      │
│  ──────────────────────┼─────────────────────┼────────────────── │
│  app_timer (59.7s)     │ m_pdm_wake_pending  │ nrfx_pdm_start()  │
│  PDM pre-wake          │                     │ (300ms before read)│
│  ──────────────────────┼─────────────────────┼────────────────── │
│  app_timer (60s)       │ m_sensor_read_      │ read_and_update_   │
│  Sensor timer          │ pending             │ sensors() then     │
│                        │                     │ nrfx_pdm_stop()    │
│  ──────────────────────┼─────────────────────┼────────────────── │
│  BLE write to          │ m_flash_transfer_   │ flash_transfer_    │
│  transfer char         │ active              │ send_next() batched│
│  ──────────────────────┼─────────────────────┼────────────────── │
│  app_timer (variable)  │ m_vib_timer_expired │ vibrator_start()   │
│  Vibrator countdown    │                     │ at m_vib_intensity │
│  ──────────────────────┼─────────────────────┼────────────────── │
│  app_timer (5s)        │ m_vib_stop_pending  │ PWM stop + restart │
│  Vibration duration    │                     │ countdown or stop  │
│  ──────────────────────┴─────────────────────┴────────────────── │
│                                                                    │
│  idle_state_handle()  →  NRF_LOG_PROCESS() → nrf_pwr_mgmt_run()  │
│                          (flush RTT logs)     (System ON sleep)    │
└─────────────────────────────────────────────────────────────────┘
```

**Why flags?** Timer callbacks and GPIOTE handlers run in ISR context. I2C, flash, and BLE SoftDevice calls cannot run from ISRs — they require main thread context. ISRs only set flags; the main loop does the actual work.

---

## 5. Timer Architecture

All 8 timers share the single RTC1 peripheral via `app_timer`.

```
Hardware: RTC1 (32.768 kHz crystal)
              │
Software: app_timer module
              │
  Timer ID               │ Mode      │ Interval     │ Action
  ───────────────────────┼───────────┼──────────────┼──────────────────
  m_pdm_prewake_timer_id │ REPEATED  │ 59.7s        │ Flag: m_pdm_wake_pending
  m_sensor_timer_id      │ REPEATED  │ 60s          │ Flag: m_sensor_read_pending
  m_batt_timer_id        │ REPEATED  │ 60s          │ Flag: m_batt_read_pending
  m_auth_timer_id        │ ONE-SHOT  │ 30s          │ Disconnect if unauthenticated
  m_led_off_timer_id     │ ONE-SHOT  │ 5s           │ Turn off RGB LEDs
  m_ble_active_timer_id  │ ONE-SHOT  │ 10s          │ Flag: m_ble_sleep_pending
  m_vib_countdown_timer  │ ONE-SHOT  │ variable     │ Flag: m_vib_timer_expired
  m_vib_duration_timer   │ ONE-SHOT  │ 5s           │ Flag: m_vib_stop_pending
```

The PDM pre-wake timer fires 300ms before the sensor timer. This gives the microphone enough time to fill its DMA buffer with valid samples, while keeping PDM powered off for the remaining 59.7 seconds — saving approximately 1mA of continuous current draw.

---

## 6. Data Flow

### 6.1 Sensor Data Path (every 60 seconds)

All sensor processing uses **integer-only math** (no floating point, no libm). This saves ~3KB of flash on the FPU-less Cortex-M4.

```
Sensors                     Processing                     Storage              BLE
────────                    ──────────                     ───────              ───

APDS-9306 ──I2C──► raw ALS ──► × 153 / 1000 ──► lux_x100 (int) ──┐
                                                                    │
PDM Mic ──DMA──► buffer ──► Σ(x²)/N ──► ilog2 × 3010 ──► dB (int)┤
(on-demand,                                                         ├──► sensor_reading_t
 300ms burst)                                                       │      (20 bytes)
                                                                    │
MCP9700 ──ADC──► raw ──► (mV-500) ──► temp_x10 (int, 0.1°C) ─────┤
                                                                    │
boot_seconds + epoch ──────────────────► timestamp ────────────────┘
                                                                    │
                                              ┌─────────────────────┤
                                              ▼                     ▼
                                     nrf_fstorage_write()    sensor_update_ble()
                                     (non-blocking state     (GATT value + notify)
                                      machine: erase→write)  Lux:uint16, dB:uint8,
                                     Circular buffer,         Temp:int16
                                     2040 records
```

**Sensor record format** (20 bytes, all integers):
```
Offset   Size   Type      Field
0        4      int32_t   temp_x10  (temperature in 0.1°C)
4        4      int32_t   lux_x100  (lux in centilux)
8        4      int32_t   db        (sound level dB)
12       4      uint32_t  seq_num   (auto-increment)
16       4      uint32_t  timestamp (Unix epoch or boot seconds)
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
            │ CONNECTED       │
            │                 │
            │ • Store conn    │
            │   handle        │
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
            │ • Battery level │
            │ • Flash download│
            │ • Vibrator ctrl │
            │ • Time sync     │
            └────────┬────────┘
                     │ Phone disconnects
                     ▼
            ┌─────────────────┐
            │ DISCONNECTED    │
            │                 │
            │ • Reset auth    │
            │ • Stop transfer │
            │ • Resume slow   │
            │   advertising   │
            └─────────────────┘
```

### 6.3 Flash Bulk Transfer Flow (Batched)

Notifications pack multiple records per packet based on the negotiated MTU. At default MTU (23 bytes), one record per packet. At higher MTU (e.g., 247 bytes), up to 12 records per packet — dramatically reducing transfer time for 2040 records.

```
Phone writes to Transfer Char (0x152A)
        │
        ▼
flash_transfer_start()
  count = total records
  index = 0
        │
        ▼
  ┌─────────────────────────────────────────┐
  │ Main loop: flash_transfer_send_next()   │◄──────────────┐
  │                                         │               │
  │ Calculate batch size from MTU           │               │
  │ batch = (MTU - 3) / 20                  │               │
  │                                         │               │
  │ Read batch records from flash           │               │
  │ Send as single BLE notification         │               │
  │         │                               │               │
  │         ├── Success → index += batch    │               │
  │         │   └── if index >= count       │               │
  │         │       → transfer complete     │               │
  │         │                               │               │
  │         └── NRF_ERROR_RESOURCES         │               │
  │             → m_flash_tx_ready = false  │               │
  │                     │                   │               │
  └─────────────────────┼───────────────────┘               │
                        │                                    │
                        ▼                                    │
           BLE_GATTS_EVT_HVN_TX_COMPLETE ───────────────────┘
           m_flash_tx_ready = true
```

### 6.4 Vibrator Timer Flow

The vibrator service provides three independent controls: manual start/stop, intensity adjustment, and a countdown timer with auto-repeat.

```
Phone writes to Control Char (0x152E)
  ├── 0x00 → vibrator_stop() → DONE
  └── 0x01 → vibrator_start(m_vib_intensity) → RUNNING

Phone writes to Intensity Char (0x1531)
  └── 0–100 → m_vib_intensity = value
              (if motor running, duty cycle updates live)

Phone writes to Timer Char (0x1532)
  ├── 0 → stop all, mode = STOP
  └── N seconds → mode = TIMER, start countdown
        │
        ├── N ≤ 500  → single app_timer shot
        └── N > 500  → 60s ticks until remaining ≤ 500,
                        then final precise shot
        │
   Timer expires → m_vib_timer_expired flag
        │
        ▼
   Main loop: vibrator_start(m_vib_intensity)
              Start 5s duration timer
        │
   5 seconds → m_vib_stop_pending flag
        │
        ▼
   Main loop: PWM stop
        │
        ├── Timer mode active? → restart countdown (repeat)
        └── Otherwise → vibrator_stop()
        │
   (cycle repeats until phone sends Control=0 or Timer=0)
```

### 6.5 Non-blocking Flash Write Flow

Flash writes use a state machine driven by the `nrf_fstorage` callback, eliminating the blocking `wait_for_flash()` spin loop. The main loop continues processing events while flash operations complete in the background.

```
flash_sensor_store() called
        │
        ├── First slot on new page?
        │     YES: m_flash_state = ERASING
        │           nrf_fstorage_erase() → returns immediately
        │           │
        │           ▼ (callback fires when erase done)
        │           m_flash_state = WRITING
        │           nrf_fstorage_write() → returns immediately
        │           │
        │           ▼ (callback fires when write done)
        │           m_flash_state = IDLE
        │
        └── Same page (no erase needed)?
              m_flash_state = WRITING
              nrf_fstorage_write() → returns immediately
              │
              ▼ (callback)
              m_flash_state = IDLE
```

### 6.6 Fast Boot: Flash Index Recovery

On boot, the firmware must find the last-written record slot. Instead of scanning all 2040 records (slow), it uses a two-phase approach:

```
Phase 1: Scan first record of each page (10 reads)
  → Find the page with the highest sequence number

Phase 2: Scan all slots in that page + the next page (≤408 reads)
  → Find the exact slot with the highest sequence number

Result: write_index, next_seq, total_count restored
         Max reads: ~418 instead of 2040 (~5× faster boot)
```

---

## 7. Interrupt Priority Map

| Priority | Source | Handler | Action |
|----------|--------|---------|--------|
| 0 (highest) | SoftDevice | (internal) | BLE radio, timing critical |
| 2 | SoftDevice | (internal) | BLE stack events |
| 3 | BLE observer | `ble_evt_handler` | Connection, write, disconnect events |
| 6 | TWI0 | (blocking mode) | I2C transactions |
| 7 (lowest) | GPIOTE | `gpio_int_handler` | Hall/USB flag set |
| 7 | PDM | `pdm_event_handler` | Sound buffer swap + RMS calc |
| 7 | PWM0 | (none, NULL handler) | Vibrator motor |
| 7 | RTC1 | app_timer | Timer expiry callbacks |
| 7 | SAADC | `saadc_callback` | ADC conversion done |
| 7 | fstorage | `sensor_fs_evt_handler` | Non-blocking flash state machine |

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
| `m_flash_state` | `flash_state_t` | Non-blocking flash state (IDLE / ERASING / WRITING) |
| `m_vib_mode` | `uint8_t` | Vibrator state (STOP / RUNNING / TIMER) |
| `m_vib_intensity` | `uint8_t` | Vibrator duty cycle (0–100%, default 50) |
| `m_vib_timer_value` | `uint32_t` | Countdown seconds (for repeat) |

### ISR Flags (set in interrupt, cleared in main loop)

| Flag | Set By | Triggers |
|------|--------|----------|
| `m_gpio_int_triggered` | GPIOTE IRQ (P0.28) | Battery LED + fast BLE advertising |
| `m_usb_detect_triggered` | GPIOTE IRQ (P0.30) | Battery LED + fast BLE advertising |
| `m_pdm_wake_pending` | PDM pre-wake timer (59.7s) | Start PDM microphone |
| `m_sensor_read_pending` | Sensor timer (60s) | Full sensor read cycle + PDM stop |
| `m_batt_read_pending` | Battery timer (60s) | ADC battery measure + BAS update |
| `m_ble_sleep_pending` | BLE active timer (10s) | Switch to slow advertising |
| `m_vib_timer_expired` | Countdown timer | Start vibration burst |
| `m_vib_stop_pending` | Duration timer (5s) | Stop PWM, maybe restart countdown |
| `m_flash_busy` | fstorage operations | Non-blocking flash state tracking |
| `m_flash_tx_ready` | BLE TX complete event | BLE transfer flow control |

---

## 9. Error Handling Strategy

| Scenario | Handling | Impact |
|----------|----------|--------|
| Peripheral init failure | `APP_ERROR_CHECK` → system reset | Device reboots |
| Flash write/erase failure | State machine resets to IDLE | Record may be lost, device continues |
| BLE notification failure | Error code ignored (client not subscribed) | Silent, no impact |
| BLE TX buffer full | `m_flash_tx_ready = false`, retry on TX_COMPLETE | Transfer pauses, resumes |
| I2C read failure | Returns 0 / false, logged via RTT | Sensor reads zero |
| Conn param negotiation fail | Disconnect | Phone must reconnect |
| Auth timeout (30s) | Disconnect | Phone must reconnect |

---

## 10. Memory Layout

### Flash (192 KB)

```
Address     Size     Region
────────────────────────────────────────────────────
0x00000     4 KB     MBR (Master Boot Record)
0x01000     96 KB    SoftDevice S112
0x19000     52 KB    Application Code (linker LENGTH = 0xD000)
0x26000     40 KB    Sensor Data (10 pages × 4 KB, 2040 records)
0x30000     ---      End of Flash
```

The linker script enforces `LENGTH = 0xD000` (52 KB) to prevent application code from silently overwriting sensor data.

### RAM (24 KB)

```
0x20000000   8 KB    SoftDevice RAM
0x20002000  16 KB    Application RAM (stack, globals, BSS)
0x20006000   ---     End of RAM
```

### Build Output

```
   text     data      bss      dec      hex
  37860      472     3816    42148     a4a4
```

---

## 11. Design Decisions

| Decision | Rationale |
|----------|-----------|
| **Single-file firmware** | Reduces build complexity for a small embedded project. All application logic in `main.c` |
| **Integer-only math** | nRF52810 has no FPU. Software float via libm added ~3KB. Integer `ilog2` gives ±1 dB accuracy, sufficient for relative sound level |
| **PDM on-demand** | Microphone runs only 300ms per 60s cycle. Saves ~1mA continuous current. PDM DMA fills a 256-sample buffer in ~250ms at 1.032 MHz |
| **Non-blocking flash** | `wait_for_flash()` spin loop blocked the main loop during 4KB page erases (~85ms). State machine lets BLE and timers continue |
| **Batched BLE transfer** | With MTU 247, packs 12 records per notification. Transfers 2040 records in ~170 packets instead of 2040 — reduces transfer time by ~10× |
| **Standard BAS** | Battery Service (0x180F) is recognized by iOS/Android natively. Phone can show battery level without custom parsing |
| **Fast boot scan** | Reading 2040 records at boot took ~200ms. Page-header scan + targeted slot scan reduces to ~40ms |
| **Flag-driven architecture** | ISR-safe pattern. No RTOS needed. Minimal RAM overhead. Well-suited for BLE peripheral with SoftDevice |

---

*Document reflects firmware after optimization pass (PDM on-demand, integer math, non-blocking flash, batched BLE, BAS, linker protection, fast boot scan)*
