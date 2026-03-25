# Sensor Data — Flow and Processing

## 60-Second Cycle Overview

```
0s                    55s              60s
├─────────────────────┤────────────────┤
  Sensors sleeping      PDM mic ON       Read all → pack → flash → notify
                        512 samples      Restart cycle
```

Every 60 seconds, the firmware reads all sensors, packs the data into an 8-byte record, writes it to flash, and notifies the phone (if connected and authenticated).

---

## Record Format

```c
typedef struct __attribute__((packed)) {
    uint32_t timestamp;   // 4B — Unix epoch or boot_seconds
    int8_t   temp;        // 1B — °C (-128..+127)
    uint8_t  db;          // 1B — 0..120 dB
    uint16_t lux;         // 2B — 0..65535 lux
} sensor_record_t;        // Total: 8 bytes
```

### Raw bytes example

```
3C 00 00 00 1A 28 72 01
├─────────┤ ├┤ ├┤ ├───┤
timestamp  temp dB  lux

timestamp = 0x0000003C = 60 (boot_seconds)
temp      = 0x1A = 26°C (room temperature)
dB        = 0x28 = 40 (normal room noise)
lux       = 0x0172 = 370 (indoor lighting)
```

### Error markers

| Sensor | Error value | Meaning |
|--------|-------------|---------|
| temp | 127 (0x7F) | SAADC read failed |
| dB | 255 (0xFF) | PDM not ready or failed |
| lux | 65535 (0xFFFF) | TWI/APDS9306 communication error |

---

## Sensor Pipeline — Step by Step

### 1. Temperature — MCP9700 via SAADC ch0

```
P0.29 (AIN5) → SAADC 10-bit → code (0–1023)
  V_mv = code × 3600 / 1024
  temp_C = (V_mv - 500) / 10
  Output: int8_t (-40 to +125°C)
```

- Gain: 1/6, Reference: 0.6V internal → full scale = 3.6V
- MCP9700 output: 500mV at 0°C, 10mV/°C
- Conversion time: ~100µs

### 2. Battery Voltage — via SAADC ch1

```
P0.31 (AIN7) → SAADC 10-bit → code (0–1023)
  V_pin = code × 3600 / 1024
  V_batt = V_pin × 2  (2:1 resistor divider, 10K/10K)
  percent = (V_batt - 3300) × 100 / 900
  rounded to nearest 5%
  Output: uint8_t (0, 5, 10, 15, ... 95, 100)
```

- VBAT probe enable (P0.15) must be HIGH — PNP switch enables the divider
- VBUS probe enable (P0.20) must be HIGH — enables USB voltage detection on P0.30
- Both probe enables are set HIGH at boot in `io_init()`
- Range: 3300mV (0%) to 4200mV (100%)
- Battery percent is sent via BLE Battery Service (0x2A19) in steps of 5%, not stored in flash record

### 3. Ambient Light — APDS9306-065 via TWI0

```
P0.26 (SDA) / P0.27 (SCL) → TWI0 400kHz → APDS9306 addr 0x52

  Init:  write reg 0x00 = 0x02 (ALS_EN)
  Read:  write reg 0x0D (no-stop) → read 3 bytes
         raw20 = byte0 | (byte1 << 8) | ((byte2 & 0x0F) << 16)
         lux = raw20 >> 4
  Output: uint16_t (0–65535 lux)
```

- I2C address: 0x52 (7-bit)
- If TWI NACK (error 0x8201): returns 0xFFFF
- Conversion time: ~2ms (dominated by TWI transfer)

### 4. Sound Level — T3902 PDM Microphone (calibrated dB SPL)

```
P0.06 (SELECT=LOW) → RIGHT channel
P0.07 (CLK) / P0.08 (DIN) → PDM peripheral

  Config: MONO, LEFTFALLING edge, 1.032 MHz clock, +20 dB gain (0x50)
  Double buffer: 2 × 256 samples, skip first 3 buffers (48ms warmup)

  Step 1: DC offset removal (T3902 has ~3% DC bias)
    dc = sum(all 256 samples) / 256

  Step 2: Mean Absolute Value of AC component
    mav = sum(|sample - dc|) / 256

  Step 3: Calibrated dB SPL
    Calibration: T3902 sensitivity = -26 dB FS @ 94 dB SPL
    At +20 dB gain: SPL offset = 94 - 6 × log2(MAV_ref) = 16
    if mav == 0 → dB = 0
    log2_val = 31 - __builtin_clz(mav)
    dB SPL = log2_val × 6 + 16
    clamped to 120 max

  Output: uint8_t (0–120 dB SPL)
```

| Environment | Expected dB SPL |
|-------------|----------------|
| Silence | 0 |
| Quiet room | 28–34 |
| Normal speech | 52–64 |
| Loud clap | 70–82 |
| Very loud | 84–100+ |

### Timing within the 60s cycle

```
t=0s:   Sensor timer fires (EVT_SENSOR_TICK from previous cycle)
        All sensors read, record packed and written to flash

t=55s:  Mic pre-start timer fires (EVT_MIC_START)
        PDM peripheral enabled, starts filling double buffers
        First 3 buffers discarded (48ms decimation filter warmup)
        Buffer 4 → compute_db → store dB in m_pdm_db → PDM stopped

t=60s:  Sensor timer fires again (EVT_SENSOR_TICK)
        Read temp, batt, lux (fast)
        Use pre-computed dB from PDM
        Pack record, write to flash, notify phone
        Restart mic pre-start timer for 55s
```

---

## Timestamp Behavior

### Before phone sync (boot_seconds)

Starts at 0, increments by 60 each sensor tick. Records have timestamps: 60, 120, 180...

### After phone sync (Unix epoch)

Phone writes a 4-byte Unix epoch to TimeSync char (0x152E). Firmware calculates:

```
timestamp = sync_epoch + (current_boot_seconds - boot_seconds_at_sync)
```

### Detecting unsynced timestamps

Phone app can check: if `timestamp < 1,000,000,000` (~year 2001), it's boot_seconds (not synced). If >= 1 billion, it's a valid Unix epoch.

---

## Data Flow Summary

```
Sensors → sensor_record_t → flash_write_record → flash page 40–47
                          → ble_svc_notify_sensor → BLE notification
                             (lux on 0x1526, dB on 0x1527, temp on 0x1528)
                          → ble_svc_update_flash_count → Count char (0x152B)
```

Every 60 seconds, the same record goes to both flash (permanent storage) and BLE (live notification if connected). The phone can get live data via sensor notifications, and historical data via flash transfer.
