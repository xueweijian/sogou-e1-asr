# sogou-e1-asr

Offline bilingual (Chinese + English) streaming ASR firmware replacement (**Route A: zero-flash takeover**) for the **Sogou AI Recorder E1**.

> **Safety First:** This project never modifies the factory bootloader, GPT, `system_a`, or `boot_a`. It runs as a reversible user-space takeover binary at `/userdata/system/SogouE1` (`SogouE1` wrapper + `SogouE1.bin`) with hardware and software escape hatches back to the factory application.

## Target Hardware & Measured Performance

| Component | Specification |
|---|---|
| **SoC** | Rockchip RK3308 (4x ARM Cortex-A35, ARMv8.0-A `fp asimd aes pmull sha1 sha2 crc32`, no SDOT/UDOT, 512 MB DDR3) |
| **Storage** | 32 GB eMMC (`userdata` 1 GB, `sdcard` ~28 GB internal partition) |
| **OS / ABI** | Factory Linux 4.4.143 + Buildroot 2018.02 + **glibc 2.26** |
| **Audio** | 8-ch PDM array on ALSA `hw:2,0` (`48000 Hz`, `S32_LE`, `ch0` front omnidirectional mic default; `--mic-mode omni\|top\|dual-top`) |
| **Display & Input** | 1.54" 320x320 touchscreen (`/dev/fb0` 32bpp / DRM `DPI-1`) + `evdev` (`st16xx`, `adc-keys`, `rk8xx_pwrkey`) |
| **Connectivity** | RTL8723DS WiFi + USB Type-C ADB (`2207:0011`) |

### Verified On-Device RK3308 Benchmark (Production Config)

Measured non-invasively on real Sogou E1 hardware (`sherpa-ncnn` v2.1.15 OpenMP + `sherpa-ncnn-streaming-zipformer-small-bilingual-zh-en-2023-02-16`, `1296 MHz` active governor):

- **Real-Time Factor (RTF)**: **`0.646`** (`chunk=64`, `T=4`, default low-latency) / **`0.563–0.596`** (`chunk=96`, `T=4`/`T=3`, **`0.620`** sustained across a 2.5-minute zero-pause thermal soak)
- **Memory Footprint**: **`90.9–91.4 MB`** Peak RSS (short clip) / **`111.8 MB`** Peak RSS (continuous soak), leaving ~195+ MB free headroom
- **Thermals**: **`52.1–55.0 °C`** peak (`48.6–51.2 °C` steady-state), zero thermal throttling (`21 °C+` margin below the `76 °C` throttle threshold)
- **Model Load Time**: **`~0.9 s`** (`<50 ms` wakeup once pre-warmed)

See [docs/model-matrix.md](docs/model-matrix.md) for the full engine/model comparison (`sherpa-ncnn` vs `sherpa-onnx`).

## Architecture

1. **Decoupled Audio & DSP (Thread 1)**
   - Captures `hw:2,0` 8ch @ 48 kHz `S32_LE` (via ALSA or `arecord` pipe fallback for `-static` builds; never blocks on ASR).
   - Extracts `ch0` front omnidirectional mic (360° pickup, zero comb filtering on English consonants; `--mic-mode top|dual-top` optional) -> Q15 31-tap Blackman-sinc 3:1 FIR decimation to 16 kHz mono -> 120 Hz Butterworth HPF -> fast-recovery AGC (`-9 dBFS` RMS / `-3 dBFS` peak target, `+27.6 dB` max gain) + transparent soft-knee limiter.
   - Asynchronously persists `16 kHz / 16-bit mono` WAV (`32 KB/s`, 128 KB chunked writes + periodic `fsync`; `--raw-8ch-wav` optional) under `/mnt/sdcard/notes/`.
