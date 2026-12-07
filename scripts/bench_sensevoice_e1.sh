#!/bin/sh
# Non-invasive Stage SV-0 real-device benchmark for lovemefan/SenseVoice.cpp on Sogou E1.
# Runs entirely from /mnt/sdcard/bench/sv0 (or --dir) without modifying /userdata/system/.
# Temporarily SIGSTOPs SogouE1.bin, uncaps cpufreq to 1296 MHz, benchmarks Q4_K vs Q4_0,
# checks MemAvailable headroom before every run to prevent OOM, and ALWAYS restores
# scaling_max_freq (408000) + SIGCONT on exit.

set -eu

BENCH_DIR="/mnt/sdcard/bench/sv0"
LOG_FILE=""
SOAK_SECONDS=120
SKIP_SOAK=0
SOAK_ONLY=0
SV0B_FAST=0
RESTORE_FREQ=408000
MIN_AVAIL_KB=205000
DRY_RUN=0

usage() {
  cat <<'EOF'
Usage: bench_sensevoice_e1.sh [options]
  --dir DIR            Working benchmark dir on E1 (default: /mnt/sdcard/bench/sv0)
  --log FILE           Output log file (default: <dir>/bench_sensevoice_sv0.txt)
  --soak-seconds N     Duration of continuous thermal soak in seconds (default: 120)
  --skip-soak          Skip the 2-minute thermal soak test
  --soak-only          Run only the thermal soak test
  --sv0b               Run Stage SV-0b fast T=4 matrix (3s, 5s, 8s_yue, 8s_en, 22s_zh, test_0, test_4)
  --restore-freq KHZ   scaling_max_freq to restore on exit (default: 408000)
  --min-avail-kb KB    Minimum MemAvailable KB required before loading a model (default: 205000)
  --dry-run            Validate paths, memory check logic, and commands without executing
  -h, --help           Show this help
EOF
}

while [ $# -gt 0 ]; do
  case "$1" in
    --dir)
      BENCH_DIR="$2"
      shift 2
      ;;
    --log)
      LOG_FILE="$2"
      shift 2
      ;;
    --soak-seconds)
      SOAK_SECONDS="$2"
      shift 2
      ;;
    --skip-soak)
      SKIP_SOAK=1
      shift
      ;;
    --soak-only)
      SOAK_ONLY=1
      shift
      ;;
    --sv0b)
      SV0B_FAST=1
      SKIP_SOAK=1
      shift
      ;;
    --restore-freq)
      RESTORE_FREQ="$2"
      shift 2
      ;;
    --min-avail-kb)
      MIN_AVAIL_KB="$2"
      shift 2
      ;;
    --dry-run)
      DRY_RUN=1
      shift
      ;;
    -h|--help)
      usage
      exit 0
      ;;
    *)
      echo "Unknown option: $1" >&2
      usage >&2
      exit 2
      ;;
  esac
done

if [ -z "$LOG_FILE" ]; then
  LOG_FILE="$BENCH_DIR/bench_sensevoice_sv0.txt"
fi

BIN="$BENCH_DIR/bin/sense-voice-main"
MODEL_Q4K="$BENCH_DIR/models/sense-voice-small-q4_k.gguf"
MODEL_Q4K_CTC_Q80="$BENCH_DIR/models/sense-voice-small-q4_k-ctc_q80.gguf"
MODEL_Q4K_CTC_Q4K="$BENCH_DIR/models/sense-voice-small-q4_k-ctc_q4k.gguf"
MODEL_Q40="$BENCH_DIR/models/sense-voice-small-q4_0.gguf"
WAV_DIR="$BENCH_DIR/wavs"
TMP_OUT="$BENCH_DIR/.case_out.tmp"

SOGOU_PID=""
PAUSED_SOGOU=0
CHANGED_FREQ=0
ACTIVE_CHILD=""
CPU_MAX_PATH="/sys/devices/system/cpu/cpu0/cpufreq/scaling_max_freq"
CPU_CUR_PATH="/sys/devices/system/cpu/cpu0/cpufreq/scaling_cur_freq"
THERM_PATH="/sys/class/thermal/thermal_zone0/temp"

