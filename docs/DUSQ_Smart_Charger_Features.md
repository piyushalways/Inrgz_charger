# DUSQ Smart Charger — Feature & Interface Document

**Device:** DUSQ Smart Charger
**MCU:** nRF52810 (pca10040e)
**BLE Stack:** S112 SoftDevice (Peripheral only)
**Firmware Base:** ble_app_blinky (nRF5 SDK 17.x)

---

## 1. Feature List

### 1.1 Connectivity

| # | Feature | Description |
|---|---------|-------------|
| 1 | BLE Peripheral | Bluetooth Low Energy using S112 SoftDevice, advertises as "DUSQ_CHARGER" |
| 2 | PIN Authentication | 6-digit PIN ("000000") required within 30s of connection, auto-disconnect on failure |
| 3 | Smart Advertising | Slow mode (2s interval) by default, fast mode (40ms) on physical trigger, auto-reverts after 10s |

### 1.2 Sensing

| # | Feature | Sensor | Interface | Read Interval |
|---|---------|--------|-----------|---------------|
| 4 | Ambient Light | APDS-9306 | I2C (P0.26/P0.27) | Every 60s |
| 5 | Sound Level | PDM Microphone (on-demand) | PDM (P0.07/P0.08) | Every 60s (300ms burst) |
| 6 | Temperature | MCP9700 | ADC (AIN5, P0.29) | Every 60s |
| 7 | Battery Voltage | Voltage divider (x2) | ADC (AIN7, P0.31) | Every 60s |

### 1.3 Data Logging

| # | Feature | Description |
|---|---------|-------------|
| 8 | Flash Storage | Circular buffer, 2040 records in internal flash (10 pages), non-blocking writes |
| 9 | Record Format | 20 bytes: temp_x10 (int32) + lux_x100 (int32) + dB (int32) + seq_num (uint32) + timestamp (uint32) |
| 10 | Bulk Download | Phone triggers batched transfer — multiple records per BLE notification (MTU-dependent) |
| 11 | Time Sync | Phone sends Unix epoch timestamp for accurate record timestamps |

### 1.4 Actuation

| # | Feature | Description |
|---|---------|-------------|
| 12 | Vibration Motor | PWM-driven motor on P0.13, variable intensity (0–100%), 5-second bursts |
| 13 | Vibrator Timer | Phone sets countdown in seconds, vibrates when expired, repeats until stopped |
| 14 | Battery Level | Standard BLE Battery Service (BAS), reports 0–100% mapped from 3.0–4.2V |

### 1.5 Physical Triggers

| # | Feature | Description |
|---|---------|-------------|
| 15 | Hall Sensor | Magnet proximity on P0.28 triggers battery LED + fast BLE advertising |
| 16 | USB Detection | Cable plug-in on P0.30 triggers battery LED + fast BLE advertising |

---

## 2. User Interface

### 2.1 Overview

The device has **no screen or physical buttons** (dev board button excluded).
User interaction is through **LEDs**, **vibration motor**, and **phone app via BLE**.

### 2.2 LED Indicators

#### Battery Status LEDs (P0.22 Green, P0.23 Blue, P0.24 Red)

Triggered by hall sensor (magnet) or USB cable. Displays for 5 seconds then auto-off.

| Battery Voltage | LED Color | Meaning |
|-----------------|-----------|---------|
| < 3.3V | Red | Low battery |
| 3.3V – 4.0V | White (R+G+B all ON) | Medium battery |
| >= 4.0V | Green | Full battery |

#### Board LEDs (BSP — dev board only)

| LED | Condition | Behavior |
|-----|-----------|----------|
| LED 1 | BLE Advertising | Blinking |
| LED 3 | BLE Connected | Solid ON |

### 2.3 Vibration Feedback

| Event | Motor Behavior |
|-------|----------------|
| Countdown expires | 5-second vibration at current intensity (0–100%) |
| Timer mode active | Repeats: countdown → vibrate → countdown → vibrate |
| Intensity changed while running | Duty cycle updates live |
| Phone sends Control=0 or Timer=0 | Motor stops immediately |