2. **Pre-warmed Resident ASR & Elastic Catch-up (Thread 2)**
   - Defaults to **`sherpa-ncnn` v2.1.15 OpenMP (`T=4`, `chunk=64`)** bilingual streaming Zipformer (`0%` CPU idle, `<50 ms` wakeup on `REC`; `--chunk 96` optional).
   - Sensitive `-53.1 dBFS` Energy/ZCR `VadGate` (`350 ms` pre-roll, `500 ms` hangover, noise-only floor adaptation) + 30-second SPSC `AudioRingBuffer` (~960 KB).
   - Feeds `800 ms` trailing zero-padding flush before utterance commit / endpoint `Reset()` after `>1.2 s` silence (eliminates chunk-lookahead utterance truncation) + zero-CPU bilingual CJK-English spacing/casing ITN + real-time `.txt` / `.srt` + `MARK` `[★ mm:ss]` bookmarks.
3. **Event-Driven 320x320 LVGL 9 UI & WiFi HTTP Exporter**
   - Event-driven `poll()` + dirty-rect partial refresh (`0` idle `/dev/fb0` writes, `1 Hz` recording timer) + idle backlight dim/off (`30s` / `60s`) with instant wake on touch/key.
   - Embedded 20px Chinese+ASCII font (6,763 GB2312 Hanzi + ASCII, ~641 KB) across 3 views (Live Voice Note, History Notes, Quick Settings w/ WiFi HTTP QR code, One-Tap RTC Sync, Factory Restore & Reboot).
   - Zero-dependency HTTP/1.1 exporter (`GET /api/notes`, `Range` streaming `/wav`, `/txt`, `/srt`, `POST /api/sync-time`).
4. **Active Thermal Governor & Triple Escape Hatch (`scripts/SogouE1`)**
   - Uncaps factory `816 MHz` limit to `1296 MHz` while recording (`<76 °C`), throttles above `76 °C`, pauses ASR above `85 °C` (preserving WAV), and drops to `408 MHz` when idle.
   - Escape hatches to restore the factory app:
     1. Software flag file (`/userdata/system/SogouE1.disable` or `/mnt/sdcard/DISABLE_CUSTOM_ASR`)
     2. Hold `MARK` for 3 seconds at boot (`--check-escape-key 3000`)
     3. 3-crash-in-10s automatic circuit breaker

## Repository Layout

- `src/core/` — Thread-safe `UiBridge`, `AppSnapshot`, DSP, `AudioRingBuffer`, `AsyncWavWriter`, `NoteStore`, `ThermalGovernor`, escape-key check
- `src/asr/` — `sherpa-ncnn` / `sherpa-onnx` / mock ASR adapters, `VadGate` (`-53.1 dBFS` / `350 ms` pre-roll), `TranscriptWriter` (bilingual ITN + SRT), `AsrEngine` (800 ms tail-flush)
- `src/ui/` — Event-driven LVGL 9.2.2 (320x320) UI, Linux `/dev/fb0` + `evdev` + backlight HAL, headless host stub, embedded 20px GB2312 font
- `src/http/` — Zero-dependency HTTP/1.1 exporter server and responsive web SPA
- `scripts/` — Windows backup/probe/deploy helpers (`backup_e1.ps1`, `probe_e1.ps1`, `deploy_e1.ps1`), device benchmark (`bench_e1.sh`), and `SogouE1` wrapper
- `tests/` — Host C++ unit/integration tests (`unit_dsp`, `integration_ring_catchup`, `unit_core_modules`, `integration_ui_http`, `script_escape_hatch`)
- `docs/` — Model & SDK compatibility matrix ([model-matrix.md](docs/model-matrix.md))

> **Note:** Device backups (`backups/`, `rescue/`), downloaded SDKs/tools (`tools/`), and model binaries (`assets/`) are excluded via `.gitignore` and never committed.

## Building & Testing

### Host Build & Unit Tests

```bash
cmake -B build-host -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DBUILD_TESTING=ON \
  -DSOGOU_ENABLE_UI=ON \
  -DSOGOU_ENABLE_HTTP=ON
cmake --build build-host --parallel
ctest --test-dir build-host --output-on-failure
```

### Cross-Compiling Static `aarch64` Binary (`sherpa-ncnn` OpenMP)

1. Build `sherpa-ncnn` `v2.1.15` for RK3308 (`Cortex-A35`, no ARMv8.2 SDOT, OpenMP `simpleomp` enabled):

