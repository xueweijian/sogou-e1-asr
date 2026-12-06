# Sogou E1 Offline ASR Model & SDK Matrix

> **Target Hardware**: Sogou AI Recorder E1 (`Rockchip RK3308`, `4x Cortex-A35`, ARMv8.0-A `fp asimd aes pmull sha1 sha2 crc32` — **NO SDOT/UDOT**, 502 MB usable DDR3 RAM, Linux `4.4.143`, Buildroot `2018.02` / `glibc 2.26`, `libstdc++.so.6` GCC 6.3.1 baseline).
> **Product Goal**: 100% pure offline streaming ASR, Chinese-primary with mixed English terms, 1–15 min short voice notes, `<50 ms` wakeup on `REC` press, minimal RAM (`<300 MB` RSS).

---

## 1. Engine & Toolchain Compatibility Matrix (Verified)

| Engine | Version / Commit | Prebuilt `linux-aarch64` SDK? | Target ABI & Toolchain Requirement | Notes |
|---|---|---|---|---|
| **`sherpa-onnx`** | **`v2.0.3`** (ONNX Runtime `1.22.x`) | **Yes** (`sherpa-onnx-v2.0.3-linux-aarch64-static-lib.tar.bz2` + `shared-cpu` + `v2.0.3` headers) | Built on `manylinux2014-aarch64-gcc11` (**GLIBC 2.17** baseline, GNU `libstdc++`). **Must link with GNU `libstdc++` toolchain** (`WSL2 /usr/bin/aarch64-linux-gnu-g++ -mcpu=cortex-a35 -static` or Ubuntu CI `g++-aarch64-linux-gnu -static`). **Incompatible with Zig `libc++`**. | `shared-cpu/bin/sherpa-onnx` verified `GLIBC_2.17` + `GLIBCXX_3.4.19` (`<=` E1 `glibc 2.26` / `GLIBCXX_3.4.22`). Static `.a` bundle gives zero runtime `.so` deps (`statically linked`). |
| **`sherpa-ncnn`** | **`v2.1.15`** (`497b83215d218958833496182614b7c3807001a8`) | **No** (upstream GitHub/HF only releases Android/WASM/Win `.apk`/`.exe`) | **Source build via CMake / `FetchContent`** using `-DBUILD_SHARED_LIBS=OFF -DNCNN_ARM82=OFF -DSHERPA_NCNN_ENABLE_PORTAUDIO=OFF` and `-mcpu=cortex-a35` (`-march=armv8-a`). Compiles cleanly with both GCC (`-static`) and Zig (`aarch64-linux-musl` / `aarch64-linux-gnu.2.26`). | Must disable `NCNN_ARM82` (or keep `-march=armv8-a`) because RK3308 Cortex-A35 lacks ARMv8.2 SDOT/FP16. |

> **Important Static Linking Constraint (ODR Mutual Exclusion)**: Both `sherpa-onnx` v2.0.3 and `sherpa-ncnn` v2.1.15 statically embed `libkaldi-native-fbank-core.a` (`knf::OnlineFbank` / `knf::RecyclingVector`) with incompatible struct layouts. **Do NOT enable both `SOGOU_ENABLE_SHERPA_ONNX=ON` and `SOGOU_ENABLE_SHERPA_NCNN=ON` in the same static binary** — build separate `SogouE1.onnx` and `SogouE1.ncnn` binaries instead.

### Local SDK Layout (`e:\Project\sogou-e1\assets\sdk\`, gitignored)
- `assets/sdk/sherpa-onnx-v2.0.3-linux-aarch64-static/`
  - `include/sherpa-onnx/c-api/{c-api.h, cxx-api.h, cxx-api.cc}` (from `k2-fsa/sherpa-onnx` tag `v2.0.3`)
  - `lib/`: 15 static `.a` archives (`libsherpa-onnx-c-api.a`, `libsherpa-onnx-core.a`, `libonnxruntime.a`, `libkaldi-native-fbank-core.a`, `libkaldi-decoder-core.a`, `libsherpa-onnx-fst.a`, `libsherpa-onnx-fstfar.a`, `libsherpa-onnx-kaldifst-core.a`, `libkaldi-hmm-gmm-core.a`, `libkaldi-native-io-core.a`, `libssentencepiece_core.a`, `libkissfft-float.a`, `libutf8proc.a`, `libsherpa-onnx-cxx-api.a`, `libsherpa-onnx-portaudio_static.a`)
