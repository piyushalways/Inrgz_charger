# DUSQ Smart Charger — Sensor Data Report

How sensor data is acquired, stored to flash, shared over BLE in real-time, and bulk-downloaded by the phone.

---

## 1. Sensor Data Record

Every 60 seconds the firmware captures one reading from all three sensors and packs it into a 20-byte record. All fields are integers — no floating point is used anywhere in the data path.

```
┌──────────┬──────────┬──────────┬──────────┬──────────┐
│ temp_x10 │ lux_x100 │    db    │  seq_num │timestamp │
│  int32   │  int32   │  int32   │  uint32  │  uint32  │
│ 4 bytes  │ 4 bytes  │ 4 bytes  │ 4 bytes  │ 4 bytes  │
└──────────┴──────────┴──────────┴──────────┴──────────┘
                    Total: 20 bytes
```

| Field | Type | Unit | Example | How to decode |
|-------|------|------|---------|---------------|
| `temp_x10` | int32_t | 0.1°C | `253` | 25.3°C → divide by 10 |
| `lux_x100` | int32_t | centilux | `15300` | 153.00 lux → divide by 100 |
| `db` | int32_t | dB (relative) | `42` | 42 dB → use directly |
| `seq_num` | uint32_t | counter | `1057` | Auto-incrementing, never resets |
| `timestamp` | uint32_t | seconds | `1710432000` | Unix epoch if time-synced, otherwise seconds since boot |

---

## 2. Sensor Acquisition (every 60 seconds)

The sensor timer fires every 60 seconds and sets `m_sensor_read_pending = true`. The PDM microphone wakes 300ms earlier to fill its buffer. Here is the exact sequence that runs in the main loop:

```
T = 59.7s   PDM pre-wake timer fires
            │
            ▼
            m_pdm_wake_pending = true
            Main loop: nrfx_pdm_start()
            PDM begins filling DMA buffer (256 samples at 1.032 MHz ≈ 250ms)
            │
T = 60.0s   Sensor timer fires
            │
            ▼
            m_sensor_read_pending = true
            Main loop: read_and_update_sensors()
```

### Inside `read_and_update_sensors()`:

```
Step 1: Read Light Sensor (APDS-9306 via I2C)
        ├── Check apds9306_data_ready() → read status register over I2C
        ├── Read 3 bytes of raw ALS data (18-bit)
        └── Convert: lux_x100 = raw × 153 / 1000
            lux_int = lux_x100 / 100 (uint16_t for BLE)

Step 2: Compute Sound Level (PDM microphone)
        ├── Read m_sound_mean_sq (set by PDM DMA callback)
        ├── Integer log2 via bit-counting (ilog2_fixed)
        └── Convert: db = ilog2 × 3010 / 256000 (≈ 10 × log10)
            Accuracy: ±1 dB, clamped 0–120

Step 3: Read Temperature (MCP9700 via ADC)
        ├── adc_read_channel(0) → 10-bit raw value
        ├── Convert to mV: mv = raw × 3600 / 1024
        └── Convert to 0.1°C: temp_c_x10 = mv - 500
            (MCP9700: 10mV/°C, 500mV at 0°C)

Step 4: Increment boot time counter
        └── m_boot_seconds += 60

Step 5: Store to flash (non-blocking)
        └── flash_sensor_store(temp_c_x10, lux_x100, db_val)

Step 6: Update BLE characteristics + notify
        └── sensor_update_ble(lux_int, db_val, temp_c_x10)

Step 7: Stop PDM microphone
        └── nrfx_pdm_stop() — mic sleeps until next pre-wake
```

---

## 3. Writing to Flash (non-blocking)

The flash storage is a **circular buffer** spanning 10 pages (40 KB) of internal flash, holding up to **2040 records**. When the buffer is full, the oldest page is erased and overwritten.

### Flash Layout

```
Page 0:  0x26000 – 0x26FFF   slots 0–203     (204 records × 20 bytes = 4080, 16 bytes wasted)
Page 1:  0x27000 – 0x27FFF   slots 204–407
Page 2:  0x28000 – 0x28FFF   slots 408–611
Page 3:  0x29000 – 0x29FFF   slots 612–815
Page 4:  0x2A000 – 0x2AFFF   slots 816–1019
Page 5:  0x2B000 – 0x2BFFF   slots 1020–1223
Page 6:  0x2C000 – 0x2CFFF   slots 1224–1427
Page 7:  0x2D000 – 0x2DFFF   slots 1428–1631
Page 8:  0x2E000 – 0x2EFFF   slots 1632–1835
Page 9:  0x2F000 – 0x2FFFF   slots 1836–2039
```

