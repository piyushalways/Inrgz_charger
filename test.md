# PCB Validation Test Checklist

Board: nRF52810 MS50SFB (InnerGize Charger)

## BLE Characteristics Reference

| UUID   | Type  | Function |
|--------|-------|----------|
| 0x1235 | Write | LED control (0x11/0x10=Red, 0x21/0x20=Green, 0x31/0x30=Blue) |
| 0x1236 | Notify| Temperature (int8, C) |
| 0x1237 | Notify| Light (uint16, lux/2) |
| 0x1238 | Notify| Sound (uint8, raw dB) |
| 0x1240 | Write | Haptic motor (0x01=ON, 0x00=OFF) |

## LED Event Indicators

| Event | LED | Duration | Meaning |
|-------|-----|----------|---------|
| Hall magnet change | Green (P0.22) | 3 seconds | Magnet placed or removed |
| VBUS plug/unplug | Blue (P0.23) | 3 seconds | USB cable connected or disconnected |

## Automatic Outputs (no BLE needed)

| Event | Output | State |
|-------|--------|-------|
| Magnet detected (P0.28 LOW) | Boost EN (P0.11) | HIGH — IP2501 boost enabled |
| Magnet removed (P0.28 HIGH) | Boost EN (P0.11) | LOW — IP2501 boost disabled |

## Test Checklist

| # | Test | How to Test | Expected Result | Pass |
|---|------|-------------|-----------------|------|
| 1 | BLE advertising | Scan with nRF Connect app | "Nordic_sensorGet" visible | [ ] |
| 2 | BLE connect | Tap connect in nRF Connect | Connection established, services listed | [ ] |
| 3 | Red LED ON | Write 0x11 to UUID 0x1235 | P0.24 LED lights Red | [ ] |
| 4 | Red LED OFF | Write 0x10 to UUID 0x1235 | Red LED turns off | [ ] |
| 5 | Green LED ON | Write 0x21 to UUID 0x1235 | P0.22 LED lights Green | [ ] |
| 6 | Green LED OFF | Write 0x20 to UUID 0x1235 | Green LED turns off | [ ] |
| 7 | Blue LED ON | Write 0x31 to UUID 0x1235 | P0.23 LED lights Blue | [ ] |
| 8 | Blue LED OFF | Write 0x30 to UUID 0x1235 | Blue LED turns off | [ ] |
| 9 | Temperature | Subscribe to UUID 0x1236 notify | Room temp (~22-28 C), updates every 3s | [ ] |
| 10 | Light sensor | Subscribe to UUID 0x1237 notify | Lux value changes when covering/exposing sensor | [ ] |
| 11 | Microphone | Subscribe to UUID 0x1238 notify | dB rises when clapping/talking, ~30-40 dB quiet room | [ ] |
| 12 | Hall magnet ON | Place magnet near DRV5032 | Red LED OFF + Green blinks 3s, RTT log: "Hall: magnet DETECTED" | [ ] |
| 13 | Hall magnet OFF | Remove magnet | Red LED ON + Green blinks 3s, RTT log: "Hall: magnet REMOVED" | [ ] |
| 14 | Haptic motor ON | Write 0x01 to UUID 0x1240 | Motor vibrates at full intensity | [ ] |
| 15 | Haptic motor OFF | Write 0x00 to UUID 0x1240 | Motor stops | [ ] |
| 16 | USB plug-in | Plug USB-C cable | Blue LED blinks 3s, RTT log: "VBUS: CONNECTED" (immediate, interrupt-driven) | [ ] |
| 17 | USB unplug | Remove USB-C cable | Blue LED blinks 3s, RTT log: "VBUS: DISCONNECTED" (immediate) | [ ] |
| 18 | Battery voltage | Check RTT log with battery connected | RTT log shows VBAT in sensor line "B:xxxx mV" (expect 3000-4200 mV) | [ ] |
| 21 | Boost EN ON | Place magnet near DRV5032 | P0.11 goes HIGH (measure with multimeter) | [ ] |
| 22 | Boost EN OFF | Remove magnet | P0.11 goes LOW | [ ] |
| 19 | BLE disconnect | Disconnect from app | Device re-advertises, LEDs turn off | [ ] |
| 20 | RTT log | Connect J-Link RTT Viewer | Boot log + sensor readings visible | [ ] |

## Pin Map (for probing with multimeter/scope)

| Pin  | Function | Signal | Active |
|------|----------|--------|--------|
| P0.06 | PDM SELECT | LOW = right channel | Low |
| P0.07 | PDM CLK | 1.032 MHz clock | Toggle |
| P0.08 | PDM DATA | Mic data | Toggle |
| P0.09 | BUZ_PWM | Buzzer (not used in FW) | - |
| P0.11 | Boost_EN | IP2501 boost enable | High=ON (follows magnet) |
| P0.13 | VIB_PWM | Haptic motor NPN drive | High=ON |
| P0.15 | VBATPROBE_EN | Battery divider enable | Low=ON (toggled per read) |
| P0.20 | VBUSPROBE_EN | USB sense circuit power | High=always ON |
| P0.22 | LED Green | Active-low, H0S1 drive | Low=ON |
| P0.23 | LED Blue | Active-low, H0S1 drive | Low=ON |
| P0.24 | LED Red | Active-low, H0S1 drive | Low=ON |
| P0.26 | I2C SDA | APDS-9306 data | - |
| P0.27 | I2C SCL | APDS-9306 clock | - |
| P0.28 | Hall sensor | DRV5032 output (push-pull) | Low=magnet |
| P0.29 | Temp sensor | MCP9700T analog output | ~750mV@25C |
| P0.30 | VBUS_DETECT | USB present detect (digital) | High=USB present |
| P0.31 | VBATPROBE | Battery voltage via divider (AIN7) | Analog |

## Not Implemented (hardware present, no firmware)

| Feature | Pin | Reason |
|---------|-----|--------|
| Buzzer | P0.09 | Not needed |