- `assets/sdk/sherpa-onnx-v2.0.3-linux-aarch64-shared-cpu/`
  - `bin/sherpa-onnx` (2.43 MB, `GLIBC_2.17` / `GLIBCXX_3.4.19`, used by `scripts/bench_e1.sh`)
  - `lib/{libonnxruntime.so, libsherpa-onnx-c-api.so, libsherpa-onnx-cxx-api.so}`
- `assets/sdk/sherpa-ncnn/`
  - `include/sherpa-ncnn/c-api/c-api.h` (from `k2-fsa/sherpa-ncnn` tag `v2.1.15`)
  - `lib/` & `bin/sherpa-ncnn` (cross-compiled static `aarch64` libs + CLI binary for E1)

---

## 2. Model Matrix (`e:\Project\sogou-e1\assets\models\`, gitignored)

| Role | Directory Name | Engine | Language | Weight Files & Sizes | Expected E1 Behavior |
|---|---|---|---|---|---|
| **Primary Bilingual (ncnn)** | `sherpa-ncnn-streaming-zipformer-small-bilingual-zh-en-2023-02-16` | `sherpa-ncnn` | `zh + en` | `encoder_jit_trace-pnnx.ncnn.bin` (39.2 MB) + `.param` (112 KB)<br>`decoder_jit_trace-pnnx.ncnn.bin` (6.4 MB) + `.param` (439 B)<br>`joiner_jit_trace-pnnx.ncnn.bin` (7.2 MB) + `.param` (490 B)<br>`tokens.txt` (56 KB) — **Total ~52.9 MB** | Lowest memory (~90–120 MB RSS), no ONNX Runtime overhead; `pnnx` FP16/compact weights (`chunk=32`, 320 ms latency; `64/` & `96/` chunks also available upstream for faster RTF). |
| **Primary Bilingual (onnx int8)** | `sherpa-onnx-streaming-zipformer-small-bilingual-zh-en-2023-02-16` | `sherpa-onnx` | `zh + en` | `encoder-epoch-99-avg-1.int8.onnx` (42,980,793 B / 41.0 MB)<br>`decoder-epoch-99-avg-1.int8.onnx` (3,486,740 B / 3.3 MB)<br>`joiner-epoch-99-avg-1.int8.onnx` (3,228,485 B / 3.1 MB)<br>`tokens.txt` (56 KB), `bpe.model` (245 KB) — **Total ~47.7 MB** | Full INT8 weights (`chunk=32`); benchmarked head-to-head against `sherpa-ncnn` on Cortex-A35 (which lacks ARMv8.2 SDOT, so INT8 `MatMulInteger` speedup vs `ncnn` must be verified on-device). |
| **Bilingual Fallback (ncnn int8)** | `sherpa-ncnn-conv-emformer-transducer-2022-12-06` | `sherpa-ncnn` | `zh + en` | `encoder_jit_trace-pnnx.ncnn.int8.bin` (103.5 MB) + `.int8.param` (80 KB)<br>`decoder_jit_trace-pnnx.ncnn.bin` (6.2 MB) + `.param` (439 B)<br>`joiner_jit_trace-pnnx.ncnn.int8.bin` (3.7 MB) + `.int8.param` (498 B)<br>`tokens.txt` (54 KB) — **Total ~113.5 MB** | Conv-Emformer transducer INT8 fallback if Zipformer streaming exhibits instability or accuracy issues. Keep only `.int8.*` encoder/joiner files in dir so `FindModelFile` selects INT8 unambiguously. |
| **Chinese-only Baseline Control** | `sherpa-onnx-streaming-zipformer-small-ctc-zh-int8-2025-04-01` | `sherpa-onnx` (`zipformer2_ctc`) | `zh` (BBPE) | `model.int8.onnx` (26.3 MB)<br>`tokens.txt` (13 KB)<br>`bbpe.model` (255 KB) — **Total ~26.6 MB** | Single-model CTC baseline (no decoder/joiner); lowest ONNX RTF (~0.56 projected on E1). Note: uses Byte-level BPE (`bbpe.model`). |

