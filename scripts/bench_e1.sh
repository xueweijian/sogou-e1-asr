#!/bin/sh
# Non-invasive on-device ASR benchmark for Sogou E1 (RK3308, 4x Cortex-A35, 512MB RAM).
# Stops factory SogouE1 in RAM ONLY via SIGSTOP (never modifies /etc/inittab or flash),
# benchmarks sherpa-ncnn vs sherpa-onnx across threads=2/3/4 on a sample WAV, and measures
# Elapsed time, RTF, Peak RSS (VmHWM), CPU frequency, and thermal_zone0 temperature.
#
# Usage (on device via adb shell):
#   sh /tmp/sogou_bench/bench_e1.sh [BENCH_ROOT] [WAV_FILE]
# Flags:
#   --dry-run    Validate paths and print planned commands without executing binaries
#   --help       Show this help message

set -u

DRY_RUN=0
BENCH_ROOT=""
WAV_OVERRIDE=""

for arg in "$@"; do
    case "$arg" in
        --dry-run)
            DRY_RUN=1
            ;;
        --help|-h)
            echo "Usage: $0 [--dry-run] [BENCH_ROOT=/tmp/sogou_bench] [WAV_FILE]"
            exit 0
            ;;
        *)
            if [ -z "$BENCH_ROOT" ]; then
                BENCH_ROOT="$arg"
            elif [ -z "$WAV_OVERRIDE" ]; then
                WAV_OVERRIDE="$arg"
            fi
            ;;
    esac
done

BENCH_ROOT="${BENCH_ROOT:-/tmp/sogou_bench}"
BIN_DIR="${BIN_DIR:-$BENCH_ROOT/bin}"
LIB_DIR="${LIB_DIR:-$BENCH_ROOT/lib}"
MODELS_DIR="${MODELS_DIR:-$BENCH_ROOT/models}"
THREADS_LIST="${THREADS_LIST:-2 3 4}"
RESULTS_LOG="${RESULTS_LOG:-$BENCH_ROOT/bench_results.tsv}"

ONNX_BIN="${ONNX_BIN:-$BIN_DIR/sherpa-onnx}"
NCNN_BIN="${NCNN_BIN:-$BIN_DIR/sherpa-ncnn}"

PAUSED_PIDS=""

cleanup() {
    if [ -n "$PAUSED_PIDS" ]; then
        echo ""
        echo "[*] Resuming factory SogouE1 in RAM (SIGCONT)..."
        printf '%s\n' "$PAUSED_PIDS" | tr ' ' '\n' | while IFS= read -r p; do
            if [ -n "$p" ]; then
                kill -CONT "$p" 2>/dev/null || true
            fi
        done
    fi
}
trap cleanup EXIT INT TERM

pause_factory_app() {
    if [ "$DRY_RUN" -eq 1 ]; then
        echo "[dry-run] Would pause running SogouE1 via SIGSTOP (RAM-only)"
        return 0
    fi
    if command -v pidof >/dev/null 2>&1; then
        PAUSED_PIDS=$(pidof SogouE1 2>/dev/null || true)
    else
        PAUSED_PIDS=$(ps 2>/dev/null | awk '/SogouE1/ && !/awk/ {print $1}' | tr '\n' ' ')
    fi
    if [ -n "$PAUSED_PIDS" ]; then
        echo "[*] Pausing factory SogouE1 in RAM (SIGSTOP pids: $PAUSED_PIDS)..."
        printf '%s\n' "$PAUSED_PIDS" | tr ' ' '\n' | while IFS= read -r p; do
            if [ -n "$p" ]; then
                kill -STOP "$p" 2>/dev/null || true
            fi
        done
        sleep 1
    else
        echo "[*] No running SogouE1 process found; proceeding."
    fi
}

read_temp_c() {
    if [ -r /sys/class/thermal/thermal_zone0/temp ]; then
        awk '{printf "%.1f", $1 / 1000.0}' /sys/class/thermal/thermal_zone0/temp
    else
        echo "N/A"
    fi
}

read_cpu_mhz() {
    if [ -r /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq ]; then
        awk '{printf "%.0f", $1 / 1000.0}' /sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq
    else
        echo "N/A"
    fi
}

read_uptime_sec() {
    if [ -r /proc/uptime ]; then
        awk '{print $1}' /proc/uptime
    else
        date +%s
    fi
}

# Compute PCM WAV duration in seconds by parsing byte_rate (offset 28) and data size.
wav_duration_sec() {
    wav_path="$1"
    if [ ! -r "$wav_path" ]; then
        echo "0"
        return 1
    fi
    if command -v od >/dev/null 2>&1; then
        byte_rate=$(od -An -j 28 -N 4 -tu4 "$wav_path" 2>/dev/null | awk '{print $1}')
        file_bytes=$(wc -c < "$wav_path" | awk '{print $1}')
        if [ -n "$byte_rate" ] && [ "$byte_rate" -gt 0 ] 2>/dev/null; then
            awk -v b="$file_bytes" -v r="$byte_rate" 'BEGIN {
                data = (b > 44) ? (b - 44) : 0;
                printf "%.3f", data / r
            }'
            return 0
        fi
    fi
    echo "10.000"
}

