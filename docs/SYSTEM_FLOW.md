# DUSQ Smart Charger — System Flow

**Platform:** nRF52810 + SoftDevice S112 v7.2.0 + nRF5 SDK 17.x

---

## Module Architecture

```
┌─────────────────────────────────────────────────────────┐
│                         main.c                          │
│                                                         │
│  ┌──────────┐   Event Flags   ┌──────────────────────┐  │
│  │  ISRs /  │ ─────────────► │   State Machine      │  │
│  │  Timers  │  (atomic u32)  │  state_machine_      │  │
│  └──────────┘                │  process(evts)       │  │
│                              └──────────────────────┘  │
│                                         │               │
│         ┌───────────────────────────────┼────────────┐  │
│         ▼               ▼              ▼             ▼  │
│    ble_svc.c        sensors.c       flash.c        io.c  │
│  (BLE stack/GATT) (ADC/I2C/PDM)  (fstorage)  (GPIO/PWM) │
└─────────────────────────────────────────────────────────┘
```

---

## Boot / Initialisation Sequence

```
main()
  │
  ├── timers_init()        — app_timer + 8 software timers on RTC1
  ├── io_init()            — GPIO, GPIOTE, SAADC, PWM0, LEDs
  ├── flash_init()         — nrf_fstorage_sd, scan meta page,
  │                          recover write_idx
  ├── sensors_init()       — TWI @ 400 kHz, APDS-9306 @ 0x52 ALS enable
  ├── ble_svc_init()
  │     ├── ble_stack_init()   nrf_sdh_enable → sd_ble_enable
  │     │                      RAM start = 0x200023D8
  │     ├── gap_params_init()  device name "DUSQ-Charger", PPCP
  │     ├── gatt_init()        MTU = 185
  │     ├── services_init()    Auth / Sensor / Flash / Haptic / BAS
  │     ├── advertising_init() slow 2 s adv interval
  │     └── conn_params_init() 100–200 ms, 4 s supervision
  │
  ├── wdt_init()           — 5 s, pauses during sleep (SLEEP=0)
  ├── io_boost_enable()    — OFF if lid open at boot
  ├── enter_slow_adv()     — SYS_SLOW_ADV, start advertising
  │
  └── for(;;) ─────────────── Main Event Loop ─────────────
        ├── nrf_drv_wdt_channel_feed()
        ├── app_sched_execute()
        ├── state_machine_process(g_events)
        ├── NRF_LOG_FLUSH()
        └── nrf_pwr_mgmt_run()   ← sd_app_evt_wait / WFI
```

---

## System State Machine

```
                    ┌─────────────────┐
                    │   SYS_INIT (0)  │
                    └────────┬────────┘
                             │ boot complete
                             ▼
              ┌──────────────────────────┐
              │      SYS_SLOW_ADV (1)    │◄── BLE disconnect
              │  adv interval = 2 s      │◄── Auth timeout (30 s)
              └──────────┬───────────────┘◄── Fast-adv timeout (10 s)
                         │ USB / lid event
                         ▼
              ┌──────────────────────────┐
              │      SYS_FAST_ADV (2)    │
              │  adv interval = 40 ms    │
              │  10 s window → SLOW      │
              └──────────┬───────────────┘
                         │ BLE connect
                         ▼
              ┌──────────────────────────┐
              │    SYS_CONNECTED (3)     │──► 30 s no auth → disconnect
              └──────────┬───────────────┘
                         │ client writes {0x00, 0x00, 0x00}
                         ▼
              ┌──────────────────────────┐
              │  SYS_AUTHENTICATED (4)   │
              │  sensor notifs enabled   │
              └──────────┬───────────────┘
                         │ client triggers flash transfer
                         ▼
              ┌──────────────────────────┐
              │  SYS_FLASH_TRANSFER (5)  │──► complete → SYS_AUTHENTICATED
              └──────────────────────────┘

          Any state ──► SYS_ERROR (6) on fault / WDT expiry
```

---

## Event Flags  (ISR → Main Loop)

| Flag | Bit | Source | Handler Action |
|---|---|---|---|
| `EVT_HALL_CHANGE` | 0 | GPIOTE P0.28 | Lid closed → Boost ON + 2hr timer; Lid open → Boost OFF |
| `EVT_USB_CHANGE` | 1 | GPIOTE P0.30 | Notify BLE status char; trigger fast adv |
| `EVT_SENSOR_TICK` | 2 | 60 s app_timer | Read all sensors → flash write → BLE notify |
| `EVT_MIC_START` | 3 | 55 s app_timer | Start PDM capture |
| `EVT_BLE_ADV_TIMEOUT` | 4 | 10 s app_timer | Switch fast → slow advertising |
| `EVT_HAPTIC_TICK` | 5 | Duration timer | Stop PWM, notify haptic status |
| `EVT_BLE_WRITE` | 6 | GATTS write | Handle auth PIN / flash trigger / haptic cmd |
| `EVT_FLASH_TX` | 7 | Transfer loop | Send next 22-record BLE packet |
| `EVT_AUTH_TIMEOUT` | 8 | 30 s app_timer | Disconnect if not authenticated |
| `EVT_LED_OFF` | 9 | 5 s timer | Turn off LEDs |
| `EVT_MIC_DONE` | 10 | PDM buffer cb | Pull dB result, stop PDM |
| `EVT_BOOST_OFF` | 11 | 2 hr app_timer | Auto-disable boost converter |

