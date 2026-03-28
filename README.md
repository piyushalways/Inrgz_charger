# BLE Sensor Gateway — nRF52810 (PCA10040E / MS50SFB)

BLE peripheral firmware for the nRF52810 SoC using the S112 SoftDevice. Advertises as **"Nordic_sensorGet"** and exposes a custom service for LED control and live sensor readings (temperature, ambient light, microphone dB).

## Hardware

| Function         | Pin   | Peripheral   | Notes                                          |
|------------------|-------|--------------|------------------------------------------------|
| LED Green        | P0.22 | GPIO H0S1    | Active-low, BLE controlled                     |
| LED Blue         | P0.23 | GPIO H0S1    | Active-low, BLE controlled + VBUS event blink  |
| LED Red          | P0.24 | GPIO H0S1    | Active-low, BLE controlled                     |
| UART TX (log)    | P0.03 | UART         | 115200 baud, RTT debug output                  |
| Temp sensor      | P0.29 | SAADC AIN5   | MCP9700T analog output                         |
| I2C SCL          | P0.27 | TWI0         | APDS-9306-065 light sensor                     |
| I2C SDA          | P0.26 | TWI0         | APDS-9306-065 light sensor                     |
| PDM CLK          | P0.07 | PDM          | T3902 microphone clock                         |
| PDM DATA         | P0.08 | PDM          | T3902 microphone data                          |
| PDM SELECT       | P0.06 | GPIO         | Driven LOW for L-channel mono                  |
| Haptic Motor     | P0.13 | PWM (nrfx)   | BLE controlled (0x1240), 100% duty when ON     |
| Hall Sensor      | P0.28 | GPIOTE       | DRV5032, active-low, GPIOTE interrupt both edges |
| VBUS Detect      | P0.30 | GPIOTE       | Digital HIGH = USB present, interrupt both edges |
| VBUS Sense Power | P0.20 | GPIO         | Output HIGH always — powers sense resistor divider |
| VBAT Probe EN    | P0.15 | GPIO         | Toggled LOW/HIGH per SAADC read (PNP switch)   |
| VBAT Probe       | P0.31 | SAADC AIN7   | Battery voltage via divider, polled every 3s   |
| Boost EN         | P0.11 | GPIO         | IP2501 boost enable — HIGH when magnet present |

### Sensors

**MCP9700T** (Temperature)
- Analog output: Vout = 500 mV + 10 mV/°C
- Connected to AIN5 (P0.29), read via SAADC every 3s
- Conversion: `temp_c = (adc_mv - 500) / 10`

## BLE Service

**APDS-9306-065** (Ambient Light)
- I2C address: 0x52
- Configured: 1x gain, 18-bit resolution, 100 ms integration
- Lux formula: `lux = (raw_count * 9) / 20`
- Range: 0–117,964 lux (1x gain covers dark rooms to direct sunlight)

**T3902** (PDM Microphone)
- PDM interface, 16 kHz sample rate, mono (L-channel)
- SELECT pin driven LOW to select left channel
- dB computed using integer-only math (no floating point / libm)
- RMS computed from PDM buffer, converted to dB via fixed-point log2

**DRV5032AJLPGM** (Hall Sensor)
- Push-pull output, active-low: LOW = magnet present
- GPIOTE PORT interrupt on both edges (no polling)
- Green LED blinks 3s on each edge; Boost EN (P0.11) mirrors magnet state

**VBUS Detection**
- P0.20 drives HIGH at boot to permanently power the sense resistor divider
- P0.30 read as digital GPIO: HIGH = USB present
- GPIOTE PORT interrupt on both edges — immediate response, no polling
- Blue LED blinks 3s on plug/unplug; RTT logs `VBUS: CONNECTED / DISCONNECTED`

**Battery Voltage (VBAT)**
- P0.15 (VBATPROBE_EN) toggled LOW to enable PNP switch → P0.31 (AIN7) reads divider
- Polled every 3s alongside other sensors, printed in RTT sensor line

**Service UUID:** `0x1234`

| UUID     | Name        | Size | Properties          | Format                                      |
|----------|-------------|------|---------------------|----------------------------------------------|
| `0x1235` | LED Control | 1 B  | Write, Write No Rsp | Command byte (see below)                     |
| `0x1236` | Temperature | 1 B  | Read, Notify        | int8 — whole °C                              |
| `0x1237` | Lux         | 2 B  | Read, Notify        | uint16 — actual lux / 2 (multiply by 2)      |
| `0x1238` | Mic dB      | 1 B  | Read, Notify        | uint8 — 0–120 dB (relative)                  |
| `0x1240` | Haptic Motor| 1 B  | Read, Write, Write No Rsp | 0x01=ON, 0x00=OFF — drives P0.13     |

### LED Control Commands

| Byte   | Action     |
|--------|------------|
| `0x10` | LED 1 OFF  |
| `0x11` | LED 1 ON   |
| `0x20` | LED 2 OFF  |
| `0x21` | LED 2 ON   |
| `0x30` | LED 3 OFF  |
| `0x31` | LED 3 ON   |

Pattern: high nibble = LED number (1/2/3), low nibble = state (0=OFF, 1=ON).

