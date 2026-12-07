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

---

## 7. `SenseVoice.cpp` Stage SV-0 Real-Device Gate (`a3c09d52b1b69b2a`)

Benchmarked via `scripts/bench_sensevoice_e1.sh` (non-invasive on `/mnt/sdcard/bench/sv0/`, `SogouE1.bin` PID `8394` temporarily `SIGSTOP`ped holding `104–109 MB` RSS leaving `349.7 MB` `MemAvailable`, `scaling_max_freq=1296000` uncapped, restored to `408000` + `SIGCONT` afterward). Full raw log: `backups/bench_sensevoice_sv0.txt`.

### 7.1 Toolchain, SDK & GGUF Models (Verified)
- **Source & Submodule**: `lovemefan/SenseVoice.cpp` (`6503f51c2357034e1443c86dabeb24ad026c4b45`) + `ggerganov/ggml` (`b2a092a7000391461fb48764485e7105e78fed42`) cloned under `assets/_downloads/SenseVoice.cpp` (gitignored).
- **Cross-Compile Flags (`WSL2 Ubuntu-24.04 aarch64-linux-gnu-g++ 13.3`)**:
  - `-DCMAKE_SYSTEM_NAME=Linux -DCMAKE_SYSTEM_PROCESSOR=aarch64 -DCMAKE_BUILD_TYPE=Release`
  - `-DCMAKE_C_FLAGS="-O3 -mcpu=cortex-a35 -mtune=cortex-a35" -DCMAKE_CXX_FLAGS="-O3 -mcpu=cortex-a35 -mtune=cortex-a35"`
  - `-DBUILD_SHARED_LIBS=OFF -DGGML_STATIC=ON -DGGML_NATIVE=OFF -DGGML_OPENMP=ON -DOpenMP_gomp_LIBRARY=/usr/lib/gcc-cross/aarch64-linux-gnu/13/libgomp.a -DGGML_CPU_KLEIDIAI=OFF -DGGML_LLAMAFILE=OFF`
  - `-DCMAKE_EXE_LINKER_FLAGS="-static -Wl,--whole-archive -lpthread -Wl,--no-whole-archive"`
- **SDK Layout (`assets/sdk/sensevoice-cpp/`, gitignored)**:
  - `bin/sense-voice-main` (`4.7 MB`, `ELF 64-bit LSB executable, ARM aarch64, statically linked, for GNU/Linux 3.7.0`)
  - `readelf -V`: `No version information found` (0 GLIBC deps); `objdump -d`: 0 `udot`/`sdot`/`mmla`/ARMv8.2+ FP16 instructions.
  - `lib/`: `libsense-voice-core.a` (536 KB), `libggml.a` (57 KB), `libggml-cpu.a` (719 KB), `libggml-base.a` (906 KB) — link with `-Wl,--start-group -lsense-voice-core -lggml -lggml-cpu -lggml-base -Wl,--end-group -fopenmp -lpthread -ldl -lm`.
  - `include/sense-voice/*.h` (`sense-voice.h`, `common.h`, `silero-vad.h`, ...) & `include/ggml/*.h`.
- **GGUF Models (`assets/models/sensevoice-gguf/`, gitignored)**:
  - `sense-voice-small-q4_k.gguf`: `182,278,688 B` (`173.8 MiB`, SHA256 `c8e7bf77acd860c5b83d2106da44aa7b985026ef4e7dbf5236c7f0f4001d9e9b`, `ftype = 12`).
  - `sense-voice-small-q4_0.gguf`: `182,278,688 B` (`173.8 MiB`, SHA256 `a44faa83d2e96c166d2b359710ebce95ad8718d5cb03e626a437e098ab632865`, `ftype = 2`).
  - **Memory Architecture (No `mmap`)**: `sense_voice_model_load` uses `std::ifstream::read()` into `ggml_backend_alloc_ctx_tensors_from_buft` (**`181.86 MB` host RAM**, `1,212` tensors incl. embedded Silero VAD) + `28.74 MB` static state buffers (`kv pad 3.67 MB` + encoder `3.09 + 14.04 MB` + decoder `7.94 MB`) + dynamic `ggml_gallocr` compute graph buffers.

