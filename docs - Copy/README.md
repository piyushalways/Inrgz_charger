# DUSQ Smart Charger — Firmware

> nRF52810 · S112 SoftDevice · nRF5 SDK 17.x · Bare-metal (no RTOS)

## Overview

The DUSQ Smart Charger is a BLE-connected charging case. It has its own battery that charges the DUSQ device (earbuds) when the lid is closed (no USB needed). USB-C charges the DUSQ box's internal battery. When USB is connected with the lid closed, both charge simultaneously.

The firmware uses a **hybrid state machine** — 7 system states for communication/activity level, plus individual sub-state tracking for every peripheral. Physical events (lid, USB) and BLE events drive transitions. Sensor logging runs continuously in all states.

---

## Product behavior

### Boot

1. Read hall sensor → determine actual lid state (do not assume closed).
2. If lid is closed → BOOST_EN set HIGH, start `m_boost_off_timer` (2hr).
3. If lid is open → BOOST_EN set LOW, no timer.
4. Sensors start 60s logging cycle.
5. BLE starts slow advertising (2s interval, connectable).
6. WDT started (5s timeout).
7. Read and validate flash metadata. If corrupted, fall back to last valid entry or reset counters.

### Lid closed (DUSQ device charging)

1. Hall sensor detects magnet → `EVT_HALL_CHANGE`.
2. BOOST_EN set HIGH (if not already).
3. Start `m_boost_off_timer` (2hr). If timer was already running, reset it to 2hr.
4. Flash battery LED (R/G/B based on level, 5s auto-off).
5. Start fast BLE advertising (40ms, 10s window), then fall back to slow.
6. Sensors continue 60s logging (unchanged).
7. If 2hr timer expires → BOOST_EN set LOW → DUSQ device stops charging.

### Lid open (no device inserted)

1. Hall sensor loses magnet → `EVT_HALL_CHANGE`.
2. Cancel `m_boost_off_timer` (if running).
3. BOOST_EN set LOW → DUSQ device stops charging immediately.
4. Flash battery LED (R/G/B, 5s auto-off).
5. Start fast BLE advertising (40ms, 10s window), then fall back to slow.
6. Sensors continue 60s logging (unchanged).

### USB connected

1. GPIOTE detects VBUS → `EVT_USB_CHANGE`.
2. DUSQ box battery begins charging (hardware charger IC, not firmware-controlled).
3. Flash battery LED (R/G/B, 5s auto-off).
4. Start fast BLE advertising (40ms, 10s window), then fall back to slow.
5. Sensors continue 60s logging (unchanged).
6. No effect on BOOST_EN — DUSQ device charging is controlled only by lid/timer.

### USB disconnected

1. GPIOTE detects VBUS loss → `EVT_USB_CHANGE`.
2. Flash battery LED (R/G/B, 5s auto-off).
3. Start fast BLE advertising (40ms, 10s window), then fall back to slow.
4. Sensors continue 60s logging (unchanged).

### Phone connects (from slow or fast adv)

1. GAP connection established.
2. 30s authentication window — phone must write 3-byte PIN {0x00, 0x00, 0x00}.
3. Auth success → full access to all services.
4. Auth fail / 30s timeout → disconnect → return to slow advertising (SYS_SLOW_ADV).

### Phone disconnects

1. Return to slow advertising (SYS_SLOW_ADV). No fast adv on disconnect.

### Battery low

1. Voltage < 3.5V → red LED.
2. Report via BLE battery service.
3. Voltage < 3.3V → critical (cutoff planned for future HW).

### DUSQ device charge cycle summary

```
┌──────────────────┐
│   BOOT           │
│   Read lid state │
│   If closed:     │
│     BOOST = ON   │
│     2hr timer    │
│   If open:       │
│     BOOST = OFF  │
└────┬─────────────┘
     ▼
┌──────────────────┐
│   CHARGING       │◄────────────────┐
│   BOOST = ON     │                 │
│   2hr timer      │                 │
│   running        │── Lid close ────┘
└────┬─────┬───────┘   (resets timer)
     │     │ Lid open
     │     ▼
     │  ┌──────────────────┐
     │  │   IDLE           │
     │  │   BOOST = OFF    │── Lid close ──► back to CHARGING
     │  │   Timer cancelled│
     │  └──────────────────┘
     │ 2hr expires
     ▼
┌──────────────────┐
│   CHARGE DONE    │
│   BOOST = OFF    │── Lid close ──► back to CHARGING
└──────────────────┘
```

