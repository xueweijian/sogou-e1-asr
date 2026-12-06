#!/bin/sh
# Verifies scripts/SogouE1 syntax, LF line endings, software flag escape,
# 3s MARK-key escape hatch, and 3-crash-in-10s circuit breaker in an isolated sandbox.
set -eu

SCRIPT_DIR="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)"
REPO_ROOT="$(CDPATH= cd -- "$SCRIPT_DIR/.." && pwd)"
TARGET_SCRIPT="$REPO_ROOT/scripts/SogouE1"

if [ ! -f "$TARGET_SCRIPT" ]; then
    echo "FAIL: $TARGET_SCRIPT not found"
    exit 1
fi

# 1. Verify LF line endings (CRLF breaks #!/bin/sh on Linux with ^M error)
if grep -q "$(printf '\r')" "$TARGET_SCRIPT" 2>/dev/null; then
    echo "FAIL: $TARGET_SCRIPT contains CRLF line endings"
    exit 1
fi

# 2. POSIX sh syntax check
sh -n "$TARGET_SCRIPT"
if command -v shellcheck >/dev/null 2>&1; then
    shellcheck "$TARGET_SCRIPT"
fi

# 3. Sandboxed execution tests (rewrites hardcoded /userdata / /mnt/sdcard / /tmp paths to temp dir)
TMP_DIR="$(mktemp -d 2>/dev/null || mktemp -d -t sogou_escape)"
trap 'rm -rf "$TMP_DIR"' EXIT

FACTORY_LOG="$TMP_DIR/factory.log"
CUSTOM_LOG="$TMP_DIR/custom.log"
CUSTOM_SV_LOG="$TMP_DIR/custom_sv.log"
CUSTOM_STREAM_LOG="$TMP_DIR/custom_stream.log"
MODE_CONF="$TMP_DIR/mode.conf"
DISABLE_FLAG="$TMP_DIR/SogouE1.disable"
SD_DISABLE_FLAG="$TMP_DIR/DISABLE_CUSTOM_ASR"
CRASH_LOG="$TMP_DIR/sogou_e1_crashes"
SANDBOX_WRAPPER="$TMP_DIR/SogouE1"

cat > "$TMP_DIR/factory_app" <<EOF
#!/bin/sh
echo "factory \$*" >> "$FACTORY_LOG"
exit 0
EOF
chmod +x "$TMP_DIR/factory_app"

cat > "$TMP_DIR/custom_bin" <<EOF
#!/bin/sh
if [ "\${1:-}" = "--check-escape-key" ]; then
    [ "\${MOCK_ESCAPE_KEY:-0}" = "1" ] && exit 42
    exit 0
fi
echo "custom \$*" >> "$CUSTOM_LOG"
exit "\${MOCK_CUSTOM_RC:-0}"
EOF
chmod +x "$TMP_DIR/custom_bin"

cat > "$TMP_DIR/custom_sv_bin" <<EOF
#!/bin/sh
if [ "\${1:-}" = "--check-escape-key" ]; then
    [ "\${MOCK_ESCAPE_KEY:-0}" = "1" ] && exit 42
    exit 0
fi
echo "sv \$*" >> "$CUSTOM_SV_LOG"
exit "\${MOCK_CUSTOM_RC:-0}"
EOF
chmod +x "$TMP_DIR/custom_sv_bin"

cat > "$TMP_DIR/custom_stream_bin" <<EOF
#!/bin/sh
if [ "\${1:-}" = "--check-escape-key" ]; then
    [ "\${MOCK_ESCAPE_KEY:-0}" = "1" ] && exit 42
    exit 0
fi
echo "stream \$*" >> "$CUSTOM_STREAM_LOG"
exit "\${MOCK_CUSTOM_RC:-0}"
EOF
chmod +x "$TMP_DIR/custom_stream_bin"

sed \
    -e "s|^FACTORY_APP=.*|FACTORY_APP=\"$TMP_DIR/factory_app\"|" \
    -e "s|^CUSTOM_BIN=.*|CUSTOM_BIN=\"$TMP_DIR/custom_bin\"|" \
    -e "s|^CUSTOM_SV_BIN=.*|CUSTOM_SV_BIN=\"$TMP_DIR/custom_sv_bin\"|" \
    -e "s|^CUSTOM_STREAM_BIN=.*|CUSTOM_STREAM_BIN=\"$TMP_DIR/custom_stream_bin\"|" \
    -e "s|^MODE_CONF=.*|MODE_CONF=\"$MODE_CONF\"|" \
    -e "s|^DISABLE_FLAG=.*|DISABLE_FLAG=\"$DISABLE_FLAG\"|" \
    -e "s|^SD_DISABLE_FLAG=.*|SD_DISABLE_FLAG=\"$SD_DISABLE_FLAG\"|" \
    -e "s|^CRASH_LOG=.*|CRASH_LOG=\"$CRASH_LOG\"|" \
    "$TARGET_SCRIPT" > "$SANDBOX_WRAPPER"
chmod +x "$SANDBOX_WRAPPER"