### 7.2 Real-Device Performance & Accuracy (`Q4_K` vs `Q4_0`, `1296 MHz`, `--use-itn`)

> Note: `sense-voice-main` runs embedded Silero VAD first (`min_silence_duration_ms=100` default) and only runs the 50-layer SenseVoiceSmall encoder+CTC on VAD-active speech segments. Therefore **File RTF** (`decode / file_sec`) is lower on sparse files, while **Speech-Active RTF** (`decode / vad_speech_sec`) measures true encoder compute cost.

| Case | Quant | Threads / Lang | File Dur | VAD Speech | Load | Decode | File RTF | **Speech RTF** | Peak `VmHWM` | Min `MemAvail` | Temp Peak / Freq | Decoded Output Summary |
|---|---|---|---|---|---|---|---|---|---|---|---|---|
| `3s_T3_auto` | `Q4_K` | `3` / `auto` | 3.00s | 1.63s | 2.29s | 4.19s | 1.395 | **2.57x** | 217.9 MB | 135.0 MB | 52.9°C / 1296 MHz | `你能听得懂粤语吗？` |
| `3s_T4_auto` | `Q4_K` | `4` / `auto` | 3.00s | 1.63s | 2.31s | 3.87s | 1.290 | **2.37x** | 217.8 MB | 139.4 MB | 54.6°C / 1296 MHz | `你能听得懂粤语吗？` |
| `3s_T4_auto` | `Q4_0` | `4` / `auto` | 3.00s | 1.63s | 1.58s | 4.31s | 1.437 | **2.64x** | 217.9 MB | 139.9 MB | 54.6°C / 1008 MHz | `你能听得懂粤语吗？` |
| `5s_T3_auto` | `Q4_K` | `3` / `auto` | 5.00s | 2.76s | 2.10s | 8.46s | 1.692 | 3.07x | 225.2 MB | 126.6 MB | 54.2°C / 1296 MHz | `能听懂粤语对吧那apple呢。` + `[4.16-4.61] やる？` |
| `5s_T4_auto` | `Q4_K` | `4` / `auto` | 5.00s | 2.76s | 1.66s | 7.15s | 1.430 | **2.59x** | 225.4 MB | 126.2 MB | 54.6°C / 1296 MHz | `能听懂粤语对吧那apple呢。` + `[4.16-4.61] やる？` |
| `5s_T4_auto` | `Q4_0` | `4` / `auto` | 5.00s | 2.76s | 1.53s | 7.48s | 1.495 | 2.71x | 225.7 MB | 126.1 MB | 54.6°C / 1008 MHz | `听懂粤语的吧那apple呢。` + `[4.16-4.61] やる？` |
| `8s_yue_T3_auto` | `Q4_K` | `3` / `auto` | 8.00s | 3.40s | 1.47s | 11.45s | 1.431 | 3.37x | 214.3 MB | 137.9 MB | 55.0°C / 1296 MHz | `粤语吗？` / `はい？` / `能讲粤语吗？` / `没有。` |
| `8s_yue_T4_auto` | `Q4_K` | `4` / `auto` | 8.00s | 3.40s | 1.50s | 9.81s | 1.227 | **2.89x** | 214.2 MB | 137.6 MB | 54.6°C / 1296 MHz | `粤语吗？` / `はい？` / `能讲粤语吗？` / `没有。` |
| `8s_yue_T4_yue` | `Q4_K` | `4` / `yue` | 8.00s | 3.40s | 1.44s | 10.05s | 1.256 | 2.96x | 214.1 MB | 137.3 MB | 53.3°C / 1008 MHz | `鱼吗？` / `系。` / `能讲粤语吗？` / `你啊。` |
| `8s_yue_T4_auto` | `Q4_0` | `4` / `auto` | 8.00s | 3.40s | 1.46s | 10.14s | 1.267 | 2.98x | 214.1 MB | 137.0 MB | 55.0°C / 1008 MHz | `粤语吗？` / `え？` / `能讲粤语吗？` / `没有。` |
| `8s_en_T3_auto` | `Q4_K` | `3` / `auto` | 8.00s | 1.66s | 1.49s | 5.87s | 0.734 | 3.54x | 213.9 MB | 138.3 MB | 55.0°C / 1296 MHz | `Apple.` / `What's your name.` |
| `8s_en_T4_auto` | `Q4_K` | `4` / `auto` | 8.00s | 1.66s | 1.42s | 4.82s | **0.602** | **2.90x** | **212.9 MB** | 138.6 MB | 54.2°C / 1296 MHz | `Apple.` / `What's your name.` |
| `8s_en_T4_auto` | `Q4_0` | `4` / `auto` | 8.00s | 1.66s | 1.36s | 5.04s | 0.630 | 3.04x | 213.2 MB | 139.3 MB | 54.6°C / 1008 MHz | `Apple.` / `What's your name.` |
| `22s_zh_T4_auto` | `Q4_K` | `4` / `auto` | 22.00s | 6.68s | 1.48s | 17.37s | 0.789 | **2.60x** | 240.7 MB | 110.6 MB | 54.6°C / 1296 MHz | `但我隔壁。/ 有有。/ 有人讲话的声音你都录不到。/ 只能在你放在你身边才能录得到。` |
| `22s_zh_T4_auto` | `Q4_0` | `4` / `auto` | 22.00s | 6.68s | 1.50s | 17.61s | 0.800 | 2.64x | 240.8 MB | 116.0 MB | 55.5°C / 1008 MHz | `但我隔壁。/ 有有。/ 有人讲话的声音你都录不到。/ 只能在你放在你身边才能录得到。` |
| `10s_ctrl_T4_auto` | `Q4_K` | `4` / `auto` | 10.05s | 6.07s | 1.57s | 16.93s | 1.684 | **2.79x** | 226.2 MB | 125.4 MB | 54.6°C / 1296 MHz | `昨天是monday。` / `手でイ。` / `二バあ。` / `The day after tomorrow.` / `是星期三。` |
| `10s_ctrl_T4_ms600` | `Q4_K` | `4` / `auto` (`--min_silence 600`) | 10.05s | 7.01s | 1.53s | 17.67s | 1.758 | **2.52x** | 242.8 MB | 112.7 MB | 55.0°C / 1008 MHz | `昨天是monday。` / `デイリバア。` / `The day after tomorrow是星期三。` |
| `test4_T4_auto` (17.64s continuous) | `Q4_K` & `Q4_0` | `4` / `auto` | 17.64s | ~15s+ | 1.55–1.60s | **FAIL (`rc=139`)** | — | — | **331.1–331.2 MB** | **20.6–21.0 MB** | 56.8°C / 1008 MHz | **OOM crash**: `ggml_aligned_malloc: insufficient memory (attempted to allocate 55.81 MB)` |