Lid open at any point → cancel timer, BOOST OFF immediately.

---

## Hardware

### SoC: nRF52810

| Resource | Value |
|----------|-------|
| Core | ARM Cortex-M4 (no FPU) |
| Flash | 192 KB |
| RAM | 24 KB |
| SoftDevice | S112 v7.x (~96 KB flash, ~1.8 KB RAM) |
| BLE | Peripheral only, 1 connection, 1 Mbps PHY |
| Reserved by SD | RTC0, TIMER0 |
| Available PWM | PWM0 only (1 instance, 4 channels) |

### Pin map

| Pin | Function | Interface | Notes |
|-----|----------|-----------|-------|
| P0.07 | PDM mic clock | PDM CLK | 1.032 MHz |
| P0.08 | PDM mic data | PDM DIN | Mono, left-falling edge |
| P0.13 | Haptic motor | PWM0 ch0 | 1 MHz base, top=100 |
| P0.15 | VBAT probe enable | GPIO output | Always ON |
| P0.20 | VBUS probe enable | GPIO output | Always ON |
| P0.11 | Boost converter enable | GPIO output | HIGH=DUSQ device charging, LOW=off |
| P0.22 | LED Green | GPIO output | Active-low (sink mode) |
| P0.23 | LED Blue | GPIO output | Active-low (sink mode) |
| P0.24 | LED Red | GPIO output | Active-low (sink mode) |
| P0.26 | I2C SDA (APDS-9306) | TWI0 | 100 kHz |
| P0.27 | I2C SCL (APDS-9306) | TWI0 | 100 kHz |
| P0.28 | Hall effect sensor | GPIOTE | Toggle sense, pullup |
| P0.29 | MCP9700 temperature | SAADC AIN5 | 10 mV/°C, 500 mV offset |
| P0.30 | USB cable detection | GPIOTE | Toggle sense, no pull |
| P0.31 | Battery voltage | SAADC AIN7 | Via 2:1 divider |

### LED drive (sink mode)

- `pin_clear()` → pin LOW → LED ON (current sinks into MCU)
- `pin_set()` → pin HIGH → LED OFF

---

## System state machine

### 7 system states

```
                SYS_INIT
                  │ Boot complete
                  ▼
         ┌──────SYS_SLOW_ADV ◄─────────── 10s timeout / auth fail / BLE disconnect
         │        │ Lid/USB event          │
         │        ▼                        │
         │      SYS_FAST_ADV ─────────────►┘
         │        │                        │
   Phone connects │ Phone connects         │
         │        │                        │
         │        ▼                        │
         └─────►SYS_CONNECTED ─────────────┤ Auth fail/30s timeout → disconnect
                  │ Auth success           │
                  ▼                        │
                SYS_AUTHENTICATED ◄── Transfer done
                  │ Download start         │
                  ▼                        │
                SYS_FLASH_TRANSFER ────────┘ BLE disconnect → SYS_SLOW_ADV

                SYS_ERROR ◄── Critical failure (BLE stack, flash)
                  │ Attempt recovery → SYS_INIT (re-init all peripherals)
                  │ If recovery fails → WDT reset
```

### State behavior

| State | BLE | Sensors | Haptic | LED |
|-------|-----|---------|----------|-----|
| SYS_INIT | — | — | — | — |
| SYS_SLOW_ADV | Slow adv (2s) | 60s always | No conn | Batt color 5s on lid/USB event |
| SYS_FAST_ADV | Fast adv (40ms), 10s | 60s always | No conn | Batt color 5s on lid/USB event |
| SYS_CONNECTED | Connected, waiting PIN | 60s always | Rejected | Batt color 5s on lid/USB event |
| SYS_AUTHENTICATED | Authenticated | 60s always | Accepted | Batt color 5s on lid/USB event |
| SYS_FLASH_TRANSFER | Bulk download | 60s always | Accepted | Batt color 5s on lid/USB event |
| SYS_ERROR | Slow adv (2s) | Stopped | Blocked | Red blink |