### 2.4 Phone App Interaction (via BLE)

#### Connection Flow

1. Phone scans for device named **"DUSQ_CHARGER"**
2. Phone connects
3. Phone writes 6-digit PIN to Auth characteristic
4. If correct → full access to all services
5. If wrong or 30s timeout → device disconnects

#### Available BLE Services

| Service | UUID | Characteristics | Operations |
|---------|------|-----------------|------------|
| **Auth Service** | 0x1523 | Auth Char (0x1524) | Write 6-digit PIN to authenticate |
| **Sensor Service** | 0x1525 | Lux Char (0x1526) | Read/Subscribe for live lux value (uint16) |
| | | dB Char (0x1527) | Read/Subscribe for live sound level (uint8) |
| | | Temp Char (0x1530) | Read/Subscribe for temperature (int16, 0.1°C) |
| **Battery Service** | 0x180F (standard) | Battery Level (0x2A19) | Read/Subscribe battery percentage (0–100%) |
| **Flash Data Service** | 0x1528 | Count Char (0x1529) | Read total stored record count |
| | | Transfer Char (0x152A) | Write to trigger batched bulk download |
| | | Record Char (0x152B) | Subscribe to receive records (batched per MTU) |
| | | TimeSync Char (0x152C) | Write Unix timestamp for sync |
| **Vibrator Service** | 0x152D | Control Char (0x152E) | Write 1 byte: 0=stop, 1=start |
| | | Intensity Char (0x1531) | Read/Write duty cycle 0–100% |
| | | Timer Char (0x1532) | Write 4 bytes: countdown seconds (0=disable) |
| | | Status Char (0x152F) | Read/Subscribe vibrator mode |

---

## 3. Pin Assignment

| Pin | Function | Direction | Notes |
|-----|----------|-----------|-------|
| P0.07 | PDM_CLK | Output | Microphone clock |
| P0.08 | PDM_DIN | Input | Microphone data |
| P0.13 | VIBRATOR | Output (PWM) | Motor, 1MHz base, 0-100% duty |
| P0.15 | VBAT_EN | Output | Battery divider gate (active LOW) |
| P0.20 | VBUSPROBE_EN | Output | Driven LOW at boot (enables USB voltage divider) |
| P0.22 | LED_GREEN | Output | Battery indicator (active LOW) |
| P0.23 | LED_BLUE | Output | Battery indicator (active LOW) |
| P0.24 | LED_RED | Output | Battery indicator (active LOW) |
| P0.26 | TWI_SDA | I/O | I2C data |
| P0.27 | TWI_SCL | Output | I2C clock |
| P0.28 | HALL_SENSOR | Input (pullup) | Magnet detect, GPIOTE interrupt |
| P0.29 | TEMP_SENSOR | Analog (AIN5) | MCP9700 temperature |
| P0.30 | USB_DETECT | Input (no pull) | USB cable presence, GPIOTE interrupt |
| P0.31 | BATT_VOLTAGE | Analog (AIN7) | Battery via voltage divider (x2) |

---

## 4. Memory Layout

### 4.1 MCU Specifications (nRF52810-QFAA)

| Parameter | Value |
|-----------|-------|
| CPU | ARM Cortex-M4 (no FPU) |
| Flash | 192 KB (0x00000 – 0x2FFFF) |
| RAM | 24 KB (0x20000000 – 0x20005FFF) |
| Flash page size | 4 KB (4096 bytes) |
| Total flash pages | 48 |

### 4.2 Flash Memory Map

