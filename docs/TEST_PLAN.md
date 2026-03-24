# DUSQ Smart Charger Firmware — Test Plan

**Target:** nRF52810 (PCA10040e) + S112 SoftDevice v7.x
**SDK:** nRF5 SDK 17.x
**Build:** `pca10040e/s112/armgcc`

---

## Equipment Required

| Item | Purpose |
|------|---------|
| PCA10040e DK or DUSQ PCB | Target hardware |
| J-Link / nRF52810 DK debugger | Programming + RTT |
| J-Link RTT Viewer (or `JLinkRTTClient`) | Log output |
| nRF Connect (iOS or Android) | BLE client |
| Multimeter | Voltage / GPIO state measurement |
| Logic analyser (e.g. Saleae) | PWM duty cycle verification |
| Hall magnet | Lid-closed simulation |
| USB-C cable / 5 V source on USB detect pin | USB presence simulation |
| MCP9700 sensor on AIN5 (P0.29) | Temperature sensor |
| 2:1 voltage divider on AIN7 (P0.31) | Battery voltage |
| APDS-9306 breakout on I2C (P0.26 SDA, P0.27 SCL) | Ambient light |
| PDM microphone on P0.07 CLK / P0.08 DIN | Audio level |

---

## 1. Build & Flash

### 1.1 Clean Build

```bash
cd pca10040e/s112/armgcc
make clean && make
```

**Pass criteria:**
- Zero compiler errors, zero warnings
- `text` ≤ 57344 (56 KB, pages 25–38)
- `bss` ≤ 17696 (17.3 KB RAM budget)
- `_build/nrf52810_xxaa.hex` present

### 1.2 Flash

```bash
nrfjprog --program _build/nrf52810_xxaa.hex --chiperase --reset
```

**Pass criteria:**
- nrfjprog exits 0
- RTT Viewer shows boot log within 2 s

---

## 2. Boot & Initialisation

Open J-Link RTT Viewer, connect at 4 MHz SWD.

| # | Action | Expected RTT output | Pass |
|---|--------|---------------------|------|
| 2.1 | Power on / reset | `[BOOT] DUSQ Charger starting` | ☐ |
| 2.2 | — | `[IO] Init complete` | ☐ |
| 2.3 | — | `[SENS] Init complete` | ☐ |
| 2.4 | — | `[FLASH] Init: write_idx=N meta_slot=M` | ☐ |
| 2.5 | — | `[BLE] Stack init OK` | ☐ |
| 2.6 | — | State transitions to `SYS_SLOW_ADV` | ☐ |
| 2.7 | — | `[BLE] Advertising started` | ☐ |

---

## 3. Watchdog Timer

| # | Action | Expected behaviour | Pass |
|---|--------|-------------------|------|
| 3.1 | Normal operation for 30 s | No reset; RTT continues flowing | ☐ |
| 3.2 | Halt MCU in debugger > 5 s (pause J-Link) | Device resets automatically within 5 s of resume | ☐ |
| 3.3 | Post-WDT reset | RTT shows fresh boot sequence (not `[ERROR]`) | ☐ |

---

## 4. GPIO / IO Module

### 4.1 Hall Sensor (P0.28)

| # | Action | Expected RTT | GPIO P0.17 (BOOST_EN) | Pass |
|---|--------|-------------|----------------------|------|
| 4.1.1 | Hold magnet near hall sensor | `[IO] Hall changed` → `[SM] Lid CLOSED` | HIGH (BOOST on) | ☐ |
| 4.1.2 | Remove magnet | `[IO] Hall changed` → `[SM] Lid OPEN` | LOW (BOOST off) | ☐ |
| 4.1.3 | Toggle magnet 5× rapidly | 5 hall events logged, no crash | Tracks state | ☐ |

### 4.2 USB Detect (P0.30)

| # | Action | Expected RTT | Pass |
|---|--------|-------------|------|
| 4.2.1 | Apply 3.3 V to P0.30 | `[IO] USB detected` → `[SM] USB connected` | ☐ |
| 4.2.2 | Remove voltage | `[IO] USB removed` → `[SM] USB disconnected` | ☐ |

### 4.3 LEDs (active-low: P0.22 Green, P0.23 Blue, P0.24 Red)