---

## Peripheral sub-states

### BLE

| State | Description |
|-------|-------------|
| BLE_INIT | SoftDevice + services initializing |
| BLE_ADV_SLOW | 2s interval, unlimited, connectable |
| BLE_ADV_FAST_10S | 40ms interval, 10s window, connectable |
| BLE_CONNECTING | GAP connection establishing |
| BLE_CONNECTED | Connected, waiting for PIN (maps to SYS_CONNECTED) |
| BLE_AUTHENTICATED | Authenticated, full access (maps to SYS_AUTHENTICATED) |
| BLE_ERROR | Stack failure → triggers SYS_ERROR |

### Battery (product-level)

| State | Condition | Action |
|-------|-----------|--------|
| BATT_INIT | First measurement pending | — |
| BATT_IDLE | No USB, lid open | — |
| BATT_CHARGING | USB, voltage < 4.0V | Box charging |
| BATT_FULL | USB, voltage >= 4.0V | Charge complete |
| BATT_LOW | No USB, voltage < 3.5V | Red LED |
| BATT_CRITICAL | No USB, voltage < 3.3V | Red LED (cutoff planned) |

### PDM microphone

| State | Description |
|-------|-------------|
| MIC_INIT | PDM config |
| MIC_SLEEP | PDM off (~1mA saved) |
| MIC_READING | PDM on, 5s capture window |
| MIC_DONE | dB computed, PDM stopped |
| MIC_ERROR | Retry once → SLEEP |

### Ambient light (APDS-9306)

| State | Description |
|-------|-------------|
| LIGHT_INIT | TWI + sensor config |
| LIGHT_SLEEP | Idle between reads |
| LIGHT_READING | I2C read in progress |
| LIGHT_DONE | Lux: (raw * 156) >> 10 |
| LIGHT_ERROR | Retry once → SLEEP |

### Temperature ADC (MCP9700)

| State | Description |
|-------|-------------|
| TEMP_INIT | SAADC ch0 setup |
| TEMP_SLEEP | Idle |
| TEMP_READING | Conversion in progress |
| TEMP_DONE | (mv - 500) / 10 as int8 |
| TEMP_ERROR | Retry once → SLEEP |

### Battery ADC

| State | Description |
|-------|-------------|
| BATT_ADC_INIT | SAADC ch1 setup |
| BATT_ADC_SLEEP | Idle. VBAT_PROBE_EN always on. |
| BATT_ADC_READING | Conversion in progress |
| BATT_ADC_DONE | (raw * 3600 / 1024) * 2 mV |
| BATT_ADC_ERROR | Retry once → SLEEP |

### Flash storage

| State | Description |
|-------|-------------|
| FLASH_INIT | fstorage + metadata read |
| FLASH_IDLE | Ready |
| FLASH_ERASING | Async page erase |
| FLASH_WRITING | Async record write |
| FLASH_TRANSFERRING | BLE bulk download |
| FLASH_ERROR | Operation failed |

### Haptic motor

| State | Description |
|-------|-------------|
| HAPTIC_INIT | PWM0 config |
| HAPTIC_IDLE | Motor off |
| HAPTIC_COUNTING | Countdown running |
| HAPTIC_BUZZING | Motor on 50% duty |

### Hall sensor

| State | Description |
|-------|-------------|
| HALL_INIT | GPIOTE setup |
| HALL_LID_OPEN | Pin HIGH |
| HALL_LID_CLOSED | Pin LOW (magnet) |

### USB detection

| State | Description |
|-------|-------------|
| USB_INIT | GPIOTE setup |
| USB_DISCONNECTED | Pin LOW |
| USB_CONNECTED | Pin HIGH (VBUS) |

---

## Sensor data packet (8 bytes)

For detailed sensor pipeline, signal processing, and timing, see [SENSOR_DATA.md](docs/SENSOR_DATA.md).