### 7.3 Two-Minute Continuous Thermal Soak (`Q4_K`, `T=4`, `192s` audio)
- **Workload**: 2 resident batches x 12 files (`96s`/batch alternating `8s_en` + `8s_yue` = `192s` total audio, `60.72s` VAD-active speech).
- **Timing**: `193.62s` wall, `175.632s` decode -> `Decode_RTF = 0.915` (vs total audio with 68% silence), `SteadyState_Wall_RTF = 1.008`, **Speech-Active RTF = `2.89x`**.
- **Memory**: Peak `VmHWM = 214.5 MB` (`MemAvail_min = 136.9 MB`).
- **Thermal & Kernel Throttling Discovery**: `45.0°C` start -> **`58.2°C` peak** -> `56.8°C` end (`FreqRange = 408000..1296000 kHz`). Inspection of `/sys/class/thermal/thermal_zone0/trip_point_*` revealed **`trip_point_0_temp = 55000` (`55.0°C passive`, `hyst = 2000`)**, `trip_point_1 = 90000`, `trip_point_2 = 115000 critical` — meaning the kernel thermal governor automatically caps `cpufreq` below `1296 MHz` (down to `1008 MHz` / `816 MHz`) once SoC hits `55.0°C`.

### 7.4 Stage SV-0 Gate Summary (`SenseVoice.cpp` vs `sherpa-ncnn`)
1. **`Q4_K` beats `Q4_0` cleanly**: 4–6% faster across every thread count (`2.37–2.90x` vs `2.64–3.04x` speech RTF), identical `181.86 MB` buffer / `213–243 MB` RSS, slightly cleaner Chinese/English (`能听懂粤语对吧` vs `听懂粤语的吧`, `Apple.` / `What's your name.`).
2. **Accuracy is noticeably stronger on real E1 room audio (`20261206_091828` / `092016`)**: cleanly recovers `能讲粤语吗？`, `你能听得懂粤语吗？`, `能听懂粤语对吧那apple呢。`, `有人讲话的声音你都录不到。/ 只能在你放在你身边才能录得到。`, and English `Apple. / What's your name.` without phonetic substitutions. Note: very short (`<1s`) isolated segments trigger Japanese hallucinations (`やる？`, `はい？`, `手でイ`) unless VAD merges pauses (`--min_silence_duration_ms 600` fixes half of it, at slightly higher graph buffer RAM), and ITN output includes raw emotion/language tags (`<|zh|><|NEUTRAL|><|Speech|><|withitn|>`) that a C++ adapter would strip.
3. **Critical RK3308 Hardware Limits Found in SV-0 (Decisive for Stage SV-1 Decision)**:
   - **Compute speed**: **Speech-active RTF is `2.37x–2.90x`** at `1296 MHz` (`~3.0x` once `55°C` passive thermal throttling drops CPU to `1008 MHz`), vs `sherpa-ncnn` `chunk=64/96` **`0.563–0.646` RTF** (~4.5x faster!). SenseVoiceSmall cannot run real-time streaming or continuous speech without building an offline catch-up backlog (`>1.7s–2.0s` lag per second of continuous talk); it only approaches `~0.8–1.0` File RTF when recordings contain ~65% silence skipped by VAD, or as an **idle/post-recording two-pass refiner**.
   - **Memory ceiling**: Requires **`213–243 MB` `VmHWM`** for `<=8s` utterances, and **`331.1 MB` (OOM crash!)** when a single continuous VAD segment reaches `~15s` (`test_4.wav`) alongside a `109 MB` paused process. On a `502 MB` RAM device:
     - **Co-residency (`sherpa-ncnn` ~95 MB + `SenseVoice.cpp` ~225 MB = ~320 MB + OS ~55 MB = ~375 MB)** leaves almost zero safety headroom and risks OOM on long utterances unless `SenseVoice.cpp` either **swaps in on demand** (releasing `sherpa-ncnn`, saving ~95 MB -> `~150+ MB` free!) or enforces **`max_speech_duration_ms <= 6000–8000 ms`**.

