# Flash Operation — Detailed Flow

## Memory Layout

```
0x00000 ┌──────────────────────────┐
        │  SoftDevice S112         │  100 KB (read-only)
0x19000 ├──────────────────────────┤
        │  Application code        │  48 KB (~35 KB used)
0x25000 ├──────────────────────────┤
        │  Page 37 — Metadata      │  4 KB (1024 × 4-byte words)
0x26000 ├──────────────────────────┤
        │  Page 38 — slots 0–511   │  4 KB
0x27000 │  Page 39 — slots 512–1023│  4 KB
0x28000 │  Page 40 — slots 1024–1535│ 4 KB
0x29000 │  Page 41 — slots 1536–2047│ 4 KB
0x2A000 │  Page 42 — slots 2048–2559│ 4 KB
0x2B000 │  Page 43 — slots 2560–3071│ 4 KB
0x2C000 │  Page 44 — slots 3072–3583│ 4 KB
0x2D000 │  Page 45 — slots 3584–4095│ 4 KB
0x2E000 │  Page 46 — slots 4096–4607│ 4 KB
0x2F000 │  Page 47 — slots 4608–5119│ 4 KB
0x30000 └──────────────────────────┘  ← end of nRF52810 flash
```

- **Total data slots:** 5120 (10 pages × 512 slots)
- **Record size:** 8 bytes
- **Total data capacity:** 40 KB
- **At 1 record/minute:** fills in ~85 hours (~3.6 days)

---

## Metadata Page (Page 39 — 0x27000)

### Format

Each metadata entry is a **4-byte word** packing both pointers:

```
Bits 31–16:  write_idx  (0–4095, next slot to write)
Bits 15–0:   sync_idx   (0–4095, last slot sent to phone)
```

Example: `write_idx=107, sync_idx=80` → packed as `0x006B0050`

### How metadata fills up

Page 39 holds 1024 words. Metadata is saved after **every flash write** (every 60 seconds):

```
Address   Slot  Value       Meaning
0x27000   0     0x006B0050  write=107, sync=80
0x27004   1     0x006C0050  write=108, sync=80
0x27008   2     0x006D0050  write=109, sync=80
0x2700C   3     0xFFFFFFFF  ← blank (next write goes here)
...
0x27FFC   1023  0xFFFFFFFF  ← blank
```

- **1024 entries** at 1 per minute = **~17 hours** before the page fills
- When full → page is erased (all 0xFF) → starts from slot 0 again
- Flash endurance: ~1.4 erases/day × 10,000 cycle limit = **~19 years**

### After a phone sync

```
0x27000   0     0x006B0050  write=107, sync=80
0x27004   1     0x006B006B  write=107, sync=107  ← phone downloaded everything
0x27008   2     0xFFFFFFFF  ← blank
```

---

## Boot Recovery

On power-on, the firmware must figure out where it was:

### Step 1: meta_scan()

Walk page 39 from slot 0 forward. Each non-blank word updates `write_idx` and `sync_idx`. Stop at the first blank word (`0xFFFFFFFF`). The last non-blank entry is the most recent state.

```
Read slot 0: 0x006B0050 → write=107, sync=80
Read slot 1: 0x006C0050 → write=108, sync=80
Read slot 2: 0xFFFFFFFF → BLANK. Stop.
→ Recovered: write=108, sync=80
```

### Step 2: Bounds validation

If either index is >= 4096 (corrupt metadata), reset both to 0 and log a warning.

### Step 3: data_scan()