```c
typedef struct __attribute__((packed)) {
    uint32_t timestamp;   // 4B — Unix epoch or boot seconds
    int8_t   temp;        // 1B — °C (-128..+127)
    uint8_t  db;          // 1B — 0..120 dB
    uint16_t lux;         // 2B — 0..65535 lux
} sensor_record_t;
```

Error markers: temp=127, lux=0xFFFF, db=0xFF

### Timestamp behavior

The `timestamp` field in each record works in two modes:

**Before phone sync**: timestamp is `boot_seconds` — seconds since power on, incremented by 60 each cycle. Starts at 0.

**After phone sync**: the phone writes a Unix epoch (uint32_t) to the TimeSync characteristic (0x152E). The firmware stores this value along with the current `boot_seconds` at that moment. From then on:

```
timestamp = sync_epoch + (current_boot_seconds - boot_seconds_at_sync)
```

This keeps working for days until the next power cycle. After a reset, it falls back to boot seconds until the phone syncs again. The phone app can detect unsynced records (timestamp < 1000000000) and handle them accordingly.

---

## Flash storage layout

nRF52810 flash: 192KB total, 4KB per page (48 pages). Pages must be fully erased before rewriting.

For detailed operation flow, error handling, and power-loss recovery, see [FLASH_OPERATION.md](docs/FLASH_OPERATION.md).

### Memory map

| Address | Page | Content |
|---------|------|---------|
| 0x00000–0x18FFF | 0–24 | SoftDevice S112 (100 KB) |
| 0x19000–0x24FFF | 25–36 | Application code (48 KB, ~35 KB used) |
| 0x25000–0x25FFF | 37 | Metadata — 1024 × 4B packed words |
| 0x26000–0x2FFFF | 38–47 | Sensor data — 5120 × 8B records (40 KB) |

### Circular buffer

- 10 data pages × 512 records/page = 5120 slots max
- At 1 record/minute, fills in ~3.6 days
- When full, wraps to start — oldest unsynced records are lost (sync_idx jumps forward)

### Metadata format

Each 4-byte word packs both pointers:
- Upper 16 bits: `write_idx` (0–4095)
- Lower 16 bits: `sync_idx` (0–4095)

Saved after every write. 1024 slots per page = ~17 hours before page erase and restart.

### Boot recovery

1. `meta_scan()` — find last non-blank word in page 39 → recover write_idx + sync_idx
2. Bounds validation — if either index >= 4096, reset to 0
3. `data_scan()` — scan forward from write_idx to find first blank slot (catches records written after last meta_save)

### Error handling

- Write/erase failures: skip record, retry next tick (no crash)
- `flash_wait()` timeout after 1000 iterations (prevents hang)
- Blank slots during transfer: skipped with warning log
- Buffer full wrap: force erase, sync_idx jumps forward, warning logged

---

## Timers (7 on RTC1)

| Timer | Mode | Interval | Event |
|-------|------|----------|-------|
| m_sensor_timer | Repeated | 60s | EVT_SENSOR_TICK |
| m_mic_start_timer | Single-shot | 55s | EVT_MIC_START |
| m_haptic_timer | Single-shot | Variable | EVT_HAPTIC_TICK |
| m_auth_timer | Single-shot | 30s | EVT_AUTH_TIMEOUT |
| m_led_off_timer | Single-shot | 5s | EVT_LED_OFF |
| m_ble_adv_timer | Single-shot | 10s | EVT_BLE_ADV_TIMEOUT |
| m_boost_off_timer | Single-shot | 2h (7200s) | EVT_BOOST_OFF |

### Boost-off timer (DUSQ device charge cutoff)

When the lid closes, `m_boost_off_timer` starts (or resets) a 2-hour countdown. On expiry (`EVT_BOOST_OFF`), the firmware disables BOOST_EN to stop DUSQ device charging (prevents overcharge). Opening the lid cancels the timer and immediately disables BOOST_EN — charging only happens while the lid is closed.

```
Lid close → BOOST_EN ON + start/reset m_boost_off_timer (7200s)
  ├─ Timer expires → clear BOOST_EN pin → DUSQ device charging stops
  └─ Lid open → cancel timer + clear BOOST_EN pin → charging stops immediately
Lid close again → BOOST_EN ON + reset timer to 7200s
```

