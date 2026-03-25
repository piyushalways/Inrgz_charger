# PDM Microphone Audio Recorder — InnerGize MS50SFB (nRF52810)

Bare-metal firmware for **nRF52810** (MS50SFB module) that continuously
streams raw **16 kHz 16-bit mono PCM audio** from the **T3902 PDM MEMS
microphone** over **SEGGER RTT**. A Python script on the PC captures the
stream and saves it as a `.wav` file.

No BLE, no UART, no RTOS.

---

## Hardware

| Component      | Part       | Interface | Pin                     |
|----------------|------------|-----------|-------------------------|
| MCU            | nRF52810   | —         | —                       |
| PDM Microphone | T3902      | PDM       | CLK=P0.07, DATA=P0.08  |

### Pin Map

| Signal      | nRF52810 Pin | Description                          |
|-------------|-------------|--------------------------------------|
| PDM CLK     | P0.07       | Clock output to mic                  |
| PDM DATA    | P0.08       | Data input from mic                  |
| MIC SELECT  | P0.06       | Drive LOW = RIGHT channel (T3902)    |

---

## Quick Start

### 1. Install Python dependency

```bash
pip install pylink-square
```

### 2. Build & flash

```bash
cd pca10040e/s112/armgcc
rm -rf _build && make
make flash
```

> **Note:** Use Git Bash (not PowerShell) for `rm -rf` and `make` commands.

### 3. Record audio

```bash
cd c:\nrf_sdk\my_project\charger_dev\mic_record
python capture_audio.py
```

You will see:

```
Connecting to JLink...
  JLink: SEGGER J-Link (unknown)
Connecting to nRF52810...
  Connected.
Starting RTT...
  RTT ready — 2 up channel(s) found.
  FW: Firmware started.
  FW: PDM init: 0
  FW: PDM start: 0
  FW: Streaming audio on RTT ch1...

Recording... speak near the mic. Press Ctrl+C to stop.

  5.0s captured (80,000 samples)
```

### 4. Stop & save

Press **Ctrl+C**. The script:
1. Removes DC offset (T3902 has ~3% DC offset amplified by gain)
2. Normalizes the signal to full 16-bit range
3. Saves `recording.wav`

### 5. Listen

Open `recording.wav` in any audio player (VLC, Windows Media Player, etc.).

---

## How It Works

### Firmware (`main.c`)

```
Boot → Init RTT ch1 (binary audio) → Init PDM → Stream continuously
```

- PDM captures 256 samples per callback into a double buffer
- ISR writes raw 16-bit PCM bytes directly to RTT channel 1
- RTT channel 0 carries debug messages (init status, errors)
- First 6 buffers (~20 ms) are discarded to skip startup transient
- `SEGGER_RTT_MODE_NO_BLOCK_SKIP` ensures the ISR never blocks

### Python script (`capture_audio.py`)

1. Connects to JLink via `pylink`
2. Reads binary audio from RTT channel 1
3. On Ctrl+C: removes DC offset, normalizes, saves `.wav`

### RTT Channel Layout

| Channel | Direction | Content                    |
|---------|-----------|----------------------------|
| 0       | Up        | Debug text (printf)        |
| 1       | Up        | Binary 16-bit PCM audio    |

---

## PDM Configuration

| Parameter  | Value                      | Description                              |
|------------|----------------------------|------------------------------------------|
| Mode       | MONO                       | Single channel                           |
| Edge       | LEFT RISING                | Sample on rising edge = T3902 RIGHT data |
| Clock      | 1.032 MHz                  | Standard mode → 16 kHz sample rate       |
| Gain L/R   | 0x50 (max, +20 dB)        | Maximum sensitivity                      |
| Select pin | P0.06 = LOW                | T3902 RIGHT channel                      |

### Why LEFT RISING?

From the T3902 datasheet:
- **SELECT=GND → RIGHT channel**: data driven after falling CLK edge, tristated after rising edge
- Data is stable at the **rising edge** (just before tristate, 5-40 ns margin)
- nRF52 `LEFTRISING` + `MONO` → samples "left" on rising edge → captures T3902 RIGHT data

---

## Key Datasheet Findings (T3902 DS-000357)

These observations from the T3902 datasheet were critical to getting correct audio:

### 1. SELECT pin → Channel → Edge mapping