reset_state() {
    rm -f "$FACTORY_LOG" "$CUSTOM_LOG" "$CUSTOM_SV_LOG" "$CUSTOM_STREAM_LOG" "$MODE_CONF" "$DISABLE_FLAG" "$SD_DISABLE_FLAG" "$CRASH_LOG"
    chmod +x "$TMP_DIR/custom_bin" "$TMP_DIR/custom_sv_bin" "$TMP_DIR/custom_stream_bin"
    rm -f "$TMP_DIR/custom_sv_bin.disabled" "$TMP_DIR/custom_stream_bin.disabled"
}

# Case A: Software flag file (/userdata/system/SogouE1.disable) bypasses custom bin
reset_state
: > "$DISABLE_FLAG"
"$SANDBOX_WRAPPER" --arg1
[ -f "$FACTORY_LOG" ] || { echo "FAIL Case A: factory not invoked"; exit 1; }
[ ! -f "$CUSTOM_LOG" ] || { echo "FAIL Case A: custom should not run"; exit 1; }

# Case B: SD card disable flag (/mnt/sdcard/DISABLE_CUSTOM_ASR) bypasses custom bin
reset_state
: > "$SD_DISABLE_FLAG"
"$SANDBOX_WRAPPER"
[ -f "$FACTORY_LOG" ] || { echo "FAIL Case B: factory not invoked"; exit 1; }
[ ! -f "$CUSTOM_LOG" ] || { echo "FAIL Case B: custom should not run"; exit 1; }

# Case C: Physical 3s MARK-key escape (--check-escape-key -> 42) sets disable flag & falls back
reset_state
MOCK_ESCAPE_KEY=1 "$SANDBOX_WRAPPER"
[ -f "$DISABLE_FLAG" ] || { echo "FAIL Case C: disable flag not created"; exit 1; }
[ -f "$FACTORY_LOG" ] || { echo "FAIL Case C: factory not invoked"; exit 1; }
[ ! -f "$CUSTOM_LOG" ] || { echo "FAIL Case C: custom should not run"; exit 1; }

# Case D: 3-crash-in-10s circuit breaker trips on 4th boot and persists disable flag
reset_state
for i in 1 2 3; do
    set +e
    MOCK_CUSTOM_RC=139 "$SANDBOX_WRAPPER"
    RC=$?
    set -e
    [ "$RC" -eq 139 ] || { echo "FAIL Case D crash $i: expected RC=139, got $RC"; exit 1; }
done
[ "$(wc -l < "$CRASH_LOG" | tr -d ' ')" -eq 3 ] || { echo "FAIL Case D: expected 3 crash entries"; exit 1; }
# 4th launch within 10s must trip breaker -> touch DISABLE_FLAG and run factory app (RC=0)
"$SANDBOX_WRAPPER"
[ -f "$DISABLE_FLAG" ] || { echo "FAIL Case D: breaker did not create disable flag"; exit 1; }
[ -f "$FACTORY_LOG" ] || { echo "FAIL Case D: breaker did not fall back to factory"; exit 1; }

# Case E: Clean exit clears crash log; stale (>10s old) crash timestamps are pruned
reset_state
NOW=$(date +%s)
OLD_TS=$((NOW - 25))
printf '%s\n%s\n%s\n' "$OLD_TS" "$OLD_TS" "$OLD_TS" > "$CRASH_LOG"
MOCK_CUSTOM_RC=0 "$SANDBOX_WRAPPER"
[ -f "$CUSTOM_SV_LOG" ] || { echo "FAIL Case E: stale crashes falsely tripped breaker"; exit 1; }
[ ! -f "$DISABLE_FLAG" ] || { echo "FAIL Case E: disable flag should not exist"; exit 1; }
[ ! -f "$CRASH_LOG" ] || { echo "FAIL Case E: clean exit should remove crash log"; exit 1; }

# Case F: Dual-mode mode.conf routing (sensevoice default vs stream + fallback)
reset_state
printf 'stream\r\n' > "$MODE_CONF"
"$SANDBOX_WRAPPER"
[ -f "$CUSTOM_STREAM_LOG" ] || { echo "FAIL Case F1: stream binary not selected for mode=stream"; exit 1; }
[ ! -f "$CUSTOM_SV_LOG" ] || { echo "FAIL Case F1: sensevoice binary should not run when mode=stream"; exit 1; }

reset_state
printf 'sensevoice\n' > "$MODE_CONF"
"$SANDBOX_WRAPPER"
[ -f "$CUSTOM_SV_LOG" ] || { echo "FAIL Case F2: sensevoice binary not selected for mode=sensevoice"; exit 1; }

# If stream selected but stream binary not executable, fallback to sensevoice binary
reset_state
printf 'stream\n' > "$MODE_CONF"
chmod -x "$TMP_DIR/custom_stream_bin"
"$SANDBOX_WRAPPER"
[ -f "$CUSTOM_SV_LOG" ] || { echo "FAIL Case F3: fallback to sensevoice binary failed"; exit 1; }

echo "All escape-hatch tests PASSED."