log() {
  printf '%s\n' "$*"
  if [ "$DRY_RUN" -eq 0 ] && [ -n "$LOG_FILE" ]; then
    printf '%s\n' "$*" >>"$LOG_FILE"
  fi
}

uptime_now() {
  awk '{print $1}' /proc/uptime 2>/dev/null || echo "0"
}

read_mem_avail_kb() {
  awk '/^MemAvailable:/ {print $2; exit}' /proc/meminfo 2>/dev/null || echo 0
}

read_temp_mc() {
  if [ -r "$THERM_PATH" ]; then
    cat "$THERM_PATH" 2>/dev/null || echo 0
  else
    echo 0
  fi
}

read_freq_khz() {
  if [ -r "$CPU_CUR_PATH" ]; then
    cat "$CPU_CUR_PATH" 2>/dev/null || echo 0
  else
    echo 0
  fi
}

fmt_c() {
  awk -v mc="$1" 'BEGIN { printf "%.1f°C", mc / 1000.0 }'
}

fmt_mb() {
  awk -v kb="$1" 'BEGIN { printf "%.1f MB", kb / 1024.0 }'
}

cleanup() {
  trap - EXIT INT TERM
  if [ -n "$ACTIVE_CHILD" ]; then
    kill -TERM "$ACTIVE_CHILD" 2>/dev/null || true
    wait "$ACTIVE_CHILD" 2>/dev/null || true
    ACTIVE_CHILD=""
  fi
  rm -f "$TMP_OUT" 2>/dev/null || true
  if [ "$DRY_RUN" -eq 0 ] && [ "$CHANGED_FREQ" -eq 1 ] && [ -w "$CPU_MAX_PATH" ]; then
    echo "$RESTORE_FREQ" >"$CPU_MAX_PATH" 2>/dev/null || true
  fi
  if [ "$DRY_RUN" -eq 0 ] && [ "$PAUSED_SOGOU" -eq 1 ] && [ -n "$SOGOU_PID" ]; then
    kill -CONT "$SOGOU_PID" 2>/dev/null || true
  fi
  if [ "$DRY_RUN" -eq 0 ] && [ -n "$LOG_FILE" ]; then
    final_freq=$(cat "$CPU_MAX_PATH" 2>/dev/null || echo "?")
    final_state="not-running"
    if [ -n "$SOGOU_PID" ] && [ -r "/proc/$SOGOU_PID/status" ]; then
      final_state=$(awk '/^State:/ {print $2; exit}' "/proc/$SOGOU_PID/status" 2>/dev/null || echo "?")
    fi
    {
      echo ""
      echo "=== Cleanup Restored ==="
      echo "scaling_max_freq=$final_freq | SogouE1_pid=${SOGOU_PID:-none} state=$final_state"
    } >>"$LOG_FILE" 2>/dev/null || true
  fi
}

trap cleanup EXIT INT TERM

find_sogou_pid() {
  p=$(pidof SogouE1.bin 2>/dev/null || true)
  if [ -z "$p" ]; then
    p=$(pidof SogouE1 2>/dev/null || true)
  fi
  printf '%s' "$p" | awk '{print $1}'
}

stop_sogou_e1() {
  SOGOU_PID=$(find_sogou_pid)
  if [ -z "$SOGOU_PID" ]; then
    log "SogouE1.bin not running (no SIGSTOP needed)."
    return 0
  fi
  rss_kb=$(awk '/^VmRSS:/ {print $2; exit}' "/proc/$SOGOU_PID/status" 2>/dev/null || echo 0)
  st=$(awk '/^State:/ {print $2; exit}' "/proc/$SOGOU_PID/status" 2>/dev/null || echo "?")
  log "Found SogouE1 PID=$SOGOU_PID (State=$st, VmRSS=$(fmt_mb "$rss_kb"))"
  if [ "$DRY_RUN" -eq 1 ]; then
    log "[DRY-RUN] kill -STOP $SOGOU_PID"
    return 0
  fi
  kill -STOP "$SOGOU_PID"
  PAUSED_SOGOU=1
  sleep 1
  avail_kb=$(read_mem_avail_kb)
  log "SIGSTOP applied to PID=$SOGOU_PID | MemAvailable=${avail_kb} kB ($(fmt_mb "$avail_kb"))"
}