---

## 60-Second Sensor Cycle

```
t = 0 s   app_timer fires  EVT_SENSOR_TICK
            │
            ├── sensors_read_all(&rec, timestamp)
            │     ├── SAADC ch0 ──► temperature °C    (MCP9700, AIN5)
            │     │                 (mV − 500) / 10 → int8
            │     ├── SAADC ch1 ──► battery mV         (AIN7, ÷2 divider)
            │     │                 (code × 3600) / 1024
            │     ├── TWI read  ──► lux uint16          (APDS-9306 @ 0x52)
            │     │                 20-bit raw >> 4
            │     └── PDM buffer ─► dB uint8            (pre-captured at t=55s)
            │                       log2(mav) × 6
            │
            ├── flash_write_record(&rec)     — async, SD-safe
            │
            └── if SYS_AUTHENTICATED → ble_svc_notify_sensor(&rec)

t = 55 s  app_timer fires  EVT_MIC_START
            └── sensors_start_mic()
                  └── nrfx_pdm_start() → 512-sample buffer fills
                        └── buffer_ready_cb() (ISR)
                              ├── mean absolute value
                              ├── dB ≈ log2(mav) × 6
                              ├── nrfx_pdm_stop()
                              └── app_sched → EVT_MIC_DONE
                                    → dB stored for next EVT_SENSOR_TICK
```

---

## Timers (All Software, Multiplexed on RTC1)

| Timer | Mode | Interval | Fires |
|---|---|---|---|
| `m_sensor_timer` | Repeated | 60 s | `EVT_SENSOR_TICK` |
| `m_mic_start_timer` | Single-shot | 55 s | `EVT_MIC_START` |
| `m_auth_timer` | Single-shot | 30 s | `EVT_AUTH_TIMEOUT` |
| `m_boost_off_timer` | Single-shot | 2 hr | `EVT_BOOST_OFF` |
| `m_led_off_timer` | Single-shot | 5 s | `EVT_LED_OFF` |
| `m_ble_adv_timer` | Single-shot | 10 s | `EVT_BLE_ADV_TIMEOUT` |
| `m_haptic_timer` | Single-shot | variable | `EVT_HAPTIC_TICK` |

RTC0 is reserved by the SoftDevice. RTC1 runs at 32.768 kHz (RC oscillator, ±500 ppm).
All timer callbacks are dispatched via `app_scheduler` to the main loop — **no handler runs in ISR context**.

---

## BLE Connection & Auth Flow

```
SLOW ADV (2 s interval, unlimited)
  │
  └── Client connects
        │
        ├── 30 s auth timer starts         (SYS_CONNECTED)
        │
        ├── [Success] Client writes {0x00, 0x00, 0x00} to char 0x1524
        │     └── PIN match → SYS_AUTHENTICATED
        │           ├── Sensor notifications enabled
        │           ├── Battery level sent
        │           └── Flash transfer available
        │
        └── [Timeout] No auth in 30 s
              └── sd_ble_gap_disconnect() → SYS_SLOW_ADV
```

---

## BLE Services & Characteristics

Sequential UUIDs: 0x1523–0x1533. See [BLE_SERVICES.md](BLE_SERVICES.md) for full detail.

| Service | UUID | Characteristic | UUID | Properties |
|---|---|---|---|---|
| **Auth** | 0x1523 | Auth PIN | 0x1524 | Write+Notify |
| **Sensor** | 0x1525 | Lux | 0x1526 | Read / Notify |
| | | dB | 0x1527 | Read / Notify |
| | | Temperature | 0x1528 | Read / Notify |
| | | Status (debug) | 0x1529 | Read / Notify |
| **Flash** | 0x152A | Count | 0x152B | Read |
| | | Record | 0x152D | Write / Notify |
| | | TimeSync | 0x152E | Write |
| **Haptic** | 0x152F | Control | 0x1530 | Write |
| | | Intensity | 0x1531 | Read / Write |
| | | Timer (countdown) | 0x1532 | Write |
| | | Status | 0x1533 | Read / Notify |
| **Battery** | 0x180F | Battery Level | 0x2A19 | Read / Notify |

---

## Flash Storage Layout