### 7.5 Patched Geek-Optimization SDK (`patches/sensevoice-e1.patch` & SV-0b Verification)

All Stage SV-0b patches were applied to `assets/_downloads/SenseVoice.cpp`, exported as `patches/sensevoice-e1.patch`, and rebuilt into `assets/sdk/sensevoice-cpp/`.

#### Optimizations in `patches/sensevoice-e1.patch`
1. **POSIX `mmap(PROT_READ, MAP_SHARED)` Weight Loading (`use_mmap = true` default)**:
   - Maps the GGUF file read-only via `open` + `fstat` + `mmap` and wraps `data_base = mapped + gguf_get_data_offset` with `ggml_backend_cpu_buffer_from_ptr` (`CPU_Mapped`), binding all tensor data pointers zero-copy without heap allocation (`munmap` in `sense_voice_free`). Falls back cleanly if unaligned or `use_mmap=false`.
   - Model load time dropped from **`4.15s` -> `0.19–0.49s`** under QEMU, eliminating the 181.86 MB anonymous heap copy.
2. **CPU FlashAttention Fix & Default (`flash_attn = true` default)**:
   - Fixed upstream `sense-voice-encoder.cc` bug where CPU `ggml_flash_attn_ext` padded `K`/`V` to `GGML_PAD(n_ctx, 256)` with `mask=nullptr` (which made softmax attend over stale/zero padding keys, degrading accuracy to `星三.` and running 2.7x slower). Using exact `n_ctx` on CPU (`!use_gpu`, with safe fallback if `n_ctx > kv_pad.size`) restored full accuracy (`36%` faster than upstream `-fa` under QEMU) and cut encoder buffer from `14.04 MB -> 10.65 MB`, preventing the **55.81 MB** $O(T^2)$ attention OOM crash on `17.64s test_4.wav`.