```bash
cmake -S /path/to/sherpa-ncnn -B build-ncnn-sdk -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
  -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc \
  -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++ \
  -DCMAKE_C_FLAGS_INIT="-mcpu=cortex-a35" \
  -DCMAKE_CXX_FLAGS_INIT="-mcpu=cortex-a35" \
  -DCMAKE_INSTALL_PREFIX=/path/to/sherpa-ncnn-sdk \
  -DBUILD_SHARED_LIBS=OFF -DSHERPA_NCNN_ENABLE_C_API=ON \
  -DSHERPA_NCNN_ENABLE_PYTHON=OFF -DSHERPA_NCNN_ENABLE_PORTAUDIO=OFF \
  -DSHERPA_NCNN_ENABLE_JNI=OFF -DSHERPA_NCNN_ENABLE_TEST=OFF -DSHERPA_NCNN_ENABLE_BINARY=OFF \
  -DNCNN_ARM82=OFF -DNCNN_ARM82DOT=OFF -DNCNN_ARM82FP16=OFF \
  -DNCNN_OPENMP=ON -DNCNN_SIMPLEOMP=ON
cmake --build build-ncnn-sdk --parallel
cmake --install build-ncnn-sdk
```

2. Build static `SogouE1.bin`:

```bash
cmake -B build-aarch64 -G Ninja \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_SYSTEM_NAME=Linux \
  -DCMAKE_SYSTEM_PROCESSOR=aarch64 \
  -DCMAKE_C_COMPILER=aarch64-linux-gnu-gcc \
  -DCMAKE_CXX_COMPILER=aarch64-linux-gnu-g++ \
  -DCMAKE_C_FLAGS_INIT="-mcpu=cortex-a35" \
  -DCMAKE_CXX_FLAGS_INIT="-mcpu=cortex-a35" \
  -DCMAKE_EXE_LINKER_FLAGS_INIT="-static" \
  -DSOGOU_ENABLE_UI=ON \
  -DSOGOU_ENABLE_HTTP=ON \
  -DSOGOU_ENABLE_ALSA=OFF \
  -DSOGOU_ENABLE_ALSA_USER_SET=ON \
  -DSOGOU_ENABLE_SHERPA_NCNN=ON \
  -DSOGOU_ENABLE_SHERPA_ONNX=OFF \
  -DSOGOU_SHERPA_NCNN_DIR=/path/to/sherpa-ncnn-sdk \
  -DSOGOU_STATIC_LINK=ON \
  -DBUILD_TESTING=OFF
cmake --build build-aarch64 --parallel
```

> **Note:** `SOGOU_ENABLE_SHERPA_ONNX` and `SOGOU_ENABLE_SHERPA_NCNN` are mutually exclusive in a single static binary due to `libkaldi-native-fbank-core.a` ODR collision (`CMakeLists.txt` enforces this at configure time).

Verify zero dynamic GLIBC dependencies:

```bash
file build-aarch64/SogouE1.bin
aarch64-linux-gnu-readelf -V build-aarch64/SogouE1.bin
```

## Route A Deployment (Zero-Flash Takeover)

1. **Stage 0 Backup (Mandatory First Step):** Run `scripts/backup_e1.ps1` to rescue `/userdata/databases/E1-DATA.db` + `/mnt/sdcard/` and back up all 9 eMMC partitions + GPT header locally under `backups/`.
2. **Deploy Route A:** Run `scripts/deploy_e1.ps1` to atomically push `SogouE1.bin`, `scripts/SogouE1`, and `sherpa-ncnn-streaming-zipformer-small-bilingual-zh-en-2023-02-16` (`96/` + `64/` models) to `/userdata/system/` and `/mnt/sdcard/models/` with MD5 verification.
3. **Instant Rollback:** Run `scripts/deploy_e1.ps1 -Rollback`, create `/userdata/system/SogouE1.disable`, or hold `MARK` for 3 seconds at boot to immediately restore the factory `/usr/bin/SogouE1`.