```
nRF52810  192 KB Flash  (48 pages × 4 KB)

  Pages  0–24   0x00000–0x18FFF   SoftDevice S112 (100 KB)
  Pages 25–36   0x19000–0x24FFF   Application code (48 KB, ~35 KB used)
  Page  37      0x25000–0x25FFF   Metadata   (nrfx_nvmc direct)
  Pages 38–47   0x26000–0x2FFFF   Sensor records  (nrf_fstorage_sd async)
                                    5120 slots × 8 bytes = 40 KB ring buffer

  Record layout (8 bytes, packed):
  ┌───────────────┬─────────┬────────┬──────────────┐
  │ timestamp u32 │ temp i8 │  dB u8 │   lux u16    │
  └───────────────┴─────────┴────────┴──────────────┘
  Error sentinels: temp = 127   dB = 0xFF   lux = 0xFFFF
```

### Write Flow

```
flash_write_record(rec)
  │
  ├── entering new 4 KB page? (slot % 512 == 0)
  │     ├── sync_idx on this page? → jump sync forward (data lost, logged)
  │     └── nrf_fstorage_erase (async, wait for completion)
  │         If erase fails → skip write, retry next tick
  │
  ├── nrf_fstorage_write 8 bytes (async, SD-safe)
  │     If write fails → skip, don't advance write_idx
  │
  ├── write_idx++  (wraps at 5120)
  │
  └── flash_wait() + meta_save()  (every write — packed write_idx + sync_idx)
```

### Metadata Format

Each 4-byte word in page 37 packs both pointers:
- Upper 16 bits: write_idx (0–5119)
- Lower 16 bits: sync_idx (0–5119)

Saved after every write. 1024 slots = ~17 hours before page erase.

### BLE Bulk Transfer

```
Phone writes 0x01 to Record char (0x152D)
  │
  └── flash_start_transfer(conn_handle)
        ├── flash_send_next()  ← kicks first batch immediately
        │
        └── loop via EVT_FLASH_TX (HVN_TX_COMPLETE):
              flash_send_next()
                ├── read up to 22 records (176 bytes)
                ├── skip blank slots (0xFF — power-loss gaps)
                ├── ble_svc_flash_notify_record()
                │     → wait HVN_TX_COMPLETE before next batch
                └── remaining == 0 → sync_idx = write_idx → meta_save()
```

---

## Boost Converter Control Flow

```
Lid close  ──► BOOST_EN HIGH + start/reset m_boost_off_timer (7200 s)
  │
  ├── m_boost_off_timer expires (2 hr)
  │     └── EVT_BOOST_OFF → BOOST_EN LOW   (charge done)
  │
  └── Lid open (any time)
        └── EVT_HALL_CHANGE → cancel timer + BOOST_EN LOW

Lid close again ──► BOOST_EN HIGH + reset timer to 7200 s
```

---

## Power Management

| Component | Behaviour |
|---|---|
| **WDT** | 5 s timeout, pauses during `sd_app_evt_wait()` sleep |
| **CPU** | `nrf_pwr_mgmt_run()` → WFI between events |
| **Boost Converter** | ON when lid closes; 2-hour auto-off |
| **LEDs** | 5 s auto-off after any indication |
| **BLE Advertising** | Slow (2 s) default; Fast (40 ms) on lid/USB event |
| **PDM Mic** | Started at t=55 s; stopped after single dB sample |
| **SAADC** | One-shot blocking reads per 60 s cycle |
| **APDS-9306** | Continuous ALS; TWI always powered |

---

## Sensor Value Encoding

| Sensor | Input | Formula | Output Type | Error |
|---|---|---|---|---|
| Temperature | MCP9700 ADC | `(mV − 500) / 10` | int8 °C | 127 |
| Battery | ADC AIN7 | `(code × 3600) / 1024` × 2 | uint16 mV | — |
| Ambient Light | APDS-9306 20-bit | `raw >> 4` | uint16 | 0xFFFF |
| Sound | PDM MAV | `log2(mav) × 6` | uint8 dB | 0xFF |

---

## RTT Log Prefixes

| Prefix | Module | Example |
|---|---|---|
| `[BOOT]` | main — init | `[BOOT] Init complete` |
| `[BLE]` | ble_svc | `[BLE] Stack init, RAM start=0x200023D8` |
| `[SM]` | state machine | `[SM] -> SYS_SLOW_ADV` |
| `[SENS]` | sensors | `[SENS] Init complete` |
| `[FLASH]` | flash | `[FLASH] Init: write_idx=0 meta_slot=0` |
| `[IO]` | io_ctrl | `[IO] Init complete` |
| `[WDT]` | watchdog | `[WDT] Timeout! state=4` |
| `[ERR]` | fault handler | `[ERR] Fault id=0x4001 pc=... info=...` |