uncap_cpu() {
  orig=$(cat "$CPU_MAX_PATH" 2>/dev/null || echo "?")
  log "Original scaling_max_freq=$orig kHz | target=1296000 kHz | restore_on_exit=$RESTORE_FREQ kHz"
  if [ "$DRY_RUN" -eq 1 ]; then
    log "[DRY-RUN] echo 1296000 > $CPU_MAX_PATH"
    return 0
  fi
  if [ -w "$CPU_MAX_PATH" ]; then
    echo 1296000 >"$CPU_MAX_PATH"
    CHANGED_FREQ=1
  fi
}

check_ram_guard() {
  tag="$1"
  avail_kb=$(read_mem_avail_kb)
  log "RAM guard [$tag]: MemAvailable=${avail_kb} kB ($(fmt_mb "$avail_kb")), threshold=${MIN_AVAIL_KB} kB"
  if [ "$DRY_RUN" -eq 1 ]; then
    return 0
  fi
  if [ "$avail_kb" -lt "$MIN_AVAIL_KB" ]; then
    log "SKIP [$tag]: MemAvailable ${avail_kb} kB < ${MIN_AVAIL_KB} kB (avoiding OOM)"
    return 1
  fi
  return 0
}

run_case() {
  label="$1"
  model="$2"
  threads="$3"
  lang="$4"
  wav="$5"
  audio_sec="$6"
  extra_flags="${7:-}"

  if [ ! -f "$model" ]; then
    log "SKIP [$label]: missing model $model"
    return 0
  fi
  if [ ! -f "$wav" ]; then
    log "SKIP [$label]: missing wav $wav"
    return 0
  fi

  avail_before=$(read_mem_avail_kb)
  if [ "$DRY_RUN" -eq 1 ]; then
    log "[DRY-RUN] $BIN -ng -m $model -t $threads -l $lang --use-itn $extra_flags -f $wav"
    return 0
  fi
  if [ "$avail_before" -lt "$MIN_AVAIL_KB" ]; then
    log "ABORT [$label]: MemAvailable=${avail_before} kB < ${MIN_AVAIL_KB} kB"
    return 1
  fi

  t0=$(uptime_now)
  temp_start=$(read_temp_mc)
  temp_peak="$temp_start"
  freq_peak=$(read_freq_khz)
  hwm_peak=0
  min_avail="$avail_before"

  # shellcheck disable=SC2086
  OMP_NUM_THREADS="$threads" "$BIN" -ng -m "$model" -t "$threads" -l "$lang" --use-itn $extra_flags -f "$wav" >"$TMP_OUT" 2>&1 &
  ACTIVE_CHILD=$!

  while kill -0 "$ACTIVE_CHILD" 2>/dev/null; do
    if [ -r "/proc/$ACTIVE_CHILD/status" ]; then
      hwm_now=$(awk '/^VmHWM:/ {print $2; exit}' "/proc/$ACTIVE_CHILD/status" 2>/dev/null || echo 0)
      [ "${hwm_now:-0}" -gt "$hwm_peak" ] && hwm_peak="$hwm_now"
    fi
    av_now=$(read_mem_avail_kb)
    [ "$av_now" -gt 0 ] && [ "$av_now" -lt "$min_avail" ] && min_avail="$av_now"
    tp_now=$(read_temp_mc)
    [ "$tp_now" -gt "$temp_peak" ] && temp_peak="$tp_now"
    fq_now=$(read_freq_khz)
    [ "$fq_now" -gt "$freq_peak" ] && freq_peak="$fq_now"
    sleep 0.2 2>/dev/null || sleep 1
  done

  set +e
  wait "$ACTIVE_CHILD"
  rc=$?
  set -e
  ACTIVE_CHILD=""
  t1=$(uptime_now)
  wall_sec=$(awk -v a="$t0" -v b="$t1" 'BEGIN { d=b-a; if (d<0) d=0; printf "%.2f", d }')

  load_sec=$(awk '/takes .* second/ { for(i=1;i<=NF;i++) if($i=="takes") { print $(i+1); exit } }' "$TMP_OUT" 2>/dev/null || echo "?")
  buf_mb=$(awk '/total size =/ { for(i=1;i<=NF;i++) if($i=="=") { print $(i+1); exit } }' "$TMP_OUT" 2>/dev/null || echo "?")
  dec_sec=$(awk '/decoder audio use/ { for(i=1;i<=NF;i++) if($i=="use") { print $(i+1); exit } }' "$TMP_OUT" 2>/dev/null || echo "?")
  cli_rtf=$(awk '/decoder audio use/ { for(i=1;i<=NF;i++) if($i=="is") { sub(/\.$/, "", $(i+1)); print $(i+1); exit } }' "$TMP_OUT" 2>/dev/null || echo "?")
  wall_rtf=$(awk -v w="$wall_sec" -v a="$audio_sec" 'BEGIN { if (a>0) printf "%.3f", w/a; else print "?" }')
  dec_rtf=$(awk -v d="$dec_sec" -v a="$audio_sec" 'BEGIN { if (d+0>0 && a>0) printf "%.3f", d/a; else print "?" }')

  log "----------------------------------------------------------------"
  log "CASE: $label (rc=$rc)"
  log "  Audio=${audio_sec}s | Threads=$threads | Lang=$lang | BufMB=$buf_mb | Load=${load_sec}s"
  log "  Decode=${dec_sec}s (decode_RTF=$dec_rtf, cli_RTF=$cli_rtf) | Wall=${wall_sec}s (wall_RTF=$wall_rtf)"
  log "  Peak_VmHWM=$(fmt_mb "$hwm_peak") (${hwm_peak} kB) | MemAvail_min=$(fmt_mb "$min_avail") (${min_avail} kB)"
  log "  Temp=$(fmt_c "$temp_start")->$(fmt_c "$temp_peak") | PeakFreq=${freq_peak} kHz"
  log "  Output:"
  grep -E '^\[[0-9]+\.[0-9]+-[0-9]+\.[0-9]+\]' "$TMP_OUT" 2>/dev/null | sed 's/^/    /' >>"$LOG_FILE" || true
  grep -E '^\[[0-9]+\.[0-9]+-[0-9]+\.[0-9]+\]' "$TMP_OUT" 2>/dev/null | sed 's/^/    /' || true
  if [ "$rc" -ne 0 ]; then
    log "  [WARN] non-zero exit ($rc), tail of output:"
    tail -n 15 "$TMP_OUT" | sed 's/^/    /' >>"$LOG_FILE" || true
    tail -n 15 "$TMP_OUT" | sed 's/^/    /' || true
  fi
}