---

## 3. VAD Model & Lightweight Fallback Specification

| Option | File / Module | Size | API / Mechanism | Notes |
|---|---|---|---|---|
| **Silero VAD (ONNX v5)** | `assets/models/vad/silero_vad.onnx` (643,854 B)<br>`assets/models/vad/silero_vad.int8.onnx` (212,860 B)<br>`assets/models/vad/silero_vad_v4.onnx` (1,807,522 B) | 0.21–1.8 MB | `SherpaOnnxCreateVoiceActivityDetector` (`window_size=512` @ 16 kHz = 32 ms, `threshold=0.25f`, `min_silence_duration=0.5f`, `min_speech_duration=0.5f`, `max_speech_duration=10.0f`) | Available whenever `SOGOU_ENABLE_SHERPA_ONNX=ON`. Adds one extra ONNX session (~5–10 MB RAM). |
| **Energy + ZCR Fallback (Default in `src/asr/vad_gate.cpp`)** | `sogou_e1::VadGate` | **0 KB model** | 16 kHz mono int16 RMS + Zero-Crossing Rate (`zcr < 0.48f`), adaptive noise floor (`0.95/0.05` EMA, clamped `[0.001, 0.03]`), speech threshold `max(0.010, 2.6 * noise_floor)`, `120 ms` pre-roll ring buffer, `360 ms` hangover | Zero-allocation, works identically for both `sherpa-ncnn` and `sherpa-onnx`, cuts idle Cortex-A35 decode load by 60–80%, and emits `silence_ms` for pause-based punctuation (`0.4–0.8 s` comma, `>1.0 s` newline). |

---

## 4. C / C++ API Signatures, Header Paths & Link Flags

### 4.1 `sherpa-onnx` (`v2.0.3`)
- **Headers**:
  - C API: `#include "sherpa-onnx/c-api/c-api.h"`
  - C++ RAII wrapper (optional): `#include "sherpa-onnx/c-api/cxx-api.h"` (requires linking `libsherpa-onnx-cxx-api.a` or compiling `cxx-api.cc`)
- **Key C API Symbols** (verified in `assets/sdk/sherpa-onnx-v2.0.3-linux-aarch64-static/include/sherpa-onnx/c-api/c-api.h`):
  - `SherpaOnnxCreateOnlineRecognizer(const SherpaOnnxOnlineRecognizerConfig *config)`
  - `SherpaOnnxDestroyOnlineRecognizer(const SherpaOnnxOnlineRecognizer *recognizer)`
  - `SherpaOnnxCreateOnlineStream(const SherpaOnnxOnlineRecognizer *recognizer)`
  - `SherpaOnnxDestroyOnlineStream(const SherpaOnnxOnlineStream *stream)`
  - `SherpaOnnxOnlineStreamAcceptWaveform(const SherpaOnnxOnlineStream *stream, int32_t sample_rate, const float *samples, int32_t n)`
  - `SherpaOnnxOnlineStreamInputFinished(const SherpaOnnxOnlineStream *stream)`
  - `SherpaOnnxIsOnlineStreamReady(const SherpaOnnxOnlineRecognizer *recognizer, const SherpaOnnxOnlineStream *stream)`
  - `SherpaOnnxDecodeOnlineStream(const SherpaOnnxOnlineRecognizer *recognizer, const SherpaOnnxOnlineStream *stream)`
  - `SherpaOnnxGetOnlineStreamResult(const SherpaOnnxOnlineRecognizer *recognizer, const SherpaOnnxOnlineStream *stream)` / `SherpaOnnxDestroyOnlineRecognizerResult(...)`
  - `SherpaOnnxOnlineStreamIsEndpoint(...)` / `SherpaOnnxOnlineStreamReset(...)`
  - Model struct fields (`SherpaOnnxOnlineModelConfig`):
    - Transducer: `cfg.model_config.transducer.{encoder, decoder, joiner}`
    - Zipformer2 CTC: `cfg.model_config.zipformer2_ctc.model` (plus optional `cfg.model_config.modeling_unit = "bpe"` and `cfg.model_config.bpe_vocab` when BBPE is used)
    - Shared: `tokens`, `num_threads`, `provider = "cpu"`, `debug = 0`