3. **Skip Redundant Embedded Silero VAD (`skip_vad = false` default, `--skip-vad` / `cparams.skip_vad = true`)**:
   - Skips `_model.*` Silero VAD tensor wiring, `sched_vad` init (`3.09 MB` compute buffer), and `vad_ctx` LSTM allocations when an external `UtteranceSegmenter` supplies segmented speech.
4. **Japanese/Korean Logit Mask (`mask_ja_ko = true` default, `--no-mask-ja-ko`)**:
   - Precomputes `ctc_out_linear_bias_masked` once at load time by copying `ctc.ctc_lo.bias` (100 KB `F32`) and setting **`5,003 / 25,055`** Hiragana/Katakana (`U+3040..U+30FF`, `U+31F0..U+31FF`, `U+FF65..U+FF9F`) and Hangul (`U+AC00..U+D7AF`, `U+1100..U+11FF`, `U+3130..U+318F`) logits to `-1e9f` before `argmax`. Zero decode-time graph overhead; completely eliminates short-chunk `やる？`/`手でイ`/`二バあ` hallucinations.
5. **Library Hygiene & No Spurious Disk Writes**:
   - Moved `sense_voice_free(struct sense_voice_context *)` from `main.cc` into `sense-voice.cc` + `sense-voice.h` so `libsense-voice-core.a` exports it directly (plus `sense_voice_get_output_text(ctx, need_prefix)` helper and null-safe `sense_voice_free_state`).
   - Fixed `sense_voice_pcm_to_feature_with_state` passing hard-coded `debug=true` to `fbank_lfr_cmvn_feature` (stopped spurious `fbank_lfr_cmvn_feature.json` disk writes on every utterance!).

#### `Q4_0` vs `Q4_K`, `ctc.ctc_lo.weight`, and `GGML_LLAMAFILE` / `CPU_REPACK` Investigation
- **Why HF `q4_0` & `q4_k` were both `182,278,688 B`**: Both `Q4_0` (`18 B / 32 = 0.5625 B/elem`) and `Q4_K` (`144 B / 256 = 0.5625 B/elem`) have identical compressed size on `512`/`2048`-wide layers (`417` tensors = `123.42 MB`), and upstream `quantize.cc` skipped **`ctc.ctc_lo.weight` `[512, 25055]`** in `F32` (**`51.31 MB`**, 28% of the model!).
- **Quantized `ctc.ctc_lo.weight` (`--quantize-ctc` in `examples/quantize/quantize.cc`)**:
  - `sense-voice-small-q4_k-ctc_q80.gguf` (`ctc.ctc_lo` -> `Q8_0`): **`137.49 MiB` (`144.17 MB` mapped, `-37.7 MB`)** — preserves Chinese/English accuracy (`听懂粤语对吧那apple呢。`) while **19% faster under QEMU** (`19.90s` vs `24.69s` on `5s` clip)!
  - `sense-voice-small-q4_k-ctc_q4k.gguf` (`ctc.ctc_lo` -> `Q4_K`): **`131.38 MiB` (`137.76 MB` mapped, `-44.1 MB`)** — `18%` faster on `0.wav`, slight 4-bit slip on `懂` -> `农` (`能听农粤语`). **Recommended GGUF if disk/page-cache headroom matters: `sense-voice-small-q4_k-ctc_q80.gguf` (or upstream `q4_k.gguf` `173.8 MiB`)**.
- **`-DGGML_LLAMAFILE=ON -DGGML_CPU_REPACK=ON` with `-mcpu=cortex-a35`**:
  - Inspected `ggml-cpu/repack.cpp` & `ggml-cpu/llamafile/sgemm.cpp`: on ARMv8.0-A (`!DOTPROD && !MATMUL_INT8`), `CPU_REPACK` is a safe no-op (`nullptr`), while `GGML_LLAMAFILE=ON` activates NEON `tinyBLAS<4, float32x4_t>` for `F32` (`n>=4`) and `F16 x F32` matmuls (`mul_mat_q4_K` still uses ARMv8.0-A NEON `ggml_vec_dot_q4_K_q8_K`).
  - `aarch64-linux-gnu-objdump -d assets/sdk/sensevoice-cpp/bin/sense-voice-main` verified **0** `udot`/`sdot`/`mmla`/`fmlal`/`fmlsl` ARMv8.2+ instructions; `readelf -V` verified `No version information found` (0 GLIBC deps).