### Sensor Data Encoding

- **Temperature**: Signed 8-bit, whole degrees Celsius. Range: -128 to +127 °C.
- **Lux**: Unsigned 16-bit, value = actual_lux / 2. Phone/app multiplies by 2 to get real lux. This allows representing up to ~131,070 lux in 2 bytes, covering direct sunlight.
- **Mic dB**: Unsigned 8-bit, relative dB level (0–120). Computed from PDM RMS using integer log2.

Sensor values update every **3 seconds** and send BLE notifications to connected clients.

## Firmware Flow

```
main()
  |
  |-- log_init()               UART logging on P0.03 @ 115200
  |-- leds_init()              P0.22/23/24 as outputs, all OFF
  |-- timers_init()            app_timer (RTC1)
  |-- power_management_init()
  |
  |-- ble_stack_init()         S112 SoftDevice
  |     |-- nrf_sdh_enable_request()
  |     |-- nrf_sdh_ble_default_cfg_set()
  |     |-- nrf_sdh_ble_enable()
  |     |-- Register ble_evt_handler
  |
  |-- gap_params_init()        Device name "Nordic_sensorGet"
  |-- gatt_init()
  |-- services_init()          QWR + custom service (0x1234)
  |     |-- led_service_init()      LED char (0x1235)
  |     |-- sensor_chars_init()     Temp/Lux/dB chars (0x1236-0x1238)
  |
  |-- adc_init()               SAADC for MCP9700T (AIN5) + VBAT (AIN7)
  |-- twi_init()               I2C for APDS-9306
  |-- apds9306_init()          Light sensor: 1x gain, 18-bit, 100ms
  |-- pdm_init_sensor()        PDM mic: 16kHz, mono, continuous
  |-- hall_sensor_init()       GPIOTE on P0.28, both edges, pullup
  |-- vbus_detect_init()       GPIOTE on P0.30, both edges, no pull
  |
  |-- advertising_init()       Adv name + service UUID
  |-- conn_params_init()
  |-- advertising_start()
  |-- Start sensor timer       3s periodic → sensor_timer_handler()
  |
  +-- for(;;) idle_state_handle()
        |-- Hall event?        Green LED 3s, Boost EN follows magnet
        |-- VBUS event?        Blue LED 3s, log CONNECTED/DISCONNECTED
        |-- Flush logs
        |-- sd_app_evt_wait (low-power sleep)
```

### Sensor Read Cycle (every 3s)

```
sensor_timer_handler()
  |-- Read SAADC (AIN5) → mV → °C → update temp char (0x1236)
  |-- Read APDS-9306 ALS → lux → lux/2 → update lux char (0x1237)
  |-- Compute dB from PDM RMS → update dB char (0x1238)
  |-- Toggle VBATPROBE_EN (P0.15) → read AIN7 → battery mV
  |-- RTT: "T:xxC L:xxlux S:xxdB B:xxxxmV"
  |-- Send notifications if client subscribed
```

### BLE Event Handling

```
ble_evt_handler()
  |-- CONNECTED         → Store conn handle
  |-- DISCONNECTED      → All LEDs OFF, restart advertising
  |-- GATTS_EVT_WRITE   → Parse LED command or CCCD subscription
  |-- SEC_PARAMS_REQ    → Reject (pairing not supported)
  |-- PHY_UPDATE_REQ    → Accept default
  |-- SYS_ATTR_MISSING  → Set empty attrs
  |-- GATTS_TIMEOUT     → Disconnect
```

## Building & Flashing

```bash
cd pca10040e/blank/armgcc

# First time: flash SoftDevice S112 v7.2.0
make flash_softdevice

# Build and flash application
make flash

# Full chip erase
make erase
```

Flash order: SoftDevice first, then application.

## Memory Layout (S112 v7.2.0)

```
FLASH
0x00000000 +-----------------+
           | SoftDevice S112 |  100 KB
0x00019000 +-----------------+
           | Application     |  92 KB
0x00030000 +-----------------+

RAM
0x20000000 +-----------------+
           | SoftDevice RAM  |
0x20001AE0 +-----------------+
           | Application RAM |  ~17 KB
0x20006000 +-----------------+
```

## Platform Notes

- **No external 32.768 kHz crystal** — uses internal RC oscillator (LFCLK_RC)
- **No UARTE** — nRF52810 only supports legacy UART (non-DMA)
- **Integer-only dB math** — no floating point or libm dependency for PDM processing
- **Single BLE connection** — S112 supports 1 peripheral link
- **GPIOTE PORT events** — Hall (P0.28) and VBUS (P0.30) share PORT sense (low-power, no dedicated GPIOTE channels); both set volatile flags processed in main loop
- **VBUS no longer ADC** — P0.30 is a digital GPIO; VBUS presence is HIGH/LOW, not a voltage reading

## Testing

1. Install **nRF Connect** app (iOS/Android)
2. Scan for **"Nordic_sensorGet"**
3. Connect → find service **0x1234**
4. Enable notifications on chars 0x1236/0x1237/0x1238 for live sensor data
5. Write to char 0x1235 to control LEDs (e.g., `0x11` = LED 1 ON)
6. UART log on P0.03 shows sensor readings every 3s