### Address Calculation

```
record_addr(index):
    page = index / 204
    slot = index % 204
    return 0x26000 + (page × 4096) + (slot × 20)
```

### Write State Machine

Flash writes are **non-blocking**. The `nrf_fstorage` callback drives a state machine so the main loop can keep processing BLE events and timers while flash operations complete in the background.

```
flash_sensor_store() called
        │
        ├── Build sensor_reading_t with seq_num and timestamp
        │
        ├── Is this the first slot on a new page? (slot == 0)
        │     │
        │     YES ──► m_flash_state = ERASING
        │              nrf_fstorage_erase(page_addr)
        │              │
        │              ▼ [callback fires ~85ms later]
        │              m_flash_state = WRITING
        │              nrf_fstorage_write(record_addr, 20 bytes)
        │              │
        │              ▼ [callback fires ~50µs later]
        │              m_flash_state = IDLE ✓
        │
        └── Same page (no erase needed)?
              │
              └──► m_flash_state = WRITING
                    nrf_fstorage_write(record_addr, 20 bytes)
                    │
                    ▼ [callback fires ~50µs later]
                    m_flash_state = IDLE ✓
```

### State Variables After Write

```
m_write_index  = (previous + 1) % 2040     next slot to write
m_next_seq     = previous_seq + 1           monotonically increasing
m_total_count  = min(m_total_count + 1, 2040)
```

### Capacity & Overwrite Behavior

| Scenario | Behavior |
|----------|----------|
| Buffer not full (count < 2040) | Writes sequentially, no erase needed until page boundary |
| Buffer full (count = 2040) | Wraps around. Erases the next page (destroys 204 oldest records) before writing |
| 60s interval × 2040 records | **34 hours** of data before oldest records are overwritten |

---

## 4. Real-Time BLE Sharing (Sensor Service)

When a phone is connected and subscribed to notifications, **every 60-second sensor read also pushes live values over BLE** through three separate characteristics.

### Characteristics

| Char | UUID | Size | Type | Content |
|------|------|------|------|---------|
| Lux | 0x1526 | 2 bytes | uint16_t | Lux value (integer, 0–65535) |
| dB | 0x1527 | 1 byte | uint8_t | Sound level (0–120) |
| Temp | 0x1530 | 2 bytes | int16_t | Temperature in 0.1°C units |

### What happens in `sensor_update_ble()`:

```
For each of the 3 characteristics:
  1. sd_ble_gatts_value_set()   ← Update the GATT database value
                                   (so phone can read it anytime)
  2. sd_ble_gatts_hvx()         ← Push a BLE notification
                                   (phone receives it instantly if subscribed)
```

### Data format the phone receives:

```
Lux notification (2 bytes):   [low_byte, high_byte]  → little-endian uint16
dB notification  (1 byte):    [value]                 → uint8
Temp notification (2 bytes):  [low_byte, high_byte]  → little-endian int16 (÷10 for °C)
```

### When does this work?

- Notifications are sent **only when connected** (`m_conn_handle != INVALID`)
- If the phone hasn't subscribed (CCCD not enabled), `sd_ble_gatts_hvx` returns an error which is silently ignored
- The GATT value is still updated, so the phone can do a manual **read** at any time
- Sensor data is **always** written to flash regardless of BLE connection state

---

## 5. Bulk Download from Flash (Flash Data Service)

The phone can download all stored records at once. This is the primary way to retrieve historical sensor data.

### Service & Characteristics

| Char | UUID | Size | Direction | Purpose |
|------|------|------|-----------|---------|
| Count | 0x1529 | 4 bytes | Read | Total stored records (uint32_t) |
| Transfer | 0x152A | 1 byte | Write | Phone writes any value to start download |
| Record | 0x152B | up to 240 bytes | Notify | Batched sensor records stream here |
| TimeSync | 0x152C | 4 bytes | Write | Phone sends Unix epoch for timestamps |

