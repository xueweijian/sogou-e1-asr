# sogou-e1-asr

Offline bilingual (Chinese + English) streaming ASR firmware replacement (**Route A: zero-flash takeover**) for the **Sogou AI Recorder E1**.

> **Safety First:** This project never modifies the factory bootloader, GPT, `system_a`, or `boot_a`. It runs as a reversible user-space takeover binary at `/userdata/system/SogouE1` (`SogouE1` wrapper + `SogouE1.bin`) with hardware and software escape hatches back to the factory application.

## Target Hardware & OS

| Component | Specification |
|---|---|
| **SoC** | Rockchip RK3308 (4x ARM Cortex-A35, ARMv8.0-A `fp asimd aes pmull sha1 sha2 crc32`, no SDOT/UDOT, 512 MB DDR3) |
| **Storage** | 32 GB eMMC (`userdata` 1 GB, `sdcard` ~28 GB internal partition) |
| **OS / ABI** | Factory Linux 4.4.143 + Buildroot 2018.02 + **glibc 2.26** |
| **Audio** | 8-ch PDM array on ALSA `hw:2,0` (`48000 Hz`, `S32_LE`, `ch6/ch7` top directional mics) |
| **Display & Input** | 1.54" 320x320 touchscreen (`/dev/fb0` 32bpp / DRM `DPI-1`) + `evdev` (`st16xx`, `adc-keys`, `rk8xx_pwrkey`) |
| **Connectivity** | RTL8723DS WiFi + USB Type-C ADB (`2207:0011`) |

## Architecture

1. **Decoupled Audio & DSP (Thread 1)**
   - Captures `hw:2,0` 8ch @ 48 kHz `S32_LE` (via ALSA or `arecord` pipe fallback for `-static` builds; never blocks on ASR).
   - Extracts `ch6 + ch7` -> Q15 31-tap Blackman-sinc 3:1 FIR decimation to 16 kHz mono -> 80 Hz Butterworth HPF -> lightweight AGC.
   - Asynchronously persists `YYYYMMDD_HHMMSS.wav` under `/mnt/sdcard/notes/` with periodic `fsync`.
2. **Pre-warmed Resident ASR & Elastic Catch-up (Thread 2)**
   - Pre-loads offline streaming bilingual `sherpa-ncnn` / `sherpa-onnx` int8 model at boot (0% CPU when idle, `<50 ms` wakeup on `REC`).
   - 30-second SPSC `AudioRingBuffer` (~960 KB) absorbs temporary `RTF > 1.0` speech bursts.
   - Energy+ZCR VAD gating + pause-based punctuation/line breaks + real-time `.txt` / `.srt` + `MARK` `[★ mm:ss]` bookmarks.
3. **320x320 LVGL 9 UI & WiFi HTTP Exporter**
   - Compact 3-view LVGL 9.2.2 UI with embedded 20px Chinese+ASCII font (6,763 GB2312 Hanzi + ASCII, ~641 KB): Live Voice Note, History Notes, and Quick Settings (WiFi HTTP export + QR code, One-Tap RTC clock sync, Factory Restore & Reboot).
   - Zero-dependency embedded HTTP server (`GET /api/notes`, `Range` streaming `/wav`, `/txt`, `/srt`, `POST /api/sync-time`).
4. **Thermal Governor & Triple Escape Hatch (`scripts/SogouE1`)**
   - Monitors `/sys/class/thermal/thermal_zone0/temp` (`>76 °C` auto-throttle, `>85 °C` pause ASR while keeping WAV recording active).
   - Escape hatches to restore factory app:
     1. Software flag file (`/userdata/system/SogouE1.disable`)
     2. Hold `MARK` for 3 seconds at boot (`--check-escape-key 3000`)
     3. 3-crash-in-10s automatic circuit breaker

## Repository Layout

- `src/core/` — Thread-safe `UiBridge`, `AppSnapshot`, DSP, `AudioRingBuffer`, `AsyncWavWriter`, `NoteStore`, `ThermalGovernor`, escape-key check
- `src/asr/` — `sherpa-ncnn` / `sherpa-onnx` / mock ASR backend adapters, `VadGate`, `TranscriptWriter`, `AsrEngine`
- `src/ui/` — LVGL 9.2.2 (320x320) UI, Linux `/dev/fb0` + `evdev` HAL, headless host stub, and embedded 20px GB2312 font
- `src/http/` — Zero-dependency HTTP/1.1 exporter server and responsive web SPA
- `scripts/` — Windows backup/probe helpers (`backup_e1.ps1`, `probe_e1.ps1`), device benchmark (`bench_e1.sh`), and `SogouE1` wrapper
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

### Cross-Compiling Static `aarch64` Binary (RK3308 / Linux 4.4.143 / glibc 2.26)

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
  -DSOGOU_ENABLE_SHERPA_ONNX=ON \
  -DSOGOU_ENABLE_SHERPA_NCNN=OFF \
  -DSOGOU_SHERPA_ONNX_DIR=/path/to/sherpa-onnx-v2.0.3-linux-aarch64-static \
  -DSOGOU_STATIC_LINK=ON \
  -DBUILD_TESTING=OFF
cmake --build build-aarch64 --parallel
```

> **Note:** `SOGOU_ENABLE_SHERPA_ONNX` and `SOGOU_ENABLE_SHERPA_NCNN` are mutually exclusive in a single static binary due to `libkaldi-native-fbank-core.a` ODR collision (`CMakeLists.txt` enforces this at configure time). Build separate ONNX or NCNN binaries when deploying both backends.

Verify ABI compatibility (no `GLIBC_2.27+` dynamic symbol dependencies):

```bash
file build-aarch64/SogouE1.bin
aarch64-linux-gnu-readelf -V build-aarch64/SogouE1.bin
```