# Match files in $dir against a glob pattern using POSIX case (no unquoted globbing).
find_first_match() {
    dir="$1"
    pattern="$2"
    for f in "$dir"/*; do
        [ -f "$f" ] || continue
        base=$(basename "$f")
        # shellcheck disable=SC2254
        case "$base" in
            $pattern)
                echo "$f"
                return 0
                ;;
        esac
    done
    return 1
}

# Run a single binary invocation, sampling /proc/<pid>/status VmHWM + /proc/uptime.
run_measured() {
    engine="$1"
    model_name="$2"
    threads="$3"
    wav_path="$4"
    shift 4

    dur=$(wav_duration_sec "$wav_path")
    temp_before=$(read_temp_c)

    if [ "$DRY_RUN" -eq 1 ]; then
        echo "[dry-run] engine=$engine model=$model_name threads=$threads wav=$wav_path dur=${dur}s cmd: $*"
        return 0
    fi

    tmp_out="${BENCH_ROOT}/.last_run.log"
    t0=$(read_uptime_sec)
    LD_LIBRARY_PATH="${LIB_DIR}:${LD_LIBRARY_PATH:-}" "$@" >"$tmp_out" 2>&1 &
    pid=$!

    max_rss_kb=0
    peak_mhz=$(read_cpu_mhz)
    while kill -0 "$pid" 2>/dev/null; do
        if [ -r "/proc/$pid/status" ]; then
            hwm=$(awk '/^VmHWM:/ {print $2}' "/proc/$pid/status" 2>/dev/null || echo 0)
            rss=$(awk '/^VmRSS:/ {print $2}' "/proc/$pid/status" 2>/dev/null || echo 0)
            cur="${hwm:-0}"
            if [ "${rss:-0}" -gt "$cur" ] 2>/dev/null; then
                cur="$rss"
            fi
            if [ "$cur" -gt "$max_rss_kb" ] 2>/dev/null; then
                max_rss_kb="$cur"
            fi
        fi
        cur_mhz=$(read_cpu_mhz)
        if [ "$cur_mhz" != "N/A" ] && [ "$peak_mhz" != "N/A" ] && [ "$cur_mhz" -gt "$peak_mhz" ] 2>/dev/null; then
            peak_mhz="$cur_mhz"
        fi
        usleep 100000 2>/dev/null || sleep 0.1 2>/dev/null || sleep 1
    done

    wait "$pid"
    rc=$?
    t1=$(read_uptime_sec)

    elapsed=$(awk -v a="$t0" -v b="$t1" 'BEGIN { d = b - a; if (d < 0.001) d = 0.001; printf "%.3f", d }')
    rtf=$(awk -v e="$elapsed" -v d="$dur" 'BEGIN { if (d > 0) printf "%.3f", e / d; else print "N/A" }')
    rss_mb=$(awk -v k="$max_rss_kb" 'BEGIN { printf "%.1f", k / 1024.0 }')
    temp_after=$(read_temp_c)
    if [ "$temp_after" = "N/A" ]; then
        temp_after="$temp_before"
    fi

    printf "%-11s | %-44s | T=%s | dur=%ss | wall=%ss | RTF=%s | RSS=%sMB | freq=%sMHz | temp=%sC | rc=%s\n" \
        "$engine" "$model_name" "$threads" "$dur" "$elapsed" "$rtf" "$rss_mb" "$peak_mhz" "$temp_after" "$rc"

    decoded=$(awk '/^text: /{sub(/^text: /,""); print; exit} /"text":/{print; exit}' "$tmp_out" 2>/dev/null || true)
    eng_rtf=$(awk '/Real time factor \(RTF\)/{print; exit}' "$tmp_out" 2>/dev/null || true)
    if [ -n "$eng_rtf" ]; then
        echo "  engine_log: $eng_rtf"
    fi
    if [ -n "$decoded" ]; then
        echo "  decoded: $decoded"
    fi

    printf "%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n" \
        "$engine" "$model_name" "$threads" "$dur" "$elapsed" "$rtf" "$rss_mb" "$peak_mhz" "$temp_after" "$rc" "$decoded" >> "$RESULTS_LOG"
}

bench_ncnn_model() {
    model_name="$1"
    model_dir="$MODELS_DIR/$model_name"
    if [ ! -d "$model_dir" ]; then
        echo "[skip] $model_name (dir not found: $model_dir)"
        return 0
    fi
    if [ ! -x "$NCNN_BIN" ] && [ "$DRY_RUN" -eq 0 ]; then
        echo "[skip] $model_name (sherpa-ncnn binary missing: $NCNN_BIN)"
        return 0
    fi

    enc_param=$(find_first_match "$model_dir" "*encoder*.int8.param" || find_first_match "$model_dir" "*encoder*.param" || true)
    enc_bin=$(find_first_match "$model_dir" "*encoder*.int8.bin" || find_first_match "$model_dir" "*encoder*.bin" || true)
    dec_param=$(find_first_match "$model_dir" "*decoder*.int8.param" || find_first_match "$model_dir" "*decoder*.param" || true)
    dec_bin=$(find_first_match "$model_dir" "*decoder*.int8.bin" || find_first_match "$model_dir" "*decoder*.bin" || true)
    join_param=$(find_first_match "$model_dir" "*joiner*.int8.param" || find_first_match "$model_dir" "*joiner*.param" || true)
    join_bin=$(find_first_match "$model_dir" "*joiner*.int8.bin" || find_first_match "$model_dir" "*joiner*.bin" || true)
    tokens="$model_dir/tokens.txt"
    wav="${WAV_OVERRIDE:-$model_dir/test_wavs/0.wav}"

    if [ -z "$enc_param" ] || [ -z "$enc_bin" ] || [ -z "$dec_param" ] || [ -z "$dec_bin" ] || \
       [ -z "$join_param" ] || [ -z "$join_bin" ] || [ ! -f "$tokens" ]; then
        echo "[skip] $model_name (incomplete ncnn model files)"
        return 0
    fi

    for t in $THREADS_LIST; do
        run_measured "sherpa-ncnn" "$model_name" "$t" "$wav" \
            "$NCNN_BIN" \
            "$tokens" \
            "$enc_param" "$enc_bin" \
            "$dec_param" "$dec_bin" \
            "$join_param" "$join_bin" \
            "$wav" "$t" "greedy_search"
    done
}

bench_onnx_model() {
    model_name="$1"
    model_dir="$MODELS_DIR/$model_name"
    if [ ! -d "$model_dir" ]; then
        echo "[skip] $model_name (dir not found: $model_dir)"
        return 0
    fi
    if [ ! -x "$ONNX_BIN" ] && [ "$DRY_RUN" -eq 0 ]; then
        echo "[skip] $model_name (sherpa-onnx binary missing: $ONNX_BIN)"
        return 0
    fi

    tokens="$model_dir/tokens.txt"
    wav="${WAV_OVERRIDE:-$model_dir/test_wavs/0.wav}"
    ctc_model=$(find_first_match "$model_dir" "*model*.onnx" || true)
    enc=$(find_first_match "$model_dir" "*encoder*.int8.onnx" || find_first_match "$model_dir" "*encoder*.onnx" || true)
    dec=$(find_first_match "$model_dir" "*decoder*.int8.onnx" || find_first_match "$model_dir" "*decoder*.onnx" || true)
    join=$(find_first_match "$model_dir" "*joiner*.int8.onnx" || find_first_match "$model_dir" "*joiner*.onnx" || true)

    if [ ! -f "$tokens" ]; then
        echo "[skip] $model_name (missing tokens.txt)"
        return 0
    fi

    for t in $THREADS_LIST; do
        if [ -n "$enc" ] && [ -n "$dec" ] && [ -n "$join" ]; then
            run_measured "sherpa-onnx" "$model_name" "$t" "$wav" \
                "$ONNX_BIN" \
                --tokens="$tokens" \
                --encoder="$enc" \
                --decoder="$dec" \
                --joiner="$join" \
                --num-threads="$t" \
                --decoding-method=greedy_search \
                "$wav"
        elif [ -n "$ctc_model" ]; then
            run_measured "sherpa-onnx" "$model_name" "$t" "$wav" \
                "$ONNX_BIN" \
                --tokens="$tokens" \
                --zipformer2-ctc-model="$ctc_model" \
                --num-threads="$t" \
                --decoding-method=greedy_search \
                "$wav"
        else
            echo "[skip] $model_name (no matching transducer or CTC .onnx files)"
            return 0
        fi
    done
}

echo "=== Sogou E1 Offline ASR Benchmark ==="
echo "Host: $(uname -a 2>/dev/null || echo unknown)"
echo "Baseline: temp=$(read_temp_c)C freq=$(read_cpu_mhz)MHz"
if [ -r /proc/meminfo ]; then
    awk '/MemTotal|MemAvailable/ {printf "%s %s kB\n", $1, $2}' /proc/meminfo
fi

pause_factory_app

if [ "$DRY_RUN" -eq 0 ]; then
    mkdir -p "$BENCH_ROOT"
    printf "engine\tmodel\tthreads\taudio_s\twall_s\trtf\tmax_rss_mb\tcpu_mhz\ttemp_c\texit_code\tdecoded\n" > "$RESULTS_LOG"
fi

bench_ncnn_model "sherpa-ncnn-streaming-zipformer-small-bilingual-zh-en-2023-02-16"
bench_ncnn_model "sherpa-ncnn-conv-emformer-transducer-2022-12-06"
bench_onnx_model "sherpa-onnx-streaming-zipformer-small-bilingual-zh-en-2023-02-16"
bench_onnx_model "sherpa-onnx-streaming-zipformer-small-ctc-zh-int8-2025-04-01"

echo "=== Benchmark Complete ==="
if [ "$DRY_RUN" -eq 0 ] && [ -f "$RESULTS_LOG" ]; then
    echo "Results written to: $RESULTS_LOG"
fi
