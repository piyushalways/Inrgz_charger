# DUSQ Smart Charger — Stress Test Plan

**Target:** nRF52810 · S112 · nRF5 SDK 17.x
**Tools needed:** J-Link RTT Viewer, nRF Connect, logic analyser, multimeter, Hall magnet, power supply with current measurement, Python/bleak BLE script for automated testing.

---

## ST-1: Flash Circular Buffer Exhaustion

**Goal:** Verify ring buffer wrap, data loss warnings, and metadata integrity under continuous writes.

### ST-1.1 — Full buffer fill

1. Shorten `SENSOR_PERIOD_MS` to 100 ms in `app_config.h` (debug build).
2. Let firmware run until `write_idx` reaches 5120 and wraps to 0.
3. **Verify:**
   - RTT shows `[FLASH] sync jumped to N — old records lost (buffer full)` at each page wrap.
   - `write_idx` correctly wraps at 5120, not at 4096 or any other value.
   - No hard fault, no WDT reset.
   - Flash contents at `0x26000–0x2FFFF` are all valid 8-byte records (no corrupted words).

### ST-1.2 — Wrap × 10 cycles

- Let `write_idx` wrap 10 full times (51,200 writes).
- **Verify:** Firmware still running, metadata page erased and restarted correctly each ~17 hr equivalent cycle.
- Check RTT for any `[FLASH] fstorage error` lines.

### ST-1.3 — Metadata page saturation

- All 1024 metadata slots consumed → page erase → restart from slot 0.
- **Verify:** `meta_slot` resets to 0, `write_idx` and `sync_idx` are not corrupted after the page erase.

### ST-1.4 — Power loss mid-write

1. At `write_idx = 511` (last slot of page 38), trigger power cut mid-write using bench PSU.
2. Restore power. Boot.
3. **Verify:** `data_scan()` finds the partially-written or blank slot, `write_idx` advanced past it. No crash. Blank slot skipped during BLE transfer.

---

## ST-2: BLE Connection Hammering

**Goal:** Verify BLE stack stability under rapid connect/disconnect and repeated auth attempts.

### ST-2.1 — Rapid connect/disconnect (100 cycles)

- Script nRF Connect (or use `bleak` on PC) to:
  1. Connect → wait 500 ms → disconnect.
  2. Repeat 100 times without pause.
- **Verify:**
  - Each disconnect → `SYS_SLOW_ADV` within 1 s.
  - RTT shows no `NRF_ERROR_*` codes.
  - No WDT reset triggered.
  - Advertising restarts correctly every time.

### ST-2.2 — Auth timeout hammering (50 cycles)

- Connect, do NOT write PIN, wait 30 s each time × 50 cycles.
- **Verify:** Auth timer fires every time, device disconnects, re-advertises. No state leak into `SYS_AUTHENTICATED`.

### ST-2.3 — Wrong PIN flood

- Connect, write 100 wrong PINs in rapid succession (`0x01 0x02 0x03`, etc.) before the 30 s timeout.
- **Verify:** Each attempt logs `[BLE] Auth FAIL`. Device never transitions to `SYS_AUTHENTICATED`. No buffer overrun.

### ST-2.4 — Concurrent BLE + sensor tick

- Authenticated connection active.
- Let sensor tick fire (`EVT_SENSOR_TICK`) while a flash transfer is in progress.
- **Verify:** Both complete without error. Sensor record is written. Transfer resumes. No BLE disconnect.

### ST-2.5 — MTU stress

- Connect with multiple phones having different MTU sizes (23, 100, 185 bytes).
- Perform flash transfer on each.
- **Verify:** All transfers complete. No payload fragmentation errors.

---

## ST-3: Flash Bulk Transfer Under Load

**Goal:** Verify BLE bulk transfer reliability with a full buffer.

### ST-3.1 — Full 5120-record transfer

1. Fill buffer to 5120 records (ST-1.1 above).
2. Authenticate via BLE, write `0x01` to Record char (0x152D).
3. **Verify:**
   - All 5120 records received on phone side (233 notifications).
   - No notification dropped (verify sequence by timestamp).
   - After transfer: Count char (0x152B) reads `0x0000`.
   - `sync_idx == write_idx` in RTT log.
   - Metadata persisted: reset device, reconnect, Count char still reads 0.

### ST-3.2 — Transfer interrupted mid-way

1. Start transfer of 5120 records.
2. At notification ~100, disconnect the phone.
3. **Verify:** Firmware returns to `SYS_SLOW_ADV`. `sync_idx` NOT updated (transfer did not complete). On next connect + authenticate, Count char still shows remaining records.

### ST-3.3 — Sensor tick fires during transfer

- Full buffer transfer in progress.
- Sensor tick fires mid-transfer (`EVT_SENSOR_TICK`).
- **Verify:** New record written to flash. `write_idx` advances. Transfer continues to drain records up to old `write_idx`. No collision.

---

## ST-4: Hall Sensor & Boost Converter Stress

**Goal:** Verify boost enable/disable logic under rapid lid events and 2-hour timer.