---

## Watchdog timer (WDT)

The nRF52810 hardware watchdog is enabled at boot with a 5-second timeout. The main loop feeds the WDT on every iteration after `sd_app_evt_wait()` returns. If the firmware hangs (infinite loop, SoftDevice deadlock, peripheral stall), the WDT triggers a system reset.

| Parameter | Value |
|-----------|-------|
| Timeout | 5 seconds |
| Reload register | RR[0] (single channel) |
| Behavior during sleep | Pause (SLEEP=1) — WDT does not fire during `sd_app_evt_wait()` |
| Behavior during halt | Run (HALT=0) — ensures reset during debug hangs |

### Implementation notes

- `nrf_drv_wdt_init()` in `main()` after SoftDevice init.
- `nrf_drv_wdt_channel_alloc()` for one reload register.
- `nrf_drv_wdt_feed()` called at the top of the main event loop.
- Long operations (flash erase, bulk BLE transfer) must feed WDT in their callbacks.
- WDT cannot be stopped once started — this is a hardware constraint.

### Mic timing (60s cycle)

```
0s          55s         60s
├───────────┤───────────┤
  MIC_SLEEP   MIC_READING
              PDM ON      → dB computed → PDM OFF → read all → store → notify
```

---

## BLE services

Device Name: **DUSQ_CHARGER**
Custom UUID Base: {23D1BCEA-5F78-2315-DEEF-1212-xxxx-0000}
Sequential UUIDs: 0x1523–0x1533

### Service 1: Auth Service (UUID 0x1523)

| Characteristic | UUID | Properties | Size | Format | Description |
|----------------|------|------------|------|--------|-------------|
| Auth | 0x1524 | Write, Notify | 3 bytes | raw bytes | PIN {0x00, 0x00, 0x00}. 30s timeout. |

### Service 2: Sensor Service (UUID 0x1525)

| Characteristic | UUID | Properties | Size | Format | Description |
|----------------|------|------------|------|--------|-------------|
| Lux | 0x1526 | Read, Notify | 2 bytes | uint16_t LE | Ambient light (0–65535 lux) |
| dB | 0x1527 | Read, Notify | 1 byte | uint8_t | Sound level (0–120 dB) |
| Temperature | 0x1528 | Read, Notify | 1 byte | int8_t | Temperature in °C (-128 to +127) |
| Status | 0x1529 | Read, Notify | 10 bytes | packed | System debug status (see below) |

### Service 3: Battery Service (UUID 0x180F — Standard BLE)

| Characteristic | UUID | Properties | Size | Format | Description |
|----------------|------|------------|------|--------|-------------|
| Battery Level | 0x2A19 | Read, Notify | 1 byte | uint8_t | Battery 0–100% (3.3V=0%, 4.2V=100%) |

### Service 4: Flash Data Service (UUID 0x152A)

| Characteristic | UUID | Properties | Size | Format | Description |
|----------------|------|------------|------|--------|-------------|
| Count | 0x152B | Read | 2 bytes | uint16_t LE | Unsynced record count (0–5120) |
| Record | 0x152D | Write, Notify | up to 176B | N × 8B records | Write 0x01 to start bulk download. Batched sensor records via notify. |
| TimeSync | 0x152E | Write | 4 bytes | uint32_t LE | Unix epoch from phone |

### Service 5: Haptic Motor Service (UUID 0x152F)

| Characteristic | UUID | Properties | Size | Format | Description |
|----------------|------|------------|------|--------|-------------|
| Control | 0x1530 | Write | 1 byte | uint8_t | Manual on/off. 0=off, 1=on immediately. |
| Intensity | 0x1531 | Read, Write | 1 byte | uint8_t | 0–100 duty cycle %, default 50 |
| Timer | 0x1532 | Write | 4 bytes | uint32_t LE | Countdown alarm. Writing starts it. 0=cancel. Max 86400s. |
| Status | 0x1533 | Read, Notify | 1 byte | uint8_t | 0=stopped, 1=on/buzzing, 2=countdown active |