| # | Action | Expected | Pass |
|---|--------|---------|------|
| 4.3.1 | Hall toggle (lid closed) | Green LED flashes on, then off after ~5 s | ☐ |
| 4.3.2 | USB toggle | Blue LED flashes on, then off after ~5 s | ☐ |
| 4.3.3 | `app_error_fault_handler` triggered (inject via debugger) | Red LED stays on continuously | ☐ |

### 4.4 BOOST_EN (P0.17)

| # | Action | Measure P0.17 (multimeter) | Pass |
|---|--------|--------------------------|------|
| 4.4.1 | Lid closed | +3.3 V (HIGH) | ☐ |
| 4.4.2 | Lid open | 0 V (LOW) | ☐ |
| 4.4.3 | Lid closed, wait 7200 s (or shorten `BOOST_MAX_S` to 10 for test) | Returns to LOW after timeout | ☐ |

---

## 5. BLE Stack

### 5.1 Advertising

| # | Action | Expected | Pass |
|---|--------|---------|------|
| 5.1.1 | Scan with nRF Connect | Device name "DUSQ-Charger" visible | ☐ |
| 5.1.2 | Hall/USB toggle → fast adv | RSSI updates more frequently (40 ms interval) | ☐ |
| 5.1.3 | 10 s after fast adv starts | Returns to 2 s slow interval | ☐ |
| 5.1.4 | `SYS_SLOW_ADV` sustained 60 s | Advertising still present | ☐ |

### 5.2 Connection & MTU

| # | Action | Expected | Pass |
|---|--------|---------|------|
| 5.2.1 | Connect with nRF Connect | `[BLE] Connected handle=0x0000` | ☐ |
| 5.2.2 | Inspect MTU in nRF Connect | MTU shown as 185 | ☐ |
| 5.2.3 | Disconnect | `[BLE] Disconnected` → advertising restarts | ☐ |

### 5.3 Service Discovery

Using nRF Connect, verify all 5 services after connection:

| Service | UUID | Pass |
|---------|------|------|
| Auth | 0x1523 | ☐ |
| Sensor | 0x1525 | ☐ |
| Flash | 0x1528 | ☐ |
| Haptic | 0x152D | ☐ |
| Battery (SIG) | 0x180F | ☐ |

### 5.4 Authentication

| # | Action | Expected RTT | BLE state | Pass |
|---|--------|-------------|-----------|------|
| 5.4.1 | Connect; write `444553513031` (hex for "DUSQ01") to Auth char 0x1524 | `[BLE] Auth OK` | → SYS_AUTHENTICATED | ☐ |
| 5.4.2 | Connect; write wrong PIN (e.g. `000000`) | `[BLE] Auth FAIL` | Remains SYS_CONNECTED | ☐ |
| 5.4.3 | Connect; do not write PIN; wait 30 s | `[BLE] Auth timeout` | → SYS_SLOW_ADV | ☐ |

---

## 6. Sensors

### 6.1 Temperature (SAADC Ch0 — AIN5, P0.29)

| # | Action | Expected RTT | Pass |
|---|--------|-------------|------|
| 6.1.1 | Normal temperature (~25 °C) | `temp=25` ± 5 in sensor record | ☐ |
| 6.1.2 | Remove/disconnect AIN5 pin | `temp=127` (error marker logged) | ☐ |

### 6.2 Battery Voltage (SAADC Ch1 — AIN7, P0.31)

| # | Action | Expected | Pass |
|---|--------|---------|------|
| 6.2.1 | Apply known voltage (e.g. 1.800 V) to divider pin → 3.600 V actual | Battery % ≈ 33% (`(3600-3300)/(4200-3300)`) | ☐ |
| 6.2.2 | Apply 2.100 V → 4.200 V actual | Battery % = 100% | ☐ |
| 6.2.3 | Apply 1.650 V → 3.300 V actual | Battery % = 0% | ☐ |

### 6.3 Ambient Light (APDS-9306 via TWI0)

| # | Action | Expected RTT | Pass |
|---|--------|-------------|------|
| 6.3.1 | Sensor in normal indoor light | `lux=` non-zero, non-0xFFFF value | ☐ |
| 6.3.2 | Cover sensor | `lux=` near 0 | ☐ |
| 6.3.3 | Disconnect I2C sensor | `[SENS] TWI init failed` or `lux=0xFFFF` error marker | ☐ |

### 6.4 Microphone / PDM (P0.07 CLK, P0.08 DIN)