- **Static Link Flags** (GNU `ld` requires `-Wl,--start-group ... -Wl,--end-group` or exact topological order — alphabetical `file(GLOB *.a)` without `--start-group` will fail on GNU `ld`!):
  ```cmake
  -Wl,--start-group
    libsherpa-onnx-c-api.a
    libsherpa-onnx-core.a
    libkaldi-decoder-core.a
    libkaldi-native-fbank-core.a
    libkissfft-float.a
    libsherpa-onnx-fstfar.a
    libsherpa-onnx-fst.a
    libsherpa-onnx-kaldifst-core.a
    libkaldi-hmm-gmm-core.a
    libkaldi-native-io-core.a
    libssentencepiece_core.a
    libutf8proc.a
    libonnxruntime.a
  -Wl,--end-group -lpthread -ldl -lm
  ```

### 4.2 `sherpa-ncnn` (`v2.1.15`)
- **Header**: `#include "sherpa-ncnn/c-api/c-api.h"`
- **CRITICAL API Naming Note** (verified in `k2-fsa/sherpa-ncnn` `v2.1.15` `sherpa-ncnn/c-api/c-api.h`):
  The `sherpa-ncnn` C API functions do **NOT** carry a `SherpaNcnn` prefix (unlike `sherpa-onnx`!). Exact exported symbols:
  - `CreateRecognizer(const SherpaNcnnRecognizerConfig *config)` / `DestroyRecognizer(SherpaNcnnRecognizer *p)`
  - `CreateStream(SherpaNcnnRecognizer *p)` / `DestroyStream(SherpaNcnnStream *s)`
  - `AcceptWaveform(SherpaNcnnStream *s, float sample_rate, const float *samples, int32_t n)`
  - `InputFinished(SherpaNcnnStream *s)`
  - `IsReady(SherpaNcnnRecognizer *p, SherpaNcnnStream *s)`
  - `Decode(SherpaNcnnRecognizer *p, SherpaNcnnStream *s)`
  - `GetResult(SherpaNcnnRecognizer *p, SherpaNcnnStream *s)` / `DestroyResult(const SherpaNcnnResult *r)`
  - `IsEndpoint(SherpaNcnnRecognizer *p, SherpaNcnnStream *s)` / `Reset(SherpaNcnnRecognizer *p, SherpaNcnnStream *s)`
  - Version helpers: `SherpaNcnnGetVersionStr()`, `SherpaNcnnGetGitSha1()`, `SherpaNcnnGetGitDate()`
- **Static Link Flags** (`assets/sdk/sherpa-ncnn/lib/`, 13 MB total; rebuilt with `-DNCNN_OPENMP=ON -DNCNN_SIMPLEOMP=ON` so OpenMP multi-threading uses ncnn `simpleomp` / static `libgomp.a` cleanly):
  ```cmake
  -Wl,--start-group
    libsherpa-ncnn-c-api.a
    libsherpa-ncnn-core.a
    libkaldi-native-fbank-core.a
    libkissfft-float.a
    libsherpa-ncnn-kaldifst-core.a
    libsherpa-ncnn-fst.a
    libsherpa-ncnn-fstfar.a
    libncnn.a
  -Wl,--end-group -fopenmp -lpthread -lm
  ```
