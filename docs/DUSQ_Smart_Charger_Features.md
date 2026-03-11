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
| 5 | Sound Level | PDM Microphone | PDM (P0.07/P0.08) | Every 60s |
| 6 | Temperature | MCP9700 | ADC (AIN5, P0.29) | Every 60s |
| 7 | Battery Voltage | Voltage divider (x2) | ADC (AIN7, P0.31) | Every 60s |

### 1.3 Data Logging

| # | Feature | Description |
|---|---------|-------------|
| 8 | Flash Storage | Circular buffer, 2040 records in internal flash (10 pages) |
| 9 | Record Format | 20 bytes: temperature (float) + lux (float) + dB (float) + sequence number (uint32) + timestamp (uint32) |
| 10 | Bulk Download | Phone triggers transfer of all stored records via BLE notifications |
| 11 | Time Sync | Phone sends Unix epoch timestamp for accurate record timestamps |

### 1.4 Actuation

| # | Feature | Description |
|---|---------|-------------|
| 12 | Vibration Motor | PWM-driven motor on P0.13, 50% duty cycle, 5-second bursts |
| 13 | Vibrator Timer | Phone sets countdown in seconds, vibrates when expired, repeats until stopped |

### 1.5 Physical Triggers

| # | Feature | Description |
|---|---------|-------------|
| 14 | Hall Sensor | Magnet proximity on P0.28 triggers battery LED + fast BLE advertising |
| 15 | USB Detection | Cable plug-in on P0.30 triggers battery LED + fast BLE advertising |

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

#### Board LEDs (BSP)

| LED | Condition | Behavior |
|-----|-----------|----------|
| LED 1 | BLE Advertising | Blinking |
| LED 3 | BLE Connected | Solid ON |
| LED 4 | LBS LED service | Toggled by phone |

### 2.3 Vibration Feedback

| Event | Motor Behavior |
|-------|----------------|
| Countdown expires | 5-second vibration at 50% intensity |
| Timer mode active | Repeats: countdown → vibrate → countdown → vibrate |
| Phone sends 0 | Motor stops immediately |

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
| **Auth Service** | 0x1523 | Auth Char (0x1524) | Write PIN to authenticate |
| **Sensor Service** | 0x1525 | Lux Char (0x1526) | Read/Subscribe for live lux value |
| | | dB Char (0x1527) | Read/Subscribe for live sound level |
| **Flash Data Service** | 0x1528 | Count Char (0x1529) | Read total stored record count |
| | | Transfer Char (0x152A) | Write to trigger bulk download |
| | | Record Char (0x152B) | Subscribe to receive records |
| | | TimeSync Char (0x152C) | Write Unix timestamp for sync |
| **Vibrator Service** | 0x152D | Command Char (0x152E) | Write seconds (0 = stop) |
| | | Status Char (0x152F) | Read/Subscribe vibrator state |
| **LED Button Service** | SDK LBS | LED Char | Write to toggle board LED |
| | | Button Char | Subscribe for button press |

---

## 3. Pin Assignment

| Pin | Function | Direction | Notes |
|-----|----------|-----------|-------|
| P0.07 | PDM_CLK | Output | Microphone clock |
| P0.08 | PDM_DIN | Input | Microphone data |
| P0.13 | VIBRATOR | Output (PWM) | Motor, 1MHz base, 0-100% duty |
| P0.15 | VBAT_EN | Output | Battery divider gate (active LOW) |
| P0.20 | Power Control | Output | Driven LOW at boot |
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
            (0xD000)                         Linker ORIGIN = 0x19000
                                             ┌─ Current usage ──────────────┐
                                             │ .text + .rodata = 40,348 B   │
                                             │ .data (init)    =    480 B   │
                                             │ Total used      = 40,828 B   │
                                             │ Free            = 12,340 B   │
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

### 4.3 Sensor Record Format (20 bytes)

```
Offset   Size      Type       Field
──────────────────────────────────────
0        4 bytes   float      Temperature (°C)
4        4 bytes   float      Lux (ambient light)
8        4 bytes   float      dB (sound level)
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
                                             │ .data (globals) =    480 B   │
                                             │ .bss  (zeroed)  =  3,816 B   │
                                             │ Stack           =  8,192 B   │
                                             │ Total used      = ~12,488 B  │
                                             │ Free            = ~3,896 B   │
                                             └──────────────────────────────┘
────────────────────────────────────────────────────────────────────
0x20006000     ---      End of RAM (24 KB)
────────────────────────────────────────────────────────────────────
```

### 4.5 Usage Summary

| Resource | Total | SoftDevice | Application | Sensor Data | Free |
|----------|-------|------------|-------------|-------------|------|
| Flash | 192 KB | 100 KB (52%) | ~40 KB (21%) | 40 KB (21%) | ~12 KB (6%) |
| RAM | 24 KB | 8 KB (33%) | ~12 KB (51%) | — | ~4 KB (16%) |

> **Note:** The linker script currently allows application code up to 0x30000 (92 KB), but sensor data starts at 0x26000. If the application grows beyond 52 KB, it will silently overwrite sensor data. Recommend changing linker LENGTH to 0xD000 for safety.

---

*Document generated from firmware source analysis (main.c, linker script, build output)*