| # | Action | Expected RTT | Pass |
|---|--------|-------------|------|
| 6.4.1 | Quiet environment at t=55s into cycle | `db=` low value (< 30) | ☐ |
| 6.4.2 | Speak loudly near mic at t=55s | `db=` higher value (> 60) | ☐ |
| 6.4.3 | `[SENS] PDM ready` logged | EVT_MIC_DONE posted before 60s tick | ☐ |

### 6.5 Sensor Cycle Timing

| # | Action | Expected | Pass |
|---|--------|---------|------|
| 6.5.1 | Wait 60 s after boot | RTT shows complete sensor record at exactly 60 s | ☐ |
| 6.5.2 | Wait 5 cycles (5 min) | 5 records logged, timestamps increment by 60 each | ☐ |

---

## 7. BLE Sensor Notifications (authenticated connection)

| # | Action | Expected in nRF Connect | Pass |
|---|--------|------------------------|------|
| 7.1 | Subscribe to Lux char (0x1526) | Notification received every 60 s | ☐ |
| 7.2 | Subscribe to dB char (0x1527) | Notification received every 60 s | ☐ |
| 7.3 | Subscribe to Status char (0x1530) | 10-byte notification on state change | ☐ |
| 7.4 | Read Battery Level (0x2A19) | Value 0–100 matching computed % | ☐ |
| 7.5 | Hall toggle while connected | Status char notified with updated `boost_active` / `hall_state` bytes | ☐ |

---

## 8. Time Synchronisation

| # | Action | Expected RTT | Pass |
|---|--------|-------------|------|
| 8.1 | Authenticate, write 4-byte Unix epoch (e.g. `0x67DA4100` LE for approx 2025-03-19) to TimeSync char 0x152E | `[BLE] TimeSync epoch=1742585088` | ☐ |
| 8.2 | Check next sensor record | Timestamp uses synced epoch, not boot-relative counter | ☐ |

---

## 9. Flash Storage

### 9.1 Write & Persistence

| # | Action | Expected | Pass |
|---|--------|---------|------|
| 9.1.1 | Let 5 sensor cycles complete | RTT: `[FLASH] write_idx=5` | ☐ |
| 9.1.2 | Press reset | On reboot: `[FLASH] Init: write_idx=5 meta_slot=N` (write_idx recovered) | ☐ |
| 9.1.3 | Let enough cycles fill one page (512 records) | Next write erases page, continues | ☐ |

### 9.2 Bulk BLE Transfer

| # | Action | Expected | Pass |
|---|--------|---------|------|
| 9.2.1 | Authenticate; read Count char (0x1529) | Returns unsynced record count as u32 LE | ☐ |
| 9.2.2 | Enable notifications on Record char (0x152B); write `01` to Transfer char (0x152A) | RTT: `[FLASH] Transfer start: N records` | ☐ |
| 9.2.3 | Observe nRF Connect notifications | Multiple notifications received, each containing 8-byte records | ☐ |
| 9.2.4 | Transfer completes | RTT: `[FLASH] Transfer done`; Count char reads 0 | ☐ |
| 9.2.5 | Reset; check Count char again | Returns 0 (sync_idx persisted in metadata) | ☐ |

### 9.3 Circular Buffer Wrap

| # | Action | Expected | Pass |
|---|--------|---------|------|
| 9.3.1 | Fill 4096 records (shorten sensor period for test, or use debugger to advance write_idx) | write_idx wraps to 0; oldest unsynced records overwritten | ☐ |
| 9.3.2 | Confirm no hard fault | Firmware continues operating | ☐ |

---

## 10. Haptic Motor (PWM0 — P0.13)

| # | Action | Expected | Pass |
|---|--------|---------|------|
| 10.1 | Authenticate; write `50` (u8) to Intensity char (0x1531) | Intensity stored = 50% | ☐ |
| 10.2 | Write `0A 00 00 00` (10 s LE u32) to Timer char (0x1532) | Timer duration = 10 s stored | ☐ |
| 10.3 | Write `01` to Haptic Control char (0x152E) | Logic analyser on P0.13: 10 kHz PWM at 50% duty cycle | ☐ |
| 10.4 | Wait 10 s | PWM stops; Haptic Status char (0x152F) notifies `00` (idle) | ☐ |
| 10.5 | Write `00` to Haptic Control during active motor | PWM stops immediately | ☐ |
| 10.6 | Write Haptic Control while **not** authenticated | RTT: `[BLE] Write rejected — not authenticated`; motor unchanged | ☐ |