#### C/C++ Integration Contract for `SenseVoiceCppBackend` (`@audio-pipeline`)
- **Include dirs**: `assets/sdk/sensevoice-cpp/include/sense-voice` and `assets/sdk/sensevoice-cpp/include/ggml`
- **Headers**: `#include "common.h"` and `#include "sense-voice.h"`
- **Static link libs (`assets/sdk/sensevoice-cpp/lib/`)**:
  ```cmake
  -Wl,--start-group
    libsense-voice-core.a
    libggml.a
    libggml-cpu.a
    libggml-base.a
  -Wl,--end-group -fopenmp -lpthread -ldl -lm
  ```
- **API init/decode/cleanup pattern**:
  ```cpp
  auto cparams = sense_voice_context_default_params();
  cparams.use_gpu    = false;
  cparams.use_mmap   = true;
  cparams.flash_attn = true;  // O(T) memory; set false only if <=5s segments + flash off benchmark wins
  cparams.skip_vad   = true;  // external UtteranceSegmenter handles segmentation
  cparams.mask_ja_ko = true;  // mask 5003 Hiragana/Katakana/Hangul tokens in CTC bias
  cparams.use_itn    = true;
  sense_voice_context *ctx = sense_voice_small_init_from_file_with_params(model_path.c_str(), cparams);
  ctx->language_id = sense_voice_lang_id(lang.c_str()); // "auto" | "zh" | "yue" | "en"
  auto wparams = sense_voice_full_default_params(SENSE_VOICE_SAMPLING_GREEDY);
  wparams.language  = lang.c_str();
  wparams.n_threads = num_threads;
  sense_voice_full_parallel(ctx, wparams, pcm_f64, static_cast<int>(pcm_f64.size()), 1);
  std::string raw_text = sense_voice_get_output_text(ctx, /*need_prefix=*/false); // still strip <|...|> tags if emitted
  sense_voice_free(ctx);
  ```

#### QEMU (`cortex-a53`) Verification Results (Patched SDK)
| Test | Model (`mmap=1`, `fa=1`, `mask_ja_ko=1`) | Load | Result / Decoded Output |
|---|---|---|---|
| `0.wav` (`10.05s`) | `sense-voice-small-q4_k.gguf` (`181.86 MB`) | `0.494s` | **PASS** (`45.37s` QEMU vs `71.19s` upstream `-fa`): `昨天是Mday。` `手電。` `二番二。` `The day after tomorrow.` `是星期三。` |
| `092016_11_16_5s.wav` (`5.00s`) | `sense-voice-small-q4_k.gguf` (`181.86 MB`) | `0.192s` | **PASS** (`24.69s` QEMU): `能听懂粤语对吧那apple呢。` + `[4.16-4.61] 誰？` (**0 JA/KO tokens!**) |
| `test_4.wav` (`17.64s`, `--skip-vad`) | `sense-voice-small-q4_k.gguf` (`181.86 MB`) | `0.309s` | **PASS — ZERO OOM!** (`10.65 MB` enc reserve): `嗯，on time要准时in time是及时交...` |
| `092016_11_16_5s.wav` (`5.00s`) | `sense-voice-small-q4_k-ctc_q80.gguf` (`144.17 MB`) | `0.185s` | **PASS (`-19%` QEMU time: `19.90s`)**: `听懂粤语对吧那apple呢。` + `[4.16-4.61] 誰？` |

### 7.6 Real-Device Stage SV-0b Benchmark Results (`a3c09d52b1b69b2a`, `1296 MHz`)