### ST-4.1 — Rapid lid toggle (500 cycles)

- Toggle magnet in/out of hall sensor 500 times over 5 minutes.
- **Verify:**
  - P0.11 (BOOST_EN) tracks lid state correctly every time.
  - `m_boost_off_timer` reset on every close, cancelled on every open.
  - LED flashes on each event.
  - No missed events, no crash, no WDT reset.
  - RTT shows no duplicate `[SM] BOOST ON/OFF` without matching hall event.

### ST-4.2 — Boost 2-hour timer (abbreviated)

1. Shorten `BOOST_OFF_MS` to 10,000 ms (10 s) in debug build.
2. Close lid → verify BOOST_EN HIGH + timer starts.
3. After 10 s → verify BOOST_EN LOW, `[SM] BOOST OFF (2 hr timer)` in RTT.
4. Close lid again → verify timer resets to 10 s (not accumulated).

### ST-4.3 — Lid close during BLE transfer

- Start flash transfer, then close lid mid-transfer.
- **Verify:** Both `EVT_HALL_CHANGE` and `EVT_FLASH_TX` processed. BOOST_EN goes HIGH. Transfer continues. No event dropped.

---

## ST-5: Sensor Cycle Timing Integrity

**Goal:** Confirm sensors fire reliably and on time over an extended period.

### ST-5.1 — Long soak (24 hours, production timing)

- Flash with production `SENSOR_PERIOD_MS = 60000`.
- Leave running 24 hours.
- **Verify:**
  - 1440 records written (1 per minute × 24 hr).
  - Timestamps increment by exactly 60 each record.
  - No WDT resets in RTT.
  - No flash write errors.
  - Metadata page erased and restarted cleanly (fills in ~17 hr).

### ST-5.2 — PDM timing under load

- Run repeated sensor cycles while BLE is connected and flash transfer is active.
- **Verify:** `EVT_MIC_START` fires 55 s into every cycle. `EVT_MIC_DONE` arrives before `EVT_SENSOR_TICK`. No `db=0xFF` (missed PDM) in records.

### ST-5.3 — Sensor error injection

- Disconnect APDS-9306 (I2C SDA line) mid-run.
- **Verify:** `lux=0xFFFF` in subsequent records. No crash. TWI error logged. Temp and dB still recorded correctly.
- Reconnect sensor → `lux` returns to valid values on next cycle.

---

## ST-6: Haptic Motor Stress

**Goal:** Confirm PWM pattern and BLE haptic control stability.

### ST-6.1 — Rapid on/off (100 cycles)

- Write `0x01` (on) / `0x00` (off) to Control char (0x1530) alternately, 100 times with 200 ms gaps.
- **Verify:** Logic analyser on P0.13 — PWM starts and stops on each command. No spurious pulses. No crash.

### ST-6.2 — Full buzz pattern × 50

- Trigger countdown (`0x05 0x00 0x00 0x00` = 5 s) 50 times in sequence.
- **Verify:** Each pattern: 3 buzzes × 2 s ON / 2 s pause. Haptic Status char (0x1533) notifies `0x02` (countdown), then `0x01` (buzzing), then `0x00` (idle). Total = 12 s per pattern.

### ST-6.3 — Haptic + sensor + BLE simultaneously

- Active BLE connection, sensor tick firing every 60 s, haptic motor buzzing.
- **Verify:** All three operate without interfering. No BLE disconnect. No missed sensor tick. PWM uninterrupted.

---

## ST-7: Watchdog Validation

**Goal:** Confirm WDT fires correctly on hang and does not fire during normal sleep.

### ST-7.1 — Normal 48-hour run

- Leave device running 48 hours.
- **Verify:** Zero WDT resets in RTT log over 48 hours.

### ST-7.2 — Forced hang (debugger)

1. Pause execution with J-Link debugger for 6 s (> 5 s WDT timeout).
2. Resume execution.
3. **Verify:** Device resets. RTT shows fresh boot. `[WDT] Timeout! state=N` logged before reset (WDT ISR fires first).

### ST-7.3 — Flash erase blocking

- Trigger a 4 KB flash page erase (21 ms) and confirm WDT is fed before and after.
- **Verify:** No WDT reset during normal flash erase cycles. (WDT pauses during `sd_app_evt_wait()` — confirm erase completes within the 5 s window.)

---

## ST-8: Power & Current

**Goal:** Verify device stays within power budget in each state.

| State | Expected current | Measurement point |
|---|---|---|
| `SYS_SLOW_ADV` idle | < 10 µA avg | PSU ammeter between 2 s adv events |
| `SYS_FAST_ADV` (40 ms) | < 500 µA avg | PSU ammeter |
| `SYS_AUTHENTICATED` + sensor tick | Spike < 5 mA for < 5 ms | Oscilloscope on PSU rail |
| Haptic motor at 100% | < 150 mA | Inline ammeter on motor supply |
| BOOST_EN HIGH (charging) | Depends on load device | Measure at boost output |