**Logic analyser verification:**
- Frequency: 10.0 kHz ± 1%
- Duty cycle: intensity_pct% ± 1%

---

## 11. Error / Fault Handling

| # | Action | Expected | Pass |
|---|--------|---------|------|
| 11.1 | Trigger `APP_ERROR_CHECK` failure via debugger (write bad value to NRF_ERROR register) | Red LED on; BOOST_EN goes LOW; RTT: `[ERROR] fault handler`; WDT resets in ≤5 s | ☐ |
| 11.2 | After WDT reset from error | Normal boot sequence resumes | ☐ |

---

## 12. State Machine

Full transition table — verify each via RTT log and multimeter:

| Current State | Event | Expected Next State | RTT keyword | Pass |
|---------------|-------|---------------------|-------------|------|
| SYS_SLOW_ADV | BLE connect | SYS_CONNECTED | `[SM] Connected` | ☐ |
| SYS_CONNECTED | Auth OK | SYS_AUTHENTICATED | `[SM] Authenticated` | ☐ |
| SYS_CONNECTED | Auth timeout | SYS_SLOW_ADV | `[SM] Auth timeout` | ☐ |
| SYS_AUTHENTICATED | Write Transfer char | SYS_FLASH_TRANSFER | `[SM] Flash transfer` | ☐ |
| SYS_FLASH_TRANSFER | Transfer done | SYS_AUTHENTICATED | `[SM] Transfer done` | ☐ |
| Any | Disconnect | SYS_SLOW_ADV | `[SM] Disconnected` | ☐ |
| SYS_CONNECTED | Hall change | (same, records event) | `[IO] Hall changed` | ☐ |
| SYS_AUTHENTICATED | Boost timeout | BOOST_EN LOW | `[SM] Boost off` | ☐ |

---

## 13. End-to-End Integration

Full system test sequence:

1. [ ] Flash firmware fresh with `--chiperase`
2. [ ] Confirm RTT boot log, state = SYS_SLOW_ADV
3. [ ] Apply hall magnet → BOOST_EN HIGH, green LED flashes, fast adv
4. [ ] Connect nRF Connect → MTU 185 confirmed
5. [ ] Write correct PIN → SYS_AUTHENTICATED
6. [ ] Write Unix epoch to TimeSync char
7. [ ] Subscribe to Lux, dB, Status chars
8. [ ] Wait 60 s → sensor notification received on all subscribed chars
9. [ ] Start haptic motor at 75% intensity, 5 s → confirmed with logic analyser → auto-stops
10. [ ] Disconnect → SYS_SLOW_ADV, advertising restarts
11. [ ] Reset → RTT shows recovered write_idx from flash
12. [ ] Reconnect, authenticate, transfer all records → Count reads 0 post-transfer
13. [ ] Idle 5 min → WDT not triggered, RTT still flowing
14. [ ] Measure average current in SYS_SLOW_ADV: target < 10 µA (radio RX) between adv events

---

## 14. Memory Budget Verification

After each significant code change, confirm with `arm-none-eabi-size _build/nrf52810_xxaa.elf`:

| Region | Budget | Limit address |
|--------|--------|---------------|
| `.text` (flash code) | ≤ 57344 B (56 KB) | Must not exceed 0x26FFF |
| `.data` + `.bss` (RAM) | ≤ 17696 B (17.3 KB) | ORIGIN 0x20001ae0, len 0x4520 |
| Metadata page 39 | Reserved — code must not reach 0x27000 | Enforced by linker assertion |

Confirm linker assertion present in `linker/nrf52810_app.ld`:
```
ASSERT(. <= 0x27000, "Code overflow into metadata flash page!")
```

---

## Pass/Fail Summary

| Section | Result |
|---------|--------|
| 1. Build & Flash | ☐ | ===done
| 2. Boot & Init | ☐ | ===done
| 3. Watchdog | ☐ | ===done
| 4. GPIO / IO | ☐ | ===dpme
| 5. BLE Stack | ☐ | ===done
| 6. Sensors | ☐ |  ===printing
| 7. BLE Notifications | ☐ |
| 8. Time Sync | ☐ |
| 9. Flash Storage | ☐ |
| 10. Haptic Motor | ☐ |
| 11. Fault Handling | ☐ |
| 12. State Machine | ☐ |
| 13. Integration | ☐ |
| 14. Memory Budget | ☐ |

**Overall: PASS / FAIL**

---

*Firmware version: charger_dev branch — build date recorded in RTT boot message.*
