# nRF52810 Power Profile Report

## Setup

| Parameter | Value |
|-----------|-------|
| Board | MS50SFB (nRF52810) |
| SoftDevice | S112 v7.2.0 |
| Measurement Tool | Nordic PPK2 |
| Supply Voltage | 3.3V |
| BLE Conn Interval | 100–200 ms |
| Sensor Read Interval | 3 s |

## Profiling Characteristics (Service 0x1234)

Write `0x01` = ON, `0x00` = OFF to each characteristic.

| UUID | Component | Controls |
|------|-----------|----------|
| 0x1239 | LED 1 | GPIO P0.22 |
| 0x123A | LED 2 | GPIO P0.23 |
| 0x123B | LED 3 | GPIO P0.24 |
| 0x123C | Temperature | SAADC (MCP9700T, AIN5) |
| 0x123D | Light | TWI + APDS-9306-065 |
| 0x123E | Microphone | PDM (T3902) |
| 0x123F | All | Master toggle for all above + timer |

## Baseline Measurements

| State | Avg Current (uA) | Peak Current (uA) | Notes |
|-------|------------------|--------------------|-------|
| Advertising (not connected) | | | Before phone connects |
| Connected, all ON (baseline) | | | Normal operation |
| Connected, all OFF (0x123F=0x00) | | | SoftDevice + MCU idle only |

## Individual Component Power Draw

Procedure: Start from all-OFF baseline, enable one component at a time.

| Component | UUID | Avg Current ON (uA) | Delta from Baseline (uA) | Notes |
|-----------|------|---------------------|-------------------------|-------|
| LED 1 | 0x1239 | | | |
| LED 2 | 0x123A | | | |
| LED 3 | 0x123B | | | |
| Temp Sensor (SAADC) | 0x123C | | | Periodic: active only during 3s reads |
| Light Sensor (TWI+APDS) | 0x123D | | | Continuous 100ms measurement |
| Microphone (PDM) | 0x123E | | | Continuous capture at 16kHz |
| Sensor Timer (CPU wakeup) | N/A | | | Measured by enabling timer without sensors |

## Combined Power Summary

| Configuration | Total Current (uA) | Est. Battery Life (mAh/uA) |
|--------------|--------------------|-----------------------------|
| All ON (normal operation) | | |
| BLE only (all peripherals off) | | |
| BLE + sensors (LEDs off) | | |
| Advertising only | | |

### Battery Life Estimation

Battery capacity: ______ mAh

`Battery life (hours) = capacity_mAh * 1000 / avg_current_uA`

| Scenario | Avg Current (uA) | Battery Life (hours) | Battery Life (days) |
|----------|------------------|---------------------|---------------------|
| All ON | | | |
| BLE + sensors only | | | |
| BLE idle only | | | |

## Measurement Procedure

1. Connect PPK2 to board supply in **ampere meter mode** at 3.3V
2. Flash firmware and power on
3. **Advertising power**: Record current before connecting (PPK2 avg over 10s)
4. Connect via **nRF Connect** app to "Nordic_sensorGet"
5. **Baseline (all ON)**: Record average current over 10s
6. **All OFF**: Write `0x00` to char `0x123F`, wait 10s, record average
7. **Individual components**: From all-OFF state, write `0x01` to each char one at a time:
   - 0x1239 (LED1) → record → write 0x00
   - 0x123A (LED2) → record → write 0x00
   - 0x123B (LED3) → record → write 0x00
   - 0x123C (Temp) → record → write 0x00
   - 0x123D (Light) → record → write 0x00
   - 0x123E (Mic) → record → write 0x00
8. Compute delta = (component ON current) - (all OFF baseline)
9. Fill in tables above

## Notes

- Sensor timer is stopped by the "All OFF" command. Individual sensor toggles only disable the peripheral hardware — if timer is running, it still wakes up but skips disabled sensors.
- On BLE disconnect, all peripherals are automatically re-enabled.
- BLE advertising stops automatically when connected and restarts on disconnect.
- PPK2 tip: Use 10s averaging window for stable readings. Use trigger mode to capture sensor read spikes.