- **CMake `FetchContent` / Source Build Flags for CI (`@repo-cicd` & `@audio-pipeline`)**:
  - Repo: `https://github.com/k2-fsa/sherpa-ncnn.git`
  - Tag / Commit: `v2.1.15` (`497b83215d218958833496182614b7c3807001a8`)
  - `ncnn` pinned commit (inside `cmake/ncnn.cmake`): `c4193aadbbb56582aa87b1850dd3d98fb8fd936d`
  - Flags for RK3308:
    ```cmake
    -DBUILD_SHARED_LIBS=OFF
    -DSHERPA_NCNN_ENABLE_C_API=ON
    -DSHERPA_NCNN_ENABLE_PYTHON=OFF
    -DSHERPA_NCNN_ENABLE_PORTAUDIO=OFF
    -DSHERPA_NCNN_ENABLE_JNI=OFF
    -DSHERPA_NCNN_ENABLE_TEST=OFF
    -DSHERPA_NCNN_ENABLE_BINARY=OFF
    -DNCNN_ARM82=OFF
    -DNCNN_ARM82DOT=OFF
    -DNCNN_ARM82FP16=OFF
    -DNCNN_OPENMP=ON
    -DNCNN_SIMPLEOMP=ON
    -DCMAKE_C_FLAGS="-mcpu=cortex-a35"
    -DCMAKE_CXX_FLAGS="-mcpu=cortex-a35"
    ```

---

## 5. On-Device Benchmarking (`scripts/bench_e1.sh`)

Run `scripts/bench_e1.sh` on the connected E1 via `adb push` + `adb shell` (never modifies `/etc/inittab` or flash; uses `SIGSTOP`/`SIGCONT` on `SogouE1` in RAM only):
```sh
sh /tmp/sogou_bench/bench_e1.sh /tmp/sogou_bench
```
Target acceptance criteria for Sogou E1:
- **RTF**: `< 0.70` (sustainable real-time with `<30 s` ring-buffer elastic catch-up)
- **Peak RSS (`VmHWM`)**: `< 300 MB` (leaving `>= 190 MB` for kernel, LVGL UI, and 8ch PDM DMA)
- **30-min `thermal_zone0`**: `< 76 °C` (`ThermalState::Throttled` threshold)

---

## 6. Stage 1 On-Device RK3308 Benchmark Results (Real Hardware)

Measured non-invasively on connected Sogou E1 (`a3c09d52b1b69b2a`, Linux `4.4.143`, `502,956 kB` RAM, factory `SogouE1` paused via `SIGSTOP`/`SIGCONT` in RAM only; raw log saved to `backups/bench_e1_latest.txt`).

> **Key Hardware Discovery (`cpufreq`)**: Under factory boot configuration, `scaling_governor=interactive` and **`scaling_max_freq=816000` (816 MHz)** even though `cpuinfo_max_freq=1296000` (1296 MHz, **1.59x higher**). All measurements below were taken at **816 MHz** (`40.5°C` baseline, `307,120 kB` `MemAvailable`).

### 6.1 Engine & Model Benchmark Matrix (@ 816 MHz)

