# BLE Services — Detailed Functionality

Device Name: **DUSQ_CHARGER**
Custom UUID Base: `{23D1BCEA-5F78-2315-DEEF-1212-xxxx-0000}`
Sequential UUIDs: `0x1523–0x1533`

---

## Service 1: Auth Service (UUID 0x1523)

| Characteristic | UUID | Properties | Size | Format |
|----------------|------|------------|------|--------|
| Auth | 0x1524 | Write, Notify | 3 bytes | raw bytes |

### How authentication works

1. Phone connects → device starts 30-second auth timer
2. Phone writes 3 bytes `{0x00, 0x00, 0x00}` to Auth char
3. Firmware compares with `memcmp(data, AUTH_PIN, 3)`
4. Match → `m_authenticated = true`, auth timer stopped, Status char notified
5. Mismatch → RTT warning with received bytes: `Auth FAIL tried: xx xx xx BUT expected: 00 00 00`
6. 30s timeout with no correct PIN → device disconnects, returns to slow advertising

### Access control

All other services (except Battery) require authentication. Write handlers check `m_authenticated` before processing. Unauthenticated writes are silently ignored.

---

## Service 2: Sensor Service (UUID 0x1525)

| Characteristic | UUID | Properties | Size | Format | Description |
|----------------|------|------------|------|--------|-------------|
| Lux | 0x1526 | Read, Notify | 2 bytes | uint16_t LE | 0–65535 lux |
| dB | 0x1527 | Read, Notify | 1 byte | uint8_t | 0–120 dB |
| Temperature | 0x1528 | Read, Notify | 1 byte | int8_t | °C (-128 to +127) |
| Status | 0x1529 | Read, Notify | 10 bytes | packed | Debug status |

### Sensor notifications

- Sent every 60 seconds when connected + authenticated
- Triggered by `ble_svc_notify_sensor()` in the EVT_SENSOR_TICK handler
- Phone must **subscribe to notifications** (enable CCCD) on each characteristic to receive data
- **Read** returns the last stored value at any time

### Status characteristic (0x1529) — 10 bytes packed (for debugging)

```
Byte 0:   System state (0=INIT, 1=SLOW_ADV, 2=FAST_ADV, 3=CONNECTED,
          4=AUTHENTICATED, 5=FLASH_TRANSFER, 6=ERROR)
Byte 1:   USB connected (0/1)
Byte 2:   Boost enabled (0/1)
Byte 3:   Hall closed (0/1)
Byte 4-5: Unsynced record count (uint16_t LE)
Byte 6:   Battery percent (0–100)
Byte 7:   Haptic active (0/1)
Byte 8-9: Reserved
```

Status is updated and notified on:
- Auth success
- BLE characteristic writes (EVT_BLE_WRITE)

---

## Service 3: Battery Service (UUID 0x180F — Standard BLE SIG)

| Characteristic | UUID | Properties | Size | Format | Description |
|----------------|------|------------|------|--------|-------------|
| Battery Level | 0x2A19 | Read, Notify | 1 byte | uint8_t | 0–100% |

- Uses the standard `ble_bas` module from nRF5 SDK
- Updated every 60 seconds via `ble_bas_battery_level_update()`
- Range: 3300mV = 0%, 4200mV = 100%
- Does **not** require authentication

---

## Service 4: Flash Data Service (UUID 0x152A)

| Characteristic | UUID | Properties | Size | Format | Description |
|----------------|------|------------|------|--------|-------------|
| Count | 0x152B | Read | 2 bytes | uint16_t LE | Unsynced records (0–5120) |
| *(0x152C reserved — Transfer merged into Record)* | | | | | |
| Record | 0x152D | Write, Notify | up to 176B | N × 8B | Write 0x01 to start transfer. Data via notify. |
| TimeSync | 0x152E | Write | 4 bytes | uint32_t LE | Unix epoch from phone |

### Count (0x152B)

Returns the number of records the phone hasn't downloaded yet. Updated:
- After every sensor tick (flash write)
- On authentication success

Read this before triggering a transfer to know how many records to expect.

### Record (0x152D) — combined trigger + data

**Write `0x01`** → starts bulk flash transfer
**Notify** → receives batched records (up to 22 × 8B = 176 bytes per notification)

#### Transfer protocol

```
Phone:                              Device:
  1. Subscribe to Record notify
  2. Write 0x01 to Record        →  flash_start_transfer()
                                     flash_send_next() — first batch
                                 ←  Notify: 176 bytes (22 records)
  3. ACK (automatic)             →  HVN_TX_COMPLETE → next batch
                                 ←  Notify: 176 bytes (22 records)
  4. ACK                         →  next batch
     ...                             ...
                                 ←  Notify: remaining bytes (< 176)
  5. ACK                         →  remaining == 0, transfer done
                                     sync_idx = write_idx
                                     meta_save()
```