run_soak() {
  label="$1"
  model="$2"
  threads="$3"
  lang="$4"
  wav_a="$5"
  wav_b="$6"
  soak_sec="$7"

  if [ ! -f "$model" ] || [ ! -f "$wav_a" ] || [ ! -f "$wav_b" ]; then
    log "SKIP soak [$label]: missing model or soak wavs"
    return 0
  fi
  if [ "$DRY_RUN" -eq 1 ]; then
    log "[DRY-RUN] Soak $label for ${soak_sec}s ($threads threads)"
    return 0
  fi

  # Build one long multi-file invocation (~8x 16s = 128s audio) and repeat until wall >= soak_sec
  temp_start=$(read_temp_mc)
  temp_peak="$temp_start"
  temp_end="$temp_start"
  hwm_peak=0
  min_avail=$(read_mem_avail_kb)
  freq_min=9999999
  freq_peak=0

  t_soak_start=$(uptime_now)
  iter=0
  total_audio=0
  total_dec=0

  while :; do
    iter=$((iter + 1))
    t0=$(uptime_now)
    # 6 pairs = 12 * 8s = 96s audio per resident-model batch so model load is amortized
    OMP_NUM_THREADS="$threads" "$BIN" -ng -m "$model" -t "$threads" -l "$lang" --use-itn \
      -f "$wav_a" -f "$wav_b" -f "$wav_a" -f "$wav_b" \
      -f "$wav_a" -f "$wav_b" -f "$wav_a" -f "$wav_b" \
      -f "$wav_a" -f "$wav_b" -f "$wav_a" -f "$wav_b" >"$TMP_OUT" 2>&1 &
    ACTIVE_CHILD=$!

    while kill -0 "$ACTIVE_CHILD" 2>/dev/null; do
      if [ -r "/proc/$ACTIVE_CHILD/status" ]; then
        hwm_now=$(awk '/^VmHWM:/ {print $2; exit}' "/proc/$ACTIVE_CHILD/status" 2>/dev/null || echo 0)
        [ "${hwm_now:-0}" -gt "$hwm_peak" ] && hwm_peak="$hwm_now"
      fi
      av_now=$(read_mem_avail_kb)
      [ "$av_now" -gt 0 ] && [ "$av_now" -lt "$min_avail" ] && min_avail="$av_now"
      tp_now=$(read_temp_mc)
      [ "$tp_now" -gt "$temp_peak" ] && temp_peak="$tp_now"
      temp_end="$tp_now"
      fq_now=$(read_freq_khz)
      if [ "$fq_now" -gt 0 ]; then
        [ "$fq_now" -lt "$freq_min" ] && freq_min="$fq_now"
        [ "$fq_now" -gt "$freq_peak" ] && freq_peak="$fq_now"
      fi
      sleep 0.5 2>/dev/null || sleep 1
    done

    set +e
    wait "$ACTIVE_CHILD"
    rc=$?
    set -e
    ACTIVE_CHILD=""
    t1=$(uptime_now)
    batch_wall=$(awk -v a="$t0" -v b="$t1" 'BEGIN { printf "%.2f", b-a }')
    elapsed=$(awk -v a="$t_soak_start" -v b="$t1" 'BEGIN { printf "%.2f", b-a }')
    total_audio=$((total_audio + 96))
    # main.cc accumulates t_encode_us/t_decode_us across -f inputs, so only the final line is the batch decode total.
    batch_dec=$(awk '/decoder audio use/ { for(i=1;i<=NF;i++) if($i=="use") last=$(i+1) } END { printf "%.3f", last+0 }' "$TMP_OUT" 2>/dev/null || echo 0)
    total_dec=$(awk -v a="$total_dec" -v b="$batch_dec" 'BEGIN { printf "%.3f", a+b }')
    log "  Soak batch #$iter (rc=$rc): wall=${batch_wall}s dec=${batch_dec}s elapsed=${elapsed}s temp=$(fmt_c "$temp_end") peak=$(fmt_c "$temp_peak") hwm=$(fmt_mb "$hwm_peak")"

    done_enough=$(awk -v e="$elapsed" -v s="$soak_sec" 'BEGIN { print (e >= s) ? 1 : 0 }')
    if [ "$done_enough" -eq 1 ] || [ "$rc" -ne 0 ]; then
      break
    fi
  done

  t_soak_end=$(uptime_now)
  soak_wall=$(awk -v a="$t_soak_start" -v b="$t_soak_end" 'BEGIN { printf "%.2f", b-a }')
  soak_wall_rtf=$(awk -v w="$soak_wall" -v a="$total_audio" 'BEGIN { if (a>0) printf "%.3f", w/a; else print "?" }')
  soak_dec_rtf=$(awk -v d="$total_dec" -v a="$total_audio" 'BEGIN { if (d+0>0 && a>0) printf "%.3f", d/a; else print "?" }')
  log "=== SOAK SUMMARY [$label] ==="
  log "  Wall=${soak_wall}s | Decode=${total_dec}s | TotalAudio=${total_audio}s | Decode_RTF=$soak_dec_rtf | SteadyState_Wall_RTF=$soak_wall_rtf"
  log "  TempStart=$(fmt_c "$temp_start") -> TempPeak=$(fmt_c "$temp_peak") -> TempEnd=$(fmt_c "$temp_end")"
  log "  Peak_VmHWM=$(fmt_mb "$hwm_peak") (${hwm_peak} kB) | MemAvail_min=$(fmt_mb "$min_avail") (${min_avail} kB)"
  log "  FreqRange=${freq_min}..${freq_peak} kHz"
}