The T3902 SELECT pin determines which PDM channel the mic outputs on:

| SELECT pin | Channel | Data driven after | Data tristated after |
|------------|---------|-------------------|----------------------|
| VDD        | LEFT    | Rising CLK edge   | Falling CLK edge     |
| **GND**    | **RIGHT** | **Falling CLK edge** | **Rising CLK edge** |

Our schematic ties SELECT to P0.06, driven LOW → **RIGHT channel**.

The nRF52 PDM in MONO mode only stores the "LEFT" channel. To capture the
T3902 RIGHT channel data, we set `NRF_PDM_EDGE_LEFTRISING` so the nRF
samples on the **rising edge** (where RIGHT data is stable) and labels it
"LEFT" for MONO storage.

### 2. DC offset requires post-processing

The T3902 has **~3% DC offset** at full scale. With 16-bit samples and +20 dB
gain, this results in a DC bias of ~9,800 counts. Without removal, audio
sounds flat/silent because the signal rides on top of a large offset.
The Python script subtracts the mean (DC) and normalizes to full range.

### 3. Clock frequency determines operating mode

| CLK Range      | Mode             | SNR      |
|----------------|------------------|----------|
| < 200 kHz      | Sleep            | —        |
| 400–800 kHz    | Low-Power        | 63 dBA   |
| **1.0–3.3 MHz** | **Standard**    | **64.5 dBA** |
| 4.1–4.8 MHz    | High-Performance | 64 dBA   |

We use 1.032 MHz (Standard mode) → 16 kHz sample rate → 64.5 dBA SNR.

### 4. Warmup time

The datasheet specifies **20 ms max** wake-up time from sleep to stable
output. The firmware discards the first 6 PDM buffers (~20 ms) to skip
startup transient noise.

### 5. RTT streaming design

Binary RTT streaming (32 KB/s) works reliably. Text-based streaming
(snprintf per sample = ~112 KB/s) causes the main loop to fall behind
the ISR, losing ~90% of audio buffers. Audio and debug must be on
**separate RTT channels** — reconfiguring channel 0's buffer breaks
pylink's ability to read from it.

---

## Audio Specs

| Parameter       | Value          |
|-----------------|----------------|
| Sample rate     | 16 kHz         |
| Bit depth       | 16-bit signed  |
| Channels        | 1 (mono)       |
| Frequency range | 36 Hz – 8 kHz  |
| Voice capture   | Yes (85 Hz – 8 kHz covers full human voice) |

---

## Files

| File               | Description                                   |
|--------------------|-----------------------------------------------|
| `main.c`           | Firmware — PDM capture + RTT streaming        |
| `capture_audio.py` | PC script — JLink RTT → WAV file              |
| `raw_to_wav.py`    | Alternate converter for raw RTT text logs     |

---

## Memory Report

Built for nRF52810 (192 KB Flash, 24 KB RAM), no SoftDevice.

| Resource | Used   | Available | Free  |
|----------|--------|-----------|-------|
| Flash    | ~6.6 KB | 192 KB   | ~97%  |
| RAM      | ~6.1 KB | 24 KB    | ~75%  |

> Regenerate: `arm-none-eabi-size _build/nrf52810_xxaa.out`

---

## Troubleshooting

| Problem | Solution |
|---------|----------|
| `make clean` fails in PowerShell | Use Git Bash instead |
| `No audio data captured` | Make sure no VS Code debug session (F5) is running — only one program can use JLink at a time |
| Audio sounds flat/quiet | The script auto-removes DC offset and normalizes; if still quiet, check mic soldering |
| `RTT control block not found` | Firmware may not be running — re-flash with `make flash` |
| `PDM init` shows non-zero error | Check that `NRFX_PDM_ENABLED=1` is in CFLAGS |

---

## sdk_config.h / CFLAGS Key Settings

| Flag | Value | Reason |
|------|-------|--------|
| `NRFX_PDM_ENABLED` | 1 (CFLAGS) | PDM driver |
| `PDM_ENABLED` | 1 (CFLAGS) | Legacy PDM enable |
| `NRF_LOG_ENABLED` | 1 | Enable logging |
| `NRF_LOG_BACKEND_RTT_ENABLED` | 1 | RTT log output |
| `NRF_LOG_BACKEND_UART_ENABLED` | 0 | UART disabled |