### Device status characteristic — Status (0x1529), 10 bytes packed (for debugging)

```
Byte 0: System state (SYS_INIT..SYS_ERROR)
Byte 1: USB connected (0/1)
Byte 2: Boost enabled (0/1)
Byte 3: Hall closed (0/1)
Byte 4-5: Unsynced record count (uint16_t LE)
Byte 6: Battery percent (0–100)
Byte 7: Haptic active (0/1)
Byte 8-9: Reserved
```

---

## BLE throughput

Default BLE MTU is 23 bytes (20 byte payload). With 8-byte sensor records, that's only 2 records per notification. Too slow for bulk sync.

### MTU exchange

On connection, request MTU 185 using `nrf_ble_gatt`. Enable Data Length Extension (DLE) so the link layer can carry larger packets without fragmentation.

| Parameter | Value |
|-----------|-------|
| Requested MTU | 185 bytes |
| ATT overhead | 3 bytes |
| Usable payload | 182 bytes |
| Records per packet | 22 (182 / 8) |

### Flash transfer flow

1. Phone writes `0x01` to Record char (0x152D) → firmware starts bulk send.
2. Firmware reads records from `sync_idx` to `write_idx`, skipping blank slots.
3. Pack up to 22 records (176 bytes) into one notification.
4. Send notification → wait for `BLE_GATTS_EVT_HVN_TX_COMPLETE` before sending next.
5. After all records sent → `sync_idx = write_idx` → save metadata.

No flooding — one notification in flight at a time. The TX complete event drives the next send.

For detailed BLE service documentation, see [BLE_SERVICES.md](docs/BLE_SERVICES.md).
For detailed flash operation flow, see [FLASH_OPERATION.md](docs/FLASH_OPERATION.md).

---

## Event system

```c
#define EVT_HALL_CHANGE      (1 << 0)
#define EVT_USB_CHANGE       (1 << 1)
#define EVT_SENSOR_TICK      (1 << 2)
#define EVT_MIC_START        (1 << 3)
#define EVT_BLE_ADV_TIMEOUT  (1 << 4)
#define EVT_HAPTIC_TICK         (1 << 5)
#define EVT_BLE_WRITE        (1 << 6)
#define EVT_FLASH_TX         (1 << 7)
#define EVT_AUTH_TIMEOUT     (1 << 8)
#define EVT_LED_OFF          (1 << 9)
#define EVT_MIC_DONE         (1 << 10)
#define EVT_BOOST_OFF        (1 << 11)
```

---

## Main loop event priority

Events are checked in this order every iteration. Higher = handled first.

```
HIGH:
  1. WDT feed
  2. BLE events (handled by SoftDevice, dispatched via observer)
  3. GPIOTE: EVT_HALL_CHANGE, EVT_USB_CHANGE

MEDIUM:
  4. EVT_MIC_START (start PDM)
  5. EVT_SENSOR_TICK (read all sensors, compute, store)
  6. EVT_MIC_DONE (dB ready)
  7. EVT_AUTH_TIMEOUT, EVT_LED_OFF, EVT_BLE_ADV_TIMEOUT
  8. EVT_BOOST_OFF, EVT_HAPTIC_TICK

LOW:
  9. Flash write (async, non-blocking)
  10. EVT_FLASH_TX (bulk transfer, one packet at a time)
```

No event handler blocks. All heavy processing (dB computation, flash write, BLE notify) runs in main loop context, not in ISR.

---

## Sensor read sequence (every 60s)

Sensors are read in a fixed order to avoid timing conflicts:

```
EVT_SENSOR_TICK fires
  1. Read temperature (SAADC ch0, ~100µs)
  2. Read battery voltage (SAADC ch1, ~100µs)
  3. Read ambient light (TWI read, ~2ms)
  4. Compute dB from PDM buffer (CPU, ~50µs)
  5. Stop PDM
  6. Pack 8-byte sensor record
  7. Write to flash (async)
  8. Update BLE characteristics + notify
  9. Write updated metadata (async)
```

PDM is already running (started at 55s by EVT_MIC_START). Steps 1-4 complete in <5ms total. Flash write is async — does not block the loop.