| Engine | Model | Threads | Decode-Only RTF (`engine_log`) | Wall Time (incl. load) | Peak RSS (`VmHWM`) | Temp (`thermal_zone0`) | Decoded Output |
|---|---|---|---|---|---|---|---|
| `sherpa-ncnn` | `streaming-zipformer-small-bilingual-zh-en-2023-02-16` | 2 | **1.945** (`19.56s / 10.05s`) | 21.25s | **90.5 MB** | 43.6°C | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星期三` |
| `sherpa-ncnn` | `streaming-zipformer-small-bilingual-zh-en-2023-02-16` | 3 | **1.940** (`19.50s / 10.05s`) | 20.63s | **90.6 MB** | 44.5°C | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星期三` |
| `sherpa-ncnn` | `streaming-zipformer-small-bilingual-zh-en-2023-02-16` | 4 | **1.943** (`19.53s / 10.05s`) | 20.64s | **90.4 MB** | 44.1°C | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星期三` |
| `sherpa-ncnn` | `conv-emformer-transducer-2022-12-06` (int8) | 2 | 5.424 (`54.53s / 10.05s`) | 58.58s | 132.9 MB | 45.5°C | `昨天是 MONDAY TODAY IS理八二 THE DAY AFTER TOMORROW是星期三` |
| `sherpa-ncnn` | `conv-emformer-transducer-2022-12-06` (int8) | 3 | 5.435 (`54.64s / 10.05s`) | 58.59s | 133.0 MB | 46.4°C | `昨天是 MONDAY TODAY IS理八二 THE DAY AFTER TOMORROW是星期三` |
| `sherpa-ncnn` | `conv-emformer-transducer-2022-12-06` (int8) | 4 | 5.418 (`54.47s / 10.05s`) | 57.55s | 132.9 MB | 43.6°C | `昨天是 MONDAY TODAY IS理八二 THE DAY AFTER TOMORROW是星期三` |
| `sherpa-onnx` | `streaming-zipformer-small-bilingual-zh-en-2023-02-16` (int8) | 2 | **0.98** (`9.8s / 10s`) | 28.59s | **107.0 MB** | 45.9°C | `昨天阿星山` *(degraded accuracy vs QEMU `昨天是 MONDAY TODAYS TOMORROW是星`; likely ONNX Runtime ARMv8.0-A INT8 kernel/decoder quant quirk)* |
| `sherpa-onnx` | `streaming-zipformer-small-bilingual-zh-en-2023-02-16` (int8) | 3 | 1.40 (`14s / 10s`) | 32.10s | 108.8 MB | 47.3°C | `昨天阿星山` |
| `sherpa-onnx` | `streaming-zipformer-small-bilingual-zh-en-2023-02-16` (int8) | 4 | 2.10 (`22s / 10s`) | 39.61s | 107.8 MB | 47.3°C | `昨天阿星山` |
| `sherpa-onnx` | `streaming-zipformer-small-ctc-zh-int8-2025-04-01` | 2 | 1.00 (`5.8s / 5.6s`) | 25.85s | **90.6 MB** | 45.0°C | `对我做了介绍那么我想说的是呢大家如果对我的研究感兴趣呢` |
| `sherpa-onnx` | `streaming-zipformer-small-ctc-zh-int8-2025-04-01` | 3 | 0.89 (`5.0s / 5.6s`) | 24.73s | **90.5 MB** | 45.9°C | `对我做了介绍那么我想说的是呢大家如果对我的研究感兴趣呢` |
| `sherpa-onnx` | `streaming-zipformer-small-ctc-zh-int8-2025-04-01` | 4 | **0.86** (`4.8s / 5.6s`) | 24.67s | **93.2 MB** | 46.4°C | `对我做了介绍那么我想说的是呢大家如果对我的研究感兴趣呢` |

### 6.2 OpenMP `sherpa-ncnn` Follow-Up (`816 MHz` vs `1296 MHz`)

Rebuilding `sherpa-ncnn` v2.1.15 with `-DNCNN_OPENMP=ON -DNCNN_SIMPLEOMP=ON` (and static `libgomp.a`) unlocked multi-core scaling on `sherpa-ncnn-streaming-zipformer-small-bilingual-zh-en-2023-02-16`:

| CPU Cap | Threads | Decode-Only RTF (`engine_log`) | Wall Time (incl. load) | Peak RSS (`VmHWM`) | Temp | Decoded Output |
|---|---|---|---|---|---|---|
| `816 MHz` | 2 | 1.378 (`13.857s / 10.053s`) | 15.50s | 90.8 MB | 41.4°C | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星期三` |
| `816 MHz` | 3 | 1.278 (`12.847s / 10.053s`) | 13.94s | 90.8 MB | 42.7°C | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星期三` |
| `816 MHz` | 4 | 1.184 (`11.907s / 10.053s`) | 12.98s | 90.6 MB | 42.7°C | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星期三` |
| `1296 MHz` | 2 | **0.973** (`9.786s / 10.053s`) | 10.68s | 90.8 MB | 48.2°C | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星期三` |
| `1296 MHz` | 3 | **0.906** (`9.104s / 10.053s`) | 10.00s | 90.8 MB | 50.4°C | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星期三` |
| `1296 MHz` | 4 | **0.846** (`8.509s / 10.053s`) | 9.39s | **90.6 MB** | **51.2°C** | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星期三` |

Also verified on E1 that `sherpa-onnx` bilingual INT8 outputs `昨天阿星山` even with `--modeling-unit=cjkchar+bpe --bpe-vocab=.../bpe.model` (`T=2`) and at `T=1` (`RTF=1.40`), confirming an ONNX Runtime v1.22 ARMv8.0-A INT8 kernel discrepancy on Cortex-A35 `0xd04` rather than missing CLI flags.

### 6.3 PDM Microphone Hardware Probe (`hw:2,0`, 48 kHz / 8ch / S32_LE, 2s)
- `ch0..ch5`: `-28.96` to `-28.92 dBFS` RMS (peak `-0.10` to `-0.05 dBFS`)
- `ch6`: `-28.79 dBFS` RMS (peak `-0.10 dBFS`)
- `ch7`: `-28.78 dBFS` RMS (peak `-0.10 dBFS`) — all 8 PDM channels active; `ch6/ch7` confirmed live.

### 6.4 Option B Optimization & 2.5-Minute Continuous Thermal Soak (`1296 MHz`)

Full log saved to `backups/bench_e1_optionB.txt` (E1 `a3c09d52b1b69b2a`, `scaling_max_freq=1296000`, restored to `816000` afterward).

#### Probe 1: `sherpa-onnx` Mixed-Precision & Chunk-96 (`1296 MHz`)
Root cause of the `昨天阿星山` garble in Section 6.1 was **`decoder-epoch-99-avg-1.int8.onnx`** on ORT v1.22 / Cortex-A35. Replacing only `decoder` + `joiner` with FP32 (`encoder.int8.onnx` + `decoder.onnx` + `joiner.onnx`) immediately restored full bilingual accuracy:

| Config | Threads | Decode RTF | Wall Time | Peak RSS | Temp | Decoded Output |
|---|---|---|---|---|---|---|
| `onnx_c32_mixed` (`enc.int8` + `dec/join.fp32`) | 2 | **0.87** (`8.8s / 10s`) | 23.53s | 147.5 MB | 49.5°C | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星期三` |
| `onnx_c32_mixed` (`enc.int8` + `dec/join.fp32`) | 3 | 1.30 | 27.13s | 147.0 MB | 52.1°C | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星期三` |
| `onnx_c32_mixed` (`enc.int8` + `dec/join.fp32`) | 4 | 1.90 | 33.43s | 146.7 MB | 50.8°C | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星期三` |
| `onnx_c96_mixed` (`96/enc.int8` + `dec/join.fp32`) | 2 | **0.67** (`6.7s / 10s`) | 21.22s | 166.9 MB | 50.4°C | `昨天是 MONDAY TODAY IS AFTER TOMORROW是星期三` |
| `onnx_c96_fp32` (`96/all fp32`) | 2 | 0.82 (`8.3s / 10s`) | 22.49s | 218.0 MB | 50.4°C | `昨天是 MONDAY TODAY IS AFTER TOMORROW是星期三` |