```
Address     Size     Region                  Description
────────────────────────────────────────────────────────────────────
0x00000     4 KB     MBR                     Master Boot Record (Nordic, read-only)
0x01000     96 KB    SoftDevice S112         BLE stack (Nordic, flashed separately)
            (0x18000)                        Handles radio, BLE protocol, crypto
────────────────────────────────────────────────────────────────────
0x19000     52 KB    Application Code        Firmware .text + .rodata + .data init
            (0xD000)                         Linker ORIGIN = 0x19000, LENGTH = 0xD000
                                             ┌─ Current usage ──────────────┐
                                             │ .text + .rodata = 37,860 B   │
                                             │ .data (init)    =    472 B   │
                                             │ Total used      = 38,332 B   │
                                             │ Free            = 14,836 B   │
                                             └──────────────────────────────┘
────────────────────────────────────────────────────────────────────
0x26000     4 KB     Sensor Data Page 0      204 records (slots 0–203)
0x27000     4 KB     Sensor Data Page 1      204 records (slots 204–407)
0x28000     4 KB     Sensor Data Page 2      204 records (slots 408–611)
0x29000     4 KB     Sensor Data Page 3      204 records (slots 612–815)
0x2A000     4 KB     Sensor Data Page 4      204 records (slots 816–1019)
0x2B000     4 KB     Sensor Data Page 5      204 records (slots 1020–1223)
0x2C000     4 KB     Sensor Data Page 6      204 records (slots 1224–1427)
0x2D000     4 KB     Sensor Data Page 7      204 records (slots 1428–1631)
0x2E000     4 KB     Sensor Data Page 8      204 records (slots 1632–1835)
0x2F000     4 KB     Sensor Data Page 9      204 records (slots 1836–2039)
────────────────────────────────────────────────────────────────────
0x30000     ---      End of Flash (192 KB)
────────────────────────────────────────────────────────────────────

Sensor storage total: 10 pages × 4 KB = 40 KB
Capacity: 2040 records (circular buffer, overwrites oldest)
Wasted per page: 16 bytes (4096 - 204×20 = 16)
```

### 4.3 Sensor Record Format (20 bytes, all integers)

```
Offset   Size      Type       Field
──────────────────────────────────────
0        4 bytes   int32_t    Temperature (0.1°C units, e.g. 253 = 25.3°C)
4        4 bytes   int32_t    Lux (centilux, /100 for lux)
8        4 bytes   int32_t    dB (sound level, integer)
12       4 bytes   uint32_t   Sequence number (auto-increment)
16       4 bytes   uint32_t   Timestamp (Unix epoch from phone sync)
──────────────────────────────────────
Total: 20 bytes per record
```

### 4.4 RAM Memory Map

```
Address        Size     Region               Description
────────────────────────────────────────────────────────────────────
0x20000000     8 KB     SoftDevice RAM       BLE stack working memory
               (0x2000)                      Connection buffers, ATT table, scheduler
────────────────────────────────────────────────────────────────────
0x20002000     16 KB    Application RAM      Linker ORIGIN = 0x20002000
               (0x4000)                      ┌─ Current usage ──────────────┐
                                             │ .data (globals) =    472 B   │
                                             │ .bss  (zeroed)  =  3,816 B   │
                                             │ Stack           =  2,048 B   │
                                             │ Heap            =  2,048 B   │
                                             │ Total used      = ~8,384 B   │
                                             │ Free            = ~7,984 B   │
                                             └──────────────────────────────┘
────────────────────────────────────────────────────────────────────
0x20006000     ---      End of RAM (24 KB)
────────────────────────────────────────────────────────────────────
```

### 4.5 Usage Summary

| Resource | Total | SoftDevice | Application | Sensor Data | Free |
|----------|-------|------------|-------------|-------------|------|
| Flash | 192 KB | 100 KB (52%) | ~37.4 KB (19%) | 40 KB (21%) | ~14.5 KB (8%) |
| RAM | 24 KB | 8 KB (33%) | ~8.4 KB (35%) | — | ~7.6 KB (32%) |

> **Note:** The linker script enforces `LENGTH = 0xD000` (52 KB), preventing application code from overwriting sensor data starting at 0x26000.

---

*Document generated from firmware source analysis (main.c, linker script, build output)*