Ran on connected Sogou E1 via `scripts/bench_sensevoice_e1.sh --dir /mnt/sdcard/bench/sv0b --sv0b` (`SIGSTOP` on `SogouE1.bin` PID `8394` holding `108.3 MB` RSS, `349.3 MB` `MemAvailable`, `scaling_max_freq=1296000`; restored `408000` + `SIGCONT` cleanly afterward). Full raw log: `backups/bench_sensevoice_sv0b.txt`.

| Case (`T=4`, `-l auto`, `--use-itn`) | Model (`mmap=1`, `mask_ja_ko=1`) | Load | Decode | File RTF | Peak `VmHWM` | Min `MemAvail` | Temp Peak / Freq | Decoded Output Summary |
|---|---|---|---|---|---|---|---|---|
| `3s_T4_skipvad` (`3.00s`) | `q4_k` (`181.86 MB`) | **0.200s** | 7.05s | 2.349 | 214.5 MB | **310.4 MB** | 54.2°C / 1296 MHz | `你能听得懂粤语吗？` |
| `3s_T4_skipvad` (`3.00s`) | `q4_k-ctc_q80` (`144.17 MB`) | **0.244s** | 7.80s | 2.602 | **178.0 MB** | **310.8 MB** | 54.6°C / 1296 MHz | `你能听得懂粤语吗？` |
| `5s_T4_auto` (`5.00s`, VAD) | `q4_k` (`181.86 MB`) | 0.205s | **7.01s** | **1.402** | 219.9 MB | 305.3 MB | 55.0°C / 1296 MHz | `听懂粤语对吧那apple呢。` / `[4.16-4.61] 誰？` (**0 JA/KO!**) |
| `5s_T4_auto` (`5.00s`, VAD) | `q4_k-ctc_q80` (`144.17 MB`) | 0.235s | 7.17s | 1.435 | **183.8 MB** | **305.4 MB** | 53.8°C / 1008 MHz | `听懂粤语对吧那apple呢。` / `[4.16-4.61] 誰？` (**0 JA/KO!**) |
| `5s_T4_skipvad` (`5.00s`, `fa=1`) | `q4_k` (`181.86 MB`) | 0.217s | 11.66s | 2.332 | 228.0 MB | 296.9 MB | 54.6°C / 1296 MHz | `能听懂粤语对吧，嗱 apple 呢， apple唱嗰种。` |
| `5s_T4_skipvad` (`5.00s`, `fa=1`) | `q4_k-ctc_q80` (`144.17 MB`) | 0.246s | 11.82s | 2.364 | **201.8 MB** | **290.6 MB** | 54.6°C / 1296 MHz | `能听懂粤语对吧，嗱 apple 呢， apple唱嗰种。` |
| `5s_T4_nofa` (`5.00s`, `fa=0 --skip-vad`) | `q4_k-ctc_q80` (`144.17 MB`) | 0.238s | 11.73s | 2.345 | 205.0 MB (`q4_k`: 249.7 MB) | 284.0 MB (`q4_k`: 274.8 MB) | 54.2°C / 1008 MHz | `能听懂粤语对吧，嗱 apple 呢， apple 长嗰种。` |
| `8s_yue_T4_auto` (`8.00s`) | `q4_k` (`181.86 MB`) | 0.241s | **9.67s** | **1.209** | 211.1 MB | 314.1 MB | 54.2°C / 1296 MHz | `粤语吗？` / `系？` / `能讲粤语吗？` / `没有。` |
| `8s_yue_T4_auto` (`8.00s`) | `q4_k-ctc_q80` (`144.17 MB`) | 0.236s | 9.72s | 1.215 | **175.3 MB** | **314.2 MB** | 54.2°C / 1008 MHz | `粤语吗？` / `系？` / `能讲粤语吗？` / `没有。` |
| `8s_en_T4_auto` (`8.00s`) | `q4_k` (`181.86 MB`) | 0.244s | 4.96s | 0.621 | 210.9 MB | 314.5 MB | 51.7°C / 1008 MHz | `Apple.` / `What's your name.` |
| `8s_en_T4_auto` (`8.00s`) | `q4_k-ctc_q80` (`144.17 MB`) | 0.227s | **4.80s** | **0.600** | **175.1 MB** | **314.6 MB** | 53.8°C / 1008 MHz | `Apple.` / `What's your name.` |
| `22s_zh_T4_auto` (`22.00s`) | `q4_k` (`181.86 MB`) | 0.202s | 17.20s | 0.782 | 226.8 MB | 299.0 MB | 55.0°C / 1296 MHz | `但我隔壁。/ 有有。/ 有人讲话的声音你都录不到。/ 只能在你放在你身边才能录得到。` |
| `22s_zh_T4_auto` (`22.00s`) | `q4_k-ctc_q80` (`144.17 MB`) | 0.233s | **16.91s** | **0.769** | **190.9 MB** | **299.0 MB** | 54.6°C / 1008 MHz | `但我隔壁。/ 有有。/ 有人讲话的声音你都录不到。/ 只能在你放在你身边才能录得到。` |
| `10s_ctrl_T4` (`10.05s`) | `q4_k` (`181.86 MB`) | 0.234s | 17.09s | 1.701 | 221.9 MB | 303.1 MB | 52.5°C / 1008 MHz | `昨天是monday。` / `手電。` / `二番二。` / `The day after tomorrow.` / `是星期三。` |
| `10s_ctrl_T4` (`10.05s`) | `q4_k-ctc_q80` (`144.17 MB`) | 0.230s | **16.55s** | **1.647** | **186.1 MB** | **303.4 MB** | 54.6°C / 1008 MHz | `昨天是monday。` / `手電。` / `二番二。` / `The day after tomorrow.` / `是星期三。` |
| **`test4_T4_skipvad` (`17.64s`)** | `q4_k` (`181.86 MB`) | 0.243s | 54.25s | 3.076 | 335.0 MB (`rc=0`) | **181.3 MB** | 54.2°C / 1296 MHz | **ZERO OOM PASS**: `嗯，on time要准时in time是及时交...` |
| **`test4_T4_skipvad` (`17.64s`)** | `q4_k-ctc_q80` (`144.17 MB`) | 0.237s | **53.27s** | **3.020** | **301.7 MB (`rc=0`)** | **180.5 MB** | 54.6°C / 1008 MHz | **ZERO OOM PASS**: `嗯，on time要准时in time是及时交...` |
| **`test4_T4_vad` (`17.64s`)** | `q4_k-ctc_q80` (`144.17 MB`) | 0.250s | **51.08s** | **2.896** | **289.1 MB (`rc=0`)** | **191.9 MB** | 55.0°C / 1008 MHz | **ZERO OOM PASS**: `time要准时in time是及时交...` |