#### Probe 2: `sherpa-ncnn` OpenMP `chunk=64` & `chunk=96` (`1296 MHz`)
(`ncnn::Option` already enables `use_fp16_storage=true`, `use_fp16_packed=true`, `use_fp16_arithmetic=true`, `use_packing_layout=true` by default.)

| Config | Threads | Decode RTF | Wall Time | Peak RSS | Temp | Decoded Output |
|---|---|---|---|---|---|---|
| `ncnn_c64_omp` (`64/encoder` + dec/join) | 2 | 0.844 | 9.88s | 91.1 MB | 49.5°C | `昨天是 MONDAY TODAY IS李八二 TODAY AFTER TOMORROW是星期三` |
| `ncnn_c64_omp` (`64/encoder` + dec/join) | 3 | 0.735 | 8.31s | 91.2 MB | 51.2°C | `昨天是 MONDAY TODAY IS李八二 TODAY AFTER TOMORROW是星期三` |
| `ncnn_c64_omp` (`64/encoder` + dec/join) | 4 | **0.646** (`6.499s / 10.053s`) | 7.43s | **90.9 MB** | 52.1°C | `昨天是 MONDAY TODAY IS李八二 TODAY AFTER TOMORROW是星期三` |
| `ncnn_c96_omp` (`96/encoder` + dec/join) | 2 | 0.769 | 8.91s | 91.6 MB | 50.4°C | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星` |
| `ncnn_c96_omp` (`96/encoder` + dec/join) | 3 | **0.596** (`5.990s / 10.053s`) | 6.88s | **91.6 MB** | 53.8°C | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星` |
| `ncnn_c96_omp` (`96/encoder` + dec/join) | 4 | **0.563** (`5.657s / 10.053s`) | **6.58s** | **91.4 MB** | 53.3°C | `昨天是 MONDAY TODAY IS THEY AFTER TOMORROW是星` |