---

## Error handling

Each sensor subsystem retries once on failure, then enters SLEEP state. The system continues without the failed sensor — error markers are stored in the record (temp=127, lux=0xFFFF, db=0xFF).

| Subsystem | Retry | On persistent failure |
|-----------|-------|-----------------------|
| TWI (light sensor) | 1 retry | LIGHT_ERROR → LIGHT_SLEEP. Store lux=0xFFFF. |
| SAADC (temp/battery) | 1 retry | TEMP_ERROR / BATT_ADC_ERROR → SLEEP. Store temp=127. |
| PDM (mic) | 1 retry | MIC_ERROR → MIC_SLEEP. Store db=0xFF. |
| Flash write | No retry | Log error. Skip record. Do not block loop. |
| BLE stack | SoftDevice handles | On BLE_ERROR, attempt re-init. If fails → SYS_ERROR. |

Error counters are maintained per subsystem. If a sensor fails 10 consecutive times, it stays in SLEEP until next power cycle — no further retry attempts.

---

## RAM budget (estimated)

nRF52810 total RAM: 24KB (24576 bytes).

| Component | Estimated bytes |
|-----------|----------------|
| SoftDevice (S112) | ~1800 |
| BLE connection + GATT | ~1800 |
| BLE MTU buffer (185 bytes) | ~400 |
| PDM double buffer (2 × 256 × 2) | 1024 |
| Flash transfer batch buffer | 176 |
| Sensor record + metadata | 16 |
| Application variables | ~500 |
| Stack | 2048 |
| **Total estimated** | **~7764** |
| **Remaining** | **~16812** |

Margin is comfortable (~68% free). Validate with actual linker map after build.

---

## BLE connection stability

To prevent BLE drops during sensor/flash operations:

- All flash operations use `nrf_fstorage_sd` (SoftDevice-aware, yields to BLE events).
- No blocking calls in main loop. All waits use `sd_app_evt_wait()`.
- Sensor reads (SAADC, TWI) complete in <5ms — well within the 100-200ms connection interval.
- Connection parameters: 100-200ms interval, 0 slave latency, 4s supervision timeout.
- Flash erase deferred when connected (see Flash erase scheduling).

---

## Future considerations

- **BOOST current sensing**: Abstract BOOST control behind a function (`boost_enable()`, `boost_disable()`, `boost_is_charging()`). When current sensing hardware is added, only the implementation changes — the rest of the firmware calls the same interface.
- **Modular interfaces**: `sensors.c`, `flash.c`, `ble.c`, and `io.c` each expose a clean init/read/write API. Adding new sensors or services means adding to the existing module, not restructuring.

---

## Project structure

```
dusq-charger-fw/
├── README.md
├── docs/
│   ├── FLASH_OPERATION.md
│   ├── SENSOR_DATA.md
│   ├── BLE_SERVICES.md
│   ├── DIAGRAMS.md
│   ├── SYSTEM_FLOW.md
│   └── TEST_PLAN.md
├── src/
│   ├── main.c              (state machine, event loop, init)
│   ├── config/
│   │   ├── app_config.h    (timers, thresholds, auth PIN)
│   │   ├── ble_config.h    (UUIDs, MTU, connection params)
│   │   └── pin_config.h    (all pin assignments)
│   ├── ble_svc.c/.h        (BLE services, advertising, auth)
│   ├── sensors.c/.h        (SAADC, TWI, PDM, 60s cycle)
│   ├── flash.c/.h          (circular buffer, metadata, sync)
│   └── io.c/.h             (LED, haptic, hall, USB, boost)
├── pca10040e/s112/
│   ├── config/sdk_config.h (nRF SDK module toggles)
│   └── armgcc/Makefile
└── linker/
    └── nrf52810_app.ld
```

---

## Notes to consider

The following points from the legacy codebase should be addressed during development:

| # | Point | Suggested approach |
|---|-------|--------------------|
| 1 | Linker doesn't protect flash data region | Add FLASH_DATA and FLASH_META regions to linker script. Firmware must validate all flash write addresses fall within these regions before writing. |

---

## License

Proprietary — DUSQ Technologies