#### What the phone receives

Each notification contains N × 8 bytes. Parse as:

```
For each 8-byte chunk:
  bytes 0–3:  timestamp (uint32_t LE)
  byte 4:     temp (int8_t)
  byte 5:     dB (uint8_t)
  bytes 6–7:  lux (uint16_t LE)
```

#### Important notes

- **Must subscribe to notifications** before writing `0x01`, otherwise data is silently dropped (RTT shows warning: `Records CCCD not enabled`)
- Blank records (from power-loss edge cases) are automatically skipped
- After transfer, Count char reads 0

### TimeSync (0x152E)

Phone writes a 4-byte Unix epoch (seconds since 1970-01-01). Device uses this to stamp future records with real time instead of boot_seconds.

---

## Service 5: Haptic Motor Service (UUID 0x152F)

| Characteristic | UUID | Properties | Size | Format | Description |
|----------------|------|------------|------|--------|-------------|
| Control | 0x1530 | Write | 1 byte | uint8_t | 0=off, 1=on (manual, immediate) |
| Intensity | 0x1531 | Read, Write | 1 byte | uint8_t | 0–100% PWM duty cycle |
| Timer | 0x1532 | Write | 4 bytes | uint32_t LE | Countdown seconds. Writing starts it. 0=cancel. |
| Status | 0x1533 | Read, Notify | 1 byte | uint8_t | 0=stopped, 1=on/buzzing, 2=countdown |

### Two independent features on one motor

**Feature A — Manual on/off (Control char):**
- Write `0x01` → motor ON immediately at set intensity, runs until `0x00`
- Write `0x00` → motor OFF immediately
- No countdown, no pattern

**Feature B — Countdown alarm (Timer char):**
- Write seconds (e.g. `78 00 00 00` = 120s) → countdown starts immediately
- After countdown expires → motor buzzes: **2s ON → 2s OFF → 2s ON → 2s OFF → 2s ON**
- One-shot — motor stops after 3 buzzes. Write Timer again for another alarm.
- Write `00 00 00 00` → cancel active countdown

Buzz pattern is hardcoded: 3 buzzes × 2s duration, 2s pause between.

### Usage examples

```
Example 1 — Manual control:
  Write Intensity = 0x50 (80%)
  Write Control = 0x01         → motor ON at 80%
                                  Status = 1
  Write Control = 0x00         → motor OFF
                                  Status = 0

Example 2 — Timer alarm:
  Write Intensity = 0x32 (50%)
  Write Timer = 78 00 00 00 (120s) → countdown starts NOW
                                       Status = 2
     [120 seconds pass, motor OFF, CPU sleeping]
     Timer expires:
       BUZZ 2s (Status=1) → pause 2s → BUZZ 2s → pause 2s → BUZZ 2s
       Status = 0 (done)

Example 3 — Cancel:
  Write Timer = 00 00 00 00    → cancel countdown
                                  Status = 0
```

### Status values

| Value | Meaning |
|-------|---------|
| 0 | Stopped |
| 1 | Motor on (manual) or buzzing (alarm) |
| 2 | Countdown active (waiting to buzz) |

### Defaults

- Intensity: 50% (if not set before use)
- Max countdown: 86400 seconds (24 hours)

### Requires authentication

All haptic writes are ignored unless `m_authenticated == true`.

---

## Connection Parameters

| Parameter | Value |
|-----------|-------|
| MTU | 185 bytes (negotiated on connect) |
| DLE | 251 bytes (Data Length Extension) |
| Connection interval | 100–200 ms |
| Slave latency | 0 |
| Supervision timeout | 4000 ms |
| Usable payload per notification | 182 bytes (185 - 3 ATT overhead) |

---

## Phone App Integration Checklist

| Step | Action | Expected |
|------|--------|----------|
| 1 | Scan for "DUSQ_CHARGER" | Device found |
| 2 | Connect | MTU negotiated to 185 |
| 3 | Write `00 00 00` to Auth (0x1524) | Auth OK, Status notified |
| 4 | Subscribe to Lux/dB/Temp notifications | Live sensor data every 60s |
| 5 | Read Count (0x152B) | Number of stored records |
| 6 | Subscribe to Record (0x152D) notify | Ready for transfer |
| 7 | Write `0x01` to Record (0x152D) | Receive record batches |
| 8 | Parse received bytes as 8B records | Extract timestamp/temp/dB/lux |
| 9 | Write TimeSync (0x152E) with epoch | Future records have real timestamps |
| 10 | Read Battery (0x2A19) | 0–100% |