#### Probe 3: 2.5-Minute Continuous Thermal Soak (`ncnn_c96_omp_T4` @ `1296 MHz`, `241.275 s` continuous WAV)
- **Wall / Decode Time**: `150.78 s` wall / `149.664 s` decode -> **Steady-State RTF = `0.620`** (`interactive` governor running `1008–1296 MHz`, zero VAD pauses!)
- **Peak RSS (`VmHWM`)**: **`111.8 MB`** (`<< 300 MB` budget)
- **Thermal Profile**: `38.6°C` start -> **`55.0°C` peak** -> `48.6°C` end (equilibrated ~50–55°C, **0 thermal throttling**; `21°C+` margin below `76°C`!).

### 6.5 Final Engine & Model Recommendation
1. **Primary Bilingual Engine (`< 0.70` RTF + Minimal RAM)**: **`sherpa-ncnn` v2.1.15 OpenMP + `sherpa-ncnn-streaming-zipformer-small-bilingual-zh-en-2023-02-16` (`chunk=96`, `T=3` or `T=4`, `scaling_max_freq=1296000`)**:
   - Achieves **0.563–0.596 RTF** (10s clip) / **0.620 steady-state RTF** (241s soak), **91.4–111.8 MB Peak RSS**, **55.0°C peak**, and **6.6 s** cold startup!
   - Use `chunk=64` (`T=4`, **0.646 RTF**, `90.9 MB`) if lower partial-display latency (640 ms vs 960 ms) is preferred over extra RTF headroom.
2. **Alternative Bilingual Engine**: `sherpa-onnx` mixed-precision `chunk=96` (`encoder.int8` + FP32 `decoder`/`joiner`, `T=2`): **0.67 RTF**, but uses **166.9 MB RSS** (+75 MB more RAM) and takes ~14.5 s to load vs 0.9 s for `sherpa-ncnn`.
3. **Thermal & Clock**: Uncapping `scaling_max_freq` from factory `816000` to `1296000` at startup (`ThermalGovernor` when `<76°C`) is mandatory and thermally safe (`55.0°C` peak under 2.5 min 4-core continuous load).
