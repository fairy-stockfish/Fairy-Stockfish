#!/bin/sh

# A binary with both board sizes (largeboards=both) is also checked with a large variant.
# EXPECTED_BENCH is the expected number of nodes for chess.
#
# Usage: check_universal_macos.sh STOCKFISH_EXE [EXPECTED_BENCH]

set -eu

STOCKFISH_EXE=$1
EXPECTED_BENCH=${2:-}

extract() {
    awk -F: -v lbl="$1" '$0 ~ lbl {
        sub(/^[[:space:]]+/, "", $2); sub(/[[:space:]]+$/, "", $2); print $2; exit
    }'
}

FAIL=0

LARGE=$(echo uci | "$STOCKFISH_EXE" | grep -o "var xiangqi" || true)

# Usage: bench -arm64|-x86_64, prints the number of nodes for chess, and for a large
# variant if the engine supports it
bench() {
    nodes=$(arch "$1" "$STOCKFISH_EXE" bench 2>&1 | extract "Nodes searched" || true)
    if [ -n "$nodes" ] && [ -n "$LARGE" ]; then
        large=$(arch "$1" "$STOCKFISH_EXE" bench xiangqi 2>&1 | extract "Nodes searched" || true)
        nodes=${large:+$nodes $large}
    fi
    echo "$nodes"
}

BINARY_SIZE=$(wc -c < "$STOCKFISH_EXE")
MAX_SIZE=$((150 * 1024 * 1024))
if [ "$BINARY_SIZE" -gt "$MAX_SIZE" ]; then
    printf 'check_universal_macos.sh: binary size %d bytes exceeds 150 MB limit\n' "$BINARY_SIZE" >&2
    exit 1
fi

native_bench=$(bench -arm64)
if [ -z "$native_bench" ]; then
    echo "check_universal_macos.sh: arm64 run produced no bench" >&2
    FAIL=1
else
    printf 'native (arm64) bench %s\n' "$native_bench" >&2
fi

x86_bench=$(bench -x86_64)
if [ -z "$x86_bench" ]; then
    echo "check_universal_macos.sh: x86_64 (Rosetta) run produced no bench (crashed?)" >&2
    FAIL=1
else
    printf 'x86_64 (Rosetta) bench %s\n' "$x86_bench" >&2
fi

if [ "${native_bench%% *}" != "${EXPECTED_BENCH:-${native_bench%% *}}" ]; then
    echo "check_universal_macos.sh: expected bench $EXPECTED_BENCH" >&2
    FAIL=1
fi

# Should match
if [ "$native_bench" != "$x86_bench" ]; then
    printf 'check_universal_macos.sh: slice bench mismatch: arm64=%s x86_64=%s\n' \
        "$native_bench" "$x86_bench" >&2
    FAIL=1
fi

# Check that under Rosetta, SSE41 is detected
x86_compiler=$(arch -x86_64 "$STOCKFISH_EXE" compiler 2>&1 || true)
if printf '%s\n' "$x86_compiler" | grep -q 'SSE41'; then
    printf 'x86_64 (Rosetta) compiler reports SSE41 ok\n' >&2
else
    echo "check_universal_macos.sh: x86_64 compiler output missing SSE41" >&2
    printf '%s\n' "$x86_compiler" >&2
    FAIL=1
fi

if [ "$FAIL" != 0 ]; then
    echo "check_universal_macos.sh: failed"
    exit 1
fi

echo "check_universal_macos.sh: Good! Universal macOS binary works."
