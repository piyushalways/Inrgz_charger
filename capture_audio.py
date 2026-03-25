#!/usr/bin/env python3
"""
capture_audio.py — Connect to JLink RTT and record binary audio to WAV.

Usage:
    1. Flash firmware: make flash
    2. Run: python capture_audio.py
    3. Speak near the mic
    4. Press Ctrl+C to stop → recording.wav is saved

Requirements:
    pip install pylink-square
"""

import sys
import struct
import wave
import time

try:
    import pylink
except ImportError:
    print("ERROR: pylink not installed. Run:")
    print("  pip install pylink-square")
    sys.exit(1)

SAMPLE_RATE  = 16000
CHANNELS     = 1
SAMPLE_WIDTH = 2   # 16-bit
OUT_FILE     = "recording.wav"

def main():
    print("Connecting to JLink...")
    jlink = pylink.JLink()
    jlink.open()
    print(f"  JLink: {jlink.product_name}")

    print("Connecting to nRF52810...")
    jlink.connect("nRF52810_xxAA")
    print("  Connected.")

    print("Starting RTT...")
    jlink.rtt_start()

    # Wait until RTT control block is found (up to 5 seconds)
    for i in range(50):
        try:
            num_up = jlink.rtt_get_num_up_buffers()
            if num_up > 0:
                print(f"  RTT ready — {num_up} up channel(s) found.")
                break
        except Exception:
            pass
        time.sleep(0.1)
    else:
        print("ERROR: RTT control block not found. Is the firmware running?")
        jlink.close()
        sys.exit(1)

    # Read debug messages from channel 0
    debug = jlink.rtt_read(0, 4096)
    if debug:
        print(f"  FW: {bytes(debug).decode('ascii', errors='ignore').strip()}")

    # Flush any stale audio data in channel 1
    while jlink.rtt_read(1, 4096):
        pass

    print()
    print("Recording... speak near the mic. Press Ctrl+C to stop.")
    print()

    raw_data = bytearray()
    last_print = time.time()

    try:
        while True:
            # Check debug channel
            debug = jlink.rtt_read(0, 1024)
            if debug:
                print(f"\n  FW: {bytes(debug).decode('ascii', errors='ignore').strip()}")

            # Read audio from channel 1
            data = jlink.rtt_read(1, 4096)
            if data:
                raw_data.extend(bytes(data))

                # Print progress every 0.5 seconds
                now = time.time()
                if now - last_print >= 0.5:
                    n_samples = len(raw_data) // SAMPLE_WIDTH
                    secs = n_samples / SAMPLE_RATE
                    print(f"\r  {secs:.1f}s captured ({n_samples:,} samples)   ", end="", flush=True)
                    last_print = now
            else:
                time.sleep(0.005)
    except KeyboardInterrupt:
        pass

    # Final progress
    n_bytes = len(raw_data)
    print(f"\n\nCapture stopped. Got {n_bytes:,} bytes.")

    jlink.rtt_stop()
    jlink.close()

    # Trim to whole samples
    raw_data = raw_data[:n_bytes - (n_bytes % SAMPLE_WIDTH)]

    if len(raw_data) == 0:
        print("ERROR: No audio data captured.")
        sys.exit(1)

    # Unpack raw bytes → signed 16-bit samples
    n_samples = len(raw_data) // SAMPLE_WIDTH
    samples = list(struct.unpack(f"<{n_samples}h", raw_data))

    # ---- Remove DC offset (T3902 has ~3% DC offset, amplified by gain) ----
    dc_offset = sum(samples) / len(samples)
    samples = [s - int(dc_offset) for s in samples]
    print(f"  DC offset removed: {dc_offset:.0f}")

    # ---- Normalize: scale the signal to use full 16-bit range ----
    peak = max(abs(min(samples)), abs(max(samples)))
    if peak > 0:
        scale = 32000 / peak   # leave a tiny bit of headroom
        samples = [max(-32768, min(32767, int(s * scale))) for s in samples]
        print(f"  Normalized: peak {peak} -> scaled by {scale:.1f}x")

    # Pack back to bytes
    pcm_data = struct.pack(f"<{len(samples)}h", *samples)

    duration = len(samples) / SAMPLE_RATE

    with wave.open(OUT_FILE, "wb") as wf:
        wf.setnchannels(CHANNELS)
        wf.setsampwidth(SAMPLE_WIDTH)
        wf.setframerate(SAMPLE_RATE)
        wf.writeframes(pcm_data)

    print(f"\nSaved: {OUT_FILE}")
    print(f"  Duration : {duration:.2f}s")
    print(f"  Samples  : {n_samples:,}")
    print(f"  Format   : {SAMPLE_RATE} Hz, 16-bit, mono")


if __name__ == "__main__":
    main()