### ST-8.1 — Slow-adv current

- Measure current in `SYS_SLOW_ADV` with no sensors firing for 5 minutes.
- **Pass:** Average current < 10 µA (radio off between 2 s intervals).

### ST-8.2 — Sensor tick current spike

- Measure peak current during sensor tick (SAADC + TWI + flash write simultaneously).
- **Pass:** 3.3 V rail does not sag below 3.0 V during spike.

---

## ST-9: Simultaneous Multi-Event Stress

**Goal:** All events firing at once — confirm atomicity of event flag system.

### ST-9.1 — Event flood

Simultaneously trigger:
- Hall toggle (lid change)
- USB toggle
- Sensor tick (via shortened timer)
- Haptic timer expiry
- BLE write (auth or haptic)

**Verify:**
- `g_events` atomic OR collects all bits correctly.
- `state_machine_process()` handles all bits in one pass.
- No event silently dropped.
- No re-entrancy issue (all handlers are in main loop, not ISR).

### ST-9.2 — BLE TX complete flood during flash + sensor

- Flash transfer generating `HVN_TX_COMPLETE` events rapidly.
- Sensor tick fires simultaneously.
- **Verify:** `EVT_FLASH_TX` and `EVT_SENSOR_TICK` both handled in same or consecutive iterations. No event lost.

---

## ST-10: Reset & Recovery

**Goal:** Confirm all state is recovered correctly after unexpected resets.

| Scenario | What to verify |
|---|---|
| Reset during flash write | `data_scan()` finds correct `write_idx`. No duplicate records. |
| Reset during flash erase (mid-page) | Erased page detected as blank. `write_idx` positioned correctly. |
| Reset during BLE transfer (sync_idx not committed) | Count char shows same unsynced count as before. Records re-sent on next transfer. |
| Reset with valid metadata (normal) | `write_idx` and `sync_idx` recovered exactly. No extra `data_scan` advancement. |
| Reset with corrupted metadata (all 0xFF → blank page) | Both indices reset to 0. `[FLASH] metadata corrupted` logged. |
| 10 consecutive WDT resets | Device recovers and boots cleanly each time. |

---

## Pass Criteria Summary

| Test | Pass condition |
|---|---|
| ST-1 | 51,200 flash writes, 0 hard faults, correct wrap at 5120 |
| ST-2 | 100 BLE cycles, 0 state leaks, 0 stack errors |
| ST-3 | 5120-record transfer complete, Count=0 after, persists across reset |
| ST-4 | 500 hall toggles, BOOST_EN tracks state 100%, timer resets correctly |
| ST-5 | 1440 records in 24 hr, all timestamps sequential, 0 WDT resets |
| ST-6 | 50 buzz patterns complete, PWM verified with logic analyser |
| ST-7 | 0 WDT fires in 48 hr normal run; fires within 6 s on forced hang |
| ST-8 | Slow-adv current < 10 µA, rail stable during sensor spike |
| ST-9 | No event dropped under maximum simultaneous event load |
| ST-10 | All 6 reset scenarios recover correctly |

---

## Pass/Fail Log

| Test | Result | Notes |
|---|---|---|
| ST-1.1 Full buffer fill | ☐ | |
| ST-1.2 Wrap × 10 | ☐ | |
| ST-1.3 Metadata saturation | ☐ | |
| ST-1.4 Power loss mid-write | ☐ | |
| ST-2.1 Rapid connect/disconnect | ☐ | |
| ST-2.2 Auth timeout hammering | ☐ | |
| ST-2.3 Wrong PIN flood | ☐ | |
| ST-2.4 Concurrent BLE + sensor | ☐ | |
| ST-2.5 MTU stress | ☐ | |
| ST-3.1 Full 5120-record transfer | ☐ | |
| ST-3.2 Transfer interrupted | ☐ | |
| ST-3.3 Sensor tick during transfer | ☐ | |
| ST-4.1 Rapid lid toggle × 500 | ☐ | |
| ST-4.2 Boost 2-hour timer | ☐ | |
| ST-4.3 Lid close during transfer | ☐ | |
| ST-5.1 24-hour soak | ☐ | |
| ST-5.2 PDM timing under load | ☐ | |
| ST-5.3 Sensor error injection | ☐ | |
| ST-6.1 Haptic rapid on/off × 100 | ☐ | |
| ST-6.2 Buzz pattern × 50 | ☐ | |
| ST-6.3 Haptic + sensor + BLE | ☐ | |
| ST-7.1 48-hour run | ☐ | |
| ST-7.2 Forced hang | ☐ | |
| ST-7.3 Flash erase blocking | ☐ | |
| ST-8.1 Slow-adv current | ☐ | |
| ST-8.2 Sensor tick spike | ☐ | |
| ST-9.1 Event flood | ☐ | |
| ST-9.2 BLE TX + sensor flood | ☐ | |
| ST-10 Reset & recovery (all 6) | ☐ | |

**Overall: PASS / FAIL**

---

*Firmware version: charger_dev branch — build date recorded in RTT boot message.*