run_model_suite() {
  tag="$1"
  model="$2"

  if [ ! -f "$model" ]; then
    log "SKIP suite [$tag]: missing $model"
    return 0
  fi
  if ! check_ram_guard "$tag"; then
    return 0
  fi

  log ""
  log "================================================================"
  log "MODEL SUITE: $tag ($model)"
  log "================================================================"

  if [ "$SV0B_FAST" -eq 1 ]; then
    run_case "${tag}_3s_T4_skipvad" "$model" 4 auto "$WAV_DIR/092016_07_10_3s.wav" 3.00 "--skip-vad"
    run_case "${tag}_5s_T4_auto"    "$model" 4 auto "$WAV_DIR/092016_11_16_5s.wav" 5.00
    run_case "${tag}_5s_T4_skipvad" "$model" 4 auto "$WAV_DIR/092016_11_16_5s.wav" 5.00 "--skip-vad"
    run_case "${tag}_5s_T4_nofa"    "$model" 4 auto "$WAV_DIR/092016_11_16_5s.wav" 5.00 "--no-flash-attn --skip-vad"
    run_case "${tag}_8s_yue_T4_auto" "$model" 4 auto "$WAV_DIR/091828_14_22_yue_8s.wav" 8.00
    run_case "${tag}_8s_en_T4_auto"  "$model" 4 auto "$WAV_DIR/091828_55_63_en_8s.wav" 8.00
    run_case "${tag}_22s_zh_T4_auto" "$model" 4 auto "$WAV_DIR/092016_50_72_zh_22s.wav" 22.00
    run_case "${tag}_10s_ctrl_T4"    "$model" 4 auto "$WAV_DIR/test_0.wav" 10.05
    run_case "${tag}_test4_T4_skipvad" "$model" 4 auto "$WAV_DIR/test_4.wav" 17.64 "--skip-vad"
    run_case "${tag}_test4_T4_vad"     "$model" 4 auto "$WAV_DIR/test_4.wav" 17.64
    return 0
  fi

  # 3s, 5s, 8s RTF & accuracy across T=3 and T=4
  run_case "${tag}_3s_T3_auto"  "$model" 3 auto "$WAV_DIR/092016_07_10_3s.wav" 3.00
  run_case "${tag}_3s_T4_auto"  "$model" 4 auto "$WAV_DIR/092016_07_10_3s.wav" 3.00
  run_case "${tag}_5s_T3_auto"  "$model" 3 auto "$WAV_DIR/092016_11_16_5s.wav" 5.00
  run_case "${tag}_5s_T4_auto"  "$model" 4 auto "$WAV_DIR/092016_11_16_5s.wav" 5.00

  # 8s Cantonese (-l auto and -l yue)
  run_case "${tag}_8s_yue_T3_auto" "$model" 3 auto "$WAV_DIR/091828_14_22_yue_8s.wav" 8.00
  run_case "${tag}_8s_yue_T4_auto" "$model" 4 auto "$WAV_DIR/091828_14_22_yue_8s.wav" 8.00
  run_case "${tag}_8s_yue_T4_yue"  "$model" 4 yue  "$WAV_DIR/091828_14_22_yue_8s.wav" 8.00

  # 8s English mixed ("英语呢 apple...")
  run_case "${tag}_8s_en_T3_auto"  "$model" 3 auto "$WAV_DIR/091828_55_63_en_8s.wav" 8.00
  run_case "${tag}_8s_en_T4_auto"  "$model" 4 auto "$WAV_DIR/091828_55_63_en_8s.wav" 8.00

  # 22s real Mandarin note & 10s bilingual control
  run_case "${tag}_22s_zh_T4_auto" "$model" 4 auto "$WAV_DIR/092016_50_72_zh_22s.wav" 22.00
  run_case "${tag}_10s_ctrl_T3_auto" "$model" 3 auto "$WAV_DIR/test_0.wav" 10.05
  run_case "${tag}_10s_ctrl_T4_auto" "$model" 4 auto "$WAV_DIR/test_0.wav" 10.05
  run_case "${tag}_10s_ctrl_T4_ms600" "$model" 4 auto "$WAV_DIR/test_0.wav" 10.05 "--min_silence_duration_ms 600"

  # Optional extra test_wavs clips if present
  if [ -f "$WAV_DIR/test_1.wav" ]; then
    run_case "${tag}_test1_T4_auto" "$model" 4 auto "$WAV_DIR/test_1.wav" 5.10
  fi
  if [ -f "$WAV_DIR/test_4.wav" ]; then
    run_case "${tag}_test4_T4_auto_skipvad" "$model" 4 auto "$WAV_DIR/test_4.wav" 17.64 "--skip-vad"
  fi
  if [ -f "$WAV_DIR/092016_11_16_5s.wav" ]; then
    run_case "${tag}_5s_T4_auto_nofa" "$model" 4 auto "$WAV_DIR/092016_11_16_5s.wav" 5.00 "--no-flash-attn --skip-vad"
  fi
}