Starting from the recovered `write_idx`, scan forward through data slots. If any records were written AFTER the last meta_save but before power loss, `data_scan` finds them (they're non-blank) and advances `write_idx`.

```
meta_scan → write=108
data_scan: slot 108 has data? YES → advance
           slot 109 has data? YES → advance
           slot 110 is blank (0xFF)? YES → stop
→ Final write_idx = 110 (2 extra records found)
```

---

## Write Flow (every 60 seconds)

```
flash_write_record(&rec) called from EVT_SENSOR_TICK:

  1. slot = write_idx (e.g., 1024)
  2. addr = 0x28000 + slot × 8

  3. Is this the first slot on a page? (slot % 512 == 0)
     │
     ├── YES → need to erase the page first
     │     │
     │     ├── Is sync_idx on this page?
     │     │     ├── YES → sync_idx jumps to next page start
     │     │     │         Log WARNING: "old records lost (buffer full)"
     │     │     └── NO → safe, no data loss
     │     │
     │     └── nrf_fstorage_erase (async, wait for completion)
     │         If erase fails → log error, skip this write, return
     │
     └── NO → skip erase

  4. nrf_fstorage_write(addr, 8 bytes) — async, queued to SoftDevice
     If write fails → log error, don't advance write_idx, return

  5. write_idx = (slot + 1) % 4096

  6. flash_wait() — block until SD commits the write (~1–3 iterations)
     Timeout after 1000 iterations to prevent hang

  7. meta_save() — pack write_idx + sync_idx into 4-byte word
     Write to page 39 via NVMC (~85µs, synchronous)
```

---

## Page Erase — Buffer Wrap Scenario

When `write_idx` wraps all the way around (after 4096 records) and hits a page with unsynced data:

```
BEFORE (buffer full, sync on page 42):
  write=1024, sync=1100
  Page 42 has slots 1024–1535
  sync is at 1100 (on this page — 436 unsynced records here)

DECISION: Must erase to continue writing. Force erase. Lose old data.

ACTION:
  sync jumps from 1100 → 1536 (start of page 43)
  Erase page 42
  Write new record to slot 1024

AFTER:
  write=1025, sync=1536
  436 old records permanently lost
  Phone can detect the gap via timestamp jumps
```

---

## BLE Transfer Flow

```
Phone writes 0x01 to Record char (0x152D):

  1. flash_start_transfer()
     → g_tx_read_idx = sync_idx
     → g_tx_active = true

  2. flash_send_next() — kicks first batch immediately

  3. Pack up to 22 records into tx_buf (176 bytes max):
     For each record:
       Read 8 bytes from flash address
       If blank (0xFF × 8) → SKIP with warning (power-loss gap)
       Else → append to tx_buf

  4. ble_svc_flash_notify_record(tx_buf, tx_len)
     → BLE notification sent to phone

  5. Phone ACKs → BLE_GATTS_EVT_HVN_TX_COMPLETE
     → EVT_FLASH_TX event → flash_send_next() again

  6. Repeat until remaining == 0

  7. Transfer complete:
     → sync_idx = write_idx
     → meta_save() — persist new sync position
     → app_on_flash_transfer_done()

Transfer time (full buffer):
  4096 records / 22 per packet = 187 notifications
  At 100ms connection interval = ~19 seconds
  At 200ms connection interval = ~37 seconds
```

---

## Error Handling Summary

| Scenario | What happens | Recovery |
|----------|-------------|----------|
| fstorage write fails | Log error, skip record, don't advance write_idx | Retry at same slot next tick (60s) |
| fstorage erase fails | Log error, skip entire write | Retry next time slot hits page boundary |
| flash_wait timeout (1000 iter) | Log error, return false | Write may be lost, device keeps running |
| Metadata corrupted on boot | Bounds check fails | Reset write=0, sync=0, data_scan from scratch |
| Blank slot during transfer | Skip with warning log | Phone receives only valid records |
| Buffer full (wrap) | Force erase, sync jumps forward | Old unsynced records lost, logged as warning |
| Power loss mid-write | Data not committed, slot stays blank | data_scan catches up, blank skipped on transfer |

---

## Flash Wear Analysis

| Component | Writes | Erases | Endurance |
|-----------|--------|--------|-----------|
| Meta page (37) | 1 per minute | 1 per ~17 hours | ~19 years |
| Data page (38–47) | 512 per page fill | 1 per ~8.5 hours per page | ~19 years |

nRF52810 flash endurance: 10,000 erase cycles per page. All well within limits.
10 data pages × 512 records = 5120 records. Full cycle = ~85 hours (3.6 days).