### Step-by-step: How the phone downloads all records

```
┌──────────────────────────────────────────────────────────────────┐
│ PHONE                              FIRMWARE                      │
│                                                                  │
│ 1. Read Count Char (0x1529)  ───►  Returns uint32_t = 1500      │
│    "There are 1500 records"                                      │
│                                                                  │
│ 2. Subscribe to Record Char  ───►  Enable CCCD on 0x152B        │
│    (enable notifications)                                        │
│                                                                  │
│ 3. Write to Transfer Char    ───►  flash_transfer_start()        │
│    (0x152A, any value)              index = 0                    │
│                                     count = 1500                 │
│                                     active = true                │
│                                                                  │
│ 4.                            ◄───  Main loop calls              │
│    Receive notification              flash_transfer_send_next()  │
│    [record 0..N in batch]            repeatedly                  │
│                                                                  │
│ 5.                            ◄───  More notifications...        │
│    Receive notification              (batched per MTU)           │
│                                                                  │
│ 6.                            ◄───  index >= count               │
│    Transfer complete                 active = false              │
│    (no more notifications)                                       │
└──────────────────────────────────────────────────────────────────┘
```

### Batched Transfer Logic

Each BLE notification packs **as many records as the MTU allows**. This dramatically reduces the number of BLE packets needed.

```
Effective MTU → max payload = MTU - 3 (ATT overhead)
Records per packet = max_payload / 20

Examples:
  MTU  23 (default)  → payload 20  → 1 record/packet  → 1500 packets for 1500 records
  MTU 185            → payload 182 → 9 records/packet  → 167 packets for 1500 records
  MTU 247 (max)      → payload 244 → 12 records/packet → 125 packets for 1500 records
```

### Transfer Speed Estimate

| MTU | Records/pkt | Packets for 2040 records | Time @ 100ms conn interval |
|-----|-------------|--------------------------|---------------------------|
| 23 | 1 | 2040 | ~204 seconds (3.4 min) |
| 185 | 9 | 227 | ~23 seconds |
| 247 | 12 | 170 | ~17 seconds |

Actual throughput depends on connection interval, TX buffer depth (SoftDevice allows ~6 queued notifications), and whether the phone processes notifications quickly.

### Flow Control

The SoftDevice has a limited TX buffer. When full, `sd_ble_gatts_hvx()` returns `NRF_ERROR_RESOURCES`. The firmware handles this gracefully:

```
sd_ble_gatts_hvx() returns NRF_ERROR_RESOURCES
    │
    ▼
m_flash_tx_ready = false
(main loop stops calling flash_transfer_send_next)
    │
    ... SoftDevice transmits queued packets ...
    │
    ▼
BLE_GATTS_EVT_HVN_TX_COMPLETE event fires
    │
    ▼
m_flash_tx_ready = true
(main loop resumes sending)
```

This means the transfer **never drops records** — it just pauses and resumes.

### Record Ordering

Records are sent **oldest first**:

```
If buffer not full (count < 2040):
    Index 0 = first record ever written
    Index count-1 = most recent record

If buffer full (count = 2040, circular wrap):
    Index 0 → actual_slot = m_write_index (oldest surviving record)
    Index 2039 → actual_slot = m_write_index - 1 (most recent)

    actual_slot = (m_write_index + requested_index) % 2040
```

### How the phone should parse a batched notification

Each notification on Record Char (0x152B) contains N × 20 bytes:

```
Notification payload (e.g., 60 bytes = 3 records):

  Bytes 0–19:   Record 0 → temp_x10[4] + lux_x100[4] + db[4] + seq[4] + ts[4]
  Bytes 20–39:  Record 1 → temp_x10[4] + lux_x100[4] + db[4] + seq[4] + ts[4]
  Bytes 40–59:  Record 2 → temp_x10[4] + lux_x100[4] + db[4] + seq[4] + ts[4]

All values are little-endian.
Number of records in packet = notification_length / 20
```

---

## 6. Time Synchronization

Timestamps in sensor records default to `m_boot_seconds` (increments by 60 each reading). For meaningful timestamps, the phone must sync time.

### How it works:

```
Phone writes 4-byte Unix epoch to TimeSync Char (0x152C)
    │
    ▼
Firmware stores:
    m_time_sync_epoch = received_value       (e.g., 1710432000)
    m_time_sync_boot_seconds = m_boot_seconds (e.g., 300)
    m_time_synced = true
    │
    ▼
All future records use:
    timestamp = m_time_sync_epoch + (m_boot_seconds - m_time_sync_boot_seconds)

Example: boot_seconds=660, sync_epoch=1710432000, sync_boot=300
    → timestamp = 1710432000 + (660 - 300) = 1710432360
```

Records written **before** time sync will have small values (boot seconds: 60, 120, 180...). The phone can identify these by checking if `timestamp < 1000000000` (any Unix epoch after 2001 is >1B).

---

## 7. Complete Data Flow Summary

```
                    ┌─────────────────────────────────────┐
                    │         EVERY 60 SECONDS             │
                    └─────────────────┬───────────────────┘
                                      │
          ┌───────────────────────────┼───────────────────────────┐
          ▼                           ▼                           ▼
   ┌──────────────┐          ┌──────────────┐          ┌──────────────┐
   │  APDS-9306   │          │  PDM Mic     │          │  MCP9700     │
   │  (I2C)       │          │  (on-demand) │          │  (ADC)       │
   │              │          │              │          │              │
   │  raw → ×153  │          │  Σ(x²)/N →  │          │  raw → mV →  │
   │  /1000       │          │  ilog2 → dB  │          │  (mV-500)    │
   │              │          │              │          │              │
   │  lux_x100    │          │  db (uint8)  │          │  temp_x10    │
   │  (int32)     │          │  (int32)     │          │  (int32)     │
   └──────┬───────┘          └──────┬───────┘          └──────┬───────┘
          │                         │                         │
          └────────────┬────────────┴────────────┬────────────┘
                       │                         │
                       ▼                         ▼
              ┌─────────────────┐      ┌──────────────────┐
              │  FLASH STORAGE  │      │  BLE LIVE NOTIFY │
              │                 │      │                  │
              │ 20-byte record  │      │ Lux:  uint16 [2B]│
              │ written to next │      │ dB:   uint8  [1B]│
              │ slot in circular│      │ Temp: int16  [2B]│
              │ buffer          │      │                  │
              │ (non-blocking)  │      │ 3 notifications  │
              │                 │      │ sent if connected│
              └────────┬────────┘      └──────────────────┘
                       │
                       │  Accumulates up to 2040 records (34 hours)
                       │
                       ▼
              ┌─────────────────┐
              │  BULK DOWNLOAD  │
              │                 │
              │ Phone writes to │
              │ Transfer Char   │
              │ → batched       │
              │   notifications │
              │ → oldest first  │
              │ → flow control  │
              │ → all 2040 in   │
              │   ~17s at MTU247│
              └─────────────────┘
```

---

*Report generated from firmware source: main.c (post-optimization build, text=37,860 B)*
Every 60 seconds:
                    ┌──────────┐   ┌──────────┐   ┌──────────┐
                    │APDS-9306 │   │ PDM Mic  │   │ MCP9700  │
                    │  (I2C)   │   │(300ms on)│   │  (ADC)   │
                    └────┬─────┘   └────┬─────┘   └────┬─────┘
                         │              │              │
                         ▼              ▼              ▼
                    lux_x100          db            temp_x10
                     (int32)        (int32)         (int32)
                         │              │              │
                         └──────┬───────┴──────┬───────┘
                                │              │
                    ┌───────────▼──┐     ┌─────▼───────────┐
                    │ FLASH WRITE  │     │  BLE NOTIFY     │
                    │              │     │  (if connected)  │
                    │ 20-byte rec  │     │                  │
                    │ non-blocking │     │  Lux:  2 bytes   │
                    │ slot 0→2039  │     │  dB:   1 byte    │
                    │ wraps around │     │  Temp: 2 bytes   │
                    └──────┬───────┘     └─────────────────┘
                           │
                 Stored for up to 34 hours
                           │
                    ┌──────▼───────┐
                    │ BULK READ    │
                    │ (on demand)  │
                    │              │
                    │ Phone writes │
                    │ to 0x152A    │
                    │ → batched    │
                    │   notify on  │
                    │   0x152B     │
                    │ → oldest     │
                    │   first      │
                    └──────────────┘