main() {
  if [ "$DRY_RUN" -eq 0 ]; then
    mkdir -p "$BENCH_DIR" "$(dirname "$LOG_FILE")"
    : >"$LOG_FILE"
  fi

  log "=== Sogou E1 Stage SV-0 SenseVoice.cpp Benchmark ==="
  log "Date: $(date 2>/dev/null || echo unknown)"
  log "Kernel: $(uname -a 2>/dev/null || echo unknown)"
  log "BenchDir: $BENCH_DIR"
  if [ "$DRY_RUN" -eq 0 ] && [ ! -x "$BIN" ]; then
    log "ERROR: binary not found or not executable: $BIN"
    exit 1
  fi

  stop_sogou_e1
  uncap_cpu

  if [ "$SOAK_ONLY" -eq 0 ]; then
    run_model_suite "Q4_K" "$MODEL_Q4K"
    run_model_suite "Q4_K_CTC_Q80" "$MODEL_Q4K_CTC_Q80"
    run_model_suite "Q4_K_CTC_Q4K" "$MODEL_Q4K_CTC_Q4K"
    run_model_suite "Q4_0" "$MODEL_Q40"
  fi

  if [ "$SKIP_SOAK" -eq 0 ]; then
    log ""
    log "================================================================"
    log "THERMAL SOAK (${SOAK_SECONDS}s continuous)"
    log "================================================================"
    if [ -f "$MODEL_Q4K" ]; then
      run_soak "Q4_K_T4_soak" "$MODEL_Q4K" 4 auto "$WAV_DIR/091828_55_63_en_8s.wav" "$WAV_DIR/091828_14_22_yue_8s.wav" "$SOAK_SECONDS"
    elif [ -f "$MODEL_Q40" ]; then
      run_soak "Q4_0_T4_soak" "$MODEL_Q40" 4 auto "$WAV_DIR/091828_55_63_en_8s.wav" "$WAV_DIR/091828_14_22_yue_8s.wav" "$SOAK_SECONDS"
    fi
  fi

  log ""
  log "Benchmark complete. Log: $LOG_FILE"
}

main