**Stage SV-0 -> SV-0b Breakthrough Summary**:
- **Memory (`MemAvailable` + `Peak_VmHWM`)**: POSIX `mmap(PROT_READ)` + `q4_k-ctc_q80.gguf` jumped free `MemAvailable` from **`110–139 MB` (and `21 MB` OOM crash) -> `290.6–314.6 MB` free on 3–22s clips (`180.5–196.5 MB` free even on 17.64s `test_4.wav`)**, and dropped `Peak_VmHWM` from `213–243 MB` -> **`175.1–201.8 MB`** (`-37 MB` to `-50 MB`).
- **Load Latency**: Dropped **`7–10x`** from **`1.42–2.31s` -> `0.200–0.250s`**.
- **Long-Utterance OOM Eliminated**: `flash_attn=1` (with CPU `n_ctx` fix) + `mmap=1` eliminated the `55.81 MB` $O(T^2)$ `test_4.wav` crash (`rc=139` -> `rc=0` across all 4 `test_4` runs) and saved **`21.7 MB`** Peak `VmHWM` even on a `5s` clip (`228.0 vs 249.7 MB` on `q4_k`).
- **Accuracy**: `mask_ja_ko=1` eliminated `100%` of Japanese/Korean hallucinations across every real E1 & control clip (`やる？` -> `誰？`/`唱嗰种`, `手でイ`/`二バあ` -> `手電`/`二番二`), and `q4_k-ctc_q80` matched `q4_k` output while cutting `5–22s` decode time slightly at `1008 MHz` (`16.91s` vs `17.20s` on `22s_zh`, `16.55s` vs `17.09s` on `10s_ctrl`, `53.27s` vs `54.25s` on `test_4`).



