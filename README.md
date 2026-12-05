# sogou-e1-asr

Offline bilingual (Chinese + English) streaming ASR firmware replacement (**Route A: zero-flash takeover**) for the **Sogou AI Recorder E1**.

> **Safety First:** This project never modifies the factory bootloader, GPT, `system_a`, or `boot_a`. It runs as a reversible user-space takeover binary at `/userdata/system/SogouE1` with hardware and software escape hatches back to the factory application.

## Target Hardware & OS

| Component | Specification |
|---|---|
| **SoC** | Rockchip RK3308 (4x ARM Cortex-A35, ARMv8.0-A, no SDOT/UDOT, 512 MB DDR3) |
| **Storage** | 32 GB eMMC (`userdata` 1 GB, `sdcard` ~28 GB internal partition) |
| **OS / ABI** | Factory Linux 4.4.143 + Buildroot 2018.02 + **glibc 2.26** |
| **Audio** | 8-ch PDM array on ALSA `hw:2,0` (`48000 Hz`, `S32_LE`, `ch6/ch7` top directional mics) |
| **Display & Input** | 1.54" 320x320 touchscreen (DRM/KMS / `/dev/fb0`) + `evdev` keys (`REC`, `MARK`, `STOP`, `VOL+/-`) |
| **Connectivity** | RTL8723DS WiFi + USB Type-C ADB (`2207:0011`) |

## Architecture

1. **Decoupled Audio & DSP (Thread 1)**
   - Captures `hw:2,0` 8ch @ 48 kHz `S32_LE` (never blocks on ASR).
   - Extracts `ch6 + ch7` -> 3:1 FIR decimation to 16 kHz mono -> 80 Hz HPF -> lightweight AGC.
   - Asynchronously persists `YYYYMMDD_HHMMSS.wav` under `/mnt/sdcard/notes/` with periodic `fsync`.
2. **Pre-warmed Resident ASR & Elastic Catch-up (Thread 2)**
   - Pre-loads offline streaming bilingual `sherpa-ncnn` / `sherpa-onnx` int8 model at boot (0% CPU when idle).
   - 30-second RingBuffer absorbs temporary `RTF > 1.0` speech bursts.
   - Outputs live partial/final transcripts, `.txt` / `.srt` files, and `MARK` key `[★ mm:ss]` bookmarks.
3. **320x320 LVGL 9 UI & WiFi HTTP Exporter**
   - Compact 3-view interface: Live Voice Note, History Notes, and Quick Settings (WiFi HTTP export toggle, RTC clock sync, Factory Restore).
4. **Thermal Governor & Triple Escape Hatch (`scripts/SogouE1`)**
   - Monitors `/sys/class/thermal/thermal_zone0/temp` and throttles above 76 °C.
   - Escape hatches to restore factory app:
     1. Software flag file (`/userdata/system/SogouE1.disable`)
     2. Hold `MARK` for 3 seconds at boot
     3. 3-crash-in-10s automatic circuit breaker

## Repository Layout

- `src/core/` — Thread-safe `UiBridge`, `AppSnapshot`, DSP, RingBuffer, WAV writer, and thermal governor
- `src/asr/` — `sherpa-ncnn` / `sherpa-onnx` / mock ASR backend adapters
- `src/ui/` — LVGL 9 (320x320) UI & Linux fbdev/evdev + host headless backends
- `src/http/` — Embedded HTTP server for browsing notes, downloading `.wav`/`.txt`/`.srt`, and syncing RTC
- `scripts/` — Windows backup/probe helpers (`backup_e1.ps1`, `probe_e1.ps1`), device benchmark (`bench_e1.sh`), and `SogouE1` wrapper
- `tests/` — Host C++ unit/integration tests and shell script checks
- `docs/` — Model compatibility matrix (`model-matrix.md`) and architecture notes

> **Note:** Device backups (`backups/`, `rescue/`), downloaded SDKs/tools (`tools/`), and model binaries (`assets/`) are excluded via `.gitignore` and never committed.

## Building & Testing

### Host Build & Unit Tests

```bash
cmake -B build-host -G Ninja -DBUILD_TESTING=ON
cmake --build build-host
ctest --test-dir build-host --output-on-failure
```

### Cross-Compiling for Sogou E1 (`aarch64`, Linux 4.4.143 / glibc <= 2.26)

Any dynamically linked binary targeting the factory rootfs **must not** require `GLIBC_2.27+` symbols (or must be statically linked). GitHub Actions verifies ELF ABI compatibility via `file` and `readelf -V` on every build.
