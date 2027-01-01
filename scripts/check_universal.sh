#!/bin/sh

# Verify that the x86-64 or arm64 universal binary selects the correct per-arch
# build for a range of CPUs emulated by qemu-user, and that all of them have the
# same bench. A binary with both board sizes (largeboards=both) is also checked with
# a large variant. EXPECTED_BENCH is the expected number of nodes for chess.
#
# qemu does not emulate AVX-512 and AVX-VNNI, so the builds for these are only
# covered if the CPU running this script supports them.
#
# Usage: check_universal.sh STOCKFISH_EXE x86-64|arm64 [EXPECTED_BENCH]

set -eu

if [ $# -lt 2 ]; then
    echo "Usage: $0 STOCKFISH_EXE x86-64|arm64 [EXPECTED_BENCH]" >&2
    exit 2
fi

STOCKFISH_EXE=$1
EXPECTED_BENCH=${3:-}

case $2 in
x86-64)
    QEMU=qemu-x86_64
    # EPYC (Zen) supports BMI2, but its pext is slow. Virtual machines can hide
    # some instruction sets, e.g., BMI.
    PAIRS="qemu64:x86-64 Nehalem:x86-64-sse41-popcnt SandyBridge:x86-64-sse41-popcnt
           EPYC:x86-64-avx2 Haswell:x86-64-bmi2 Haswell,-bmi1,-bmi2:x86-64-sse41-popcnt
           Haswell,-bmi2:x86-64-avx2"
    ;;
arm64)
    QEMU=qemu-aarch64
    PAIRS="cortex-a53:armv8 max:armv8-dotprod"
    ;;
*)
    echo "check_universal.sh: unknown architecture $2" >&2
    exit 2
    ;;
esac

# Usage: field NAME, prints the value of the first line "NAME : value" of stdin
field() {
    awk -F: -v name="$1" '$0 ~ name { gsub(/[[:space:]]/, "", $2); print $2; exit }'
}

# Usage: bench COMMAND..., prints the number of nodes for chess, and for a large
# variant if the engine supports it
bench() {
    "$@" bench 2>&1 | field "Nodes searched"
    if [ -n "$LARGE" ]; then
        "$@" bench xiangqi 2>&1 | field "Nodes searched"
    fi
}

LARGE=$(echo uci | "$STOCKFISH_EXE" | grep -o "var xiangqi" || true)

native_arch=$("$STOCKFISH_EXE" compiler 2>&1 | field "Compilation architecture")
native_bench=$(echo $(bench "$STOCKFISH_EXE"))
echo "native: $native_arch $native_bench"

FAIL=0
if [ -z "$native_bench" ] || [ "${native_bench%% *}" != "${EXPECTED_BENCH:-${native_bench%% *}}" ]; then
    echo "check_universal.sh: native bench '$native_bench', expected '$EXPECTED_BENCH'" >&2
    FAIL=1
fi

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

for pair in $PAIRS; do
    cpu=${pair%%:*}
    (
        "$QEMU" -cpu "$cpu" "$STOCKFISH_EXE" compiler > "$WORK/$cpu.compiler" 2>&1 || true
        "$QEMU" -cpu "$cpu" "$STOCKFISH_EXE" bench > "$WORK/$cpu.bench" 2>&1 || true
        if [ -n "$LARGE" ]; then
            "$QEMU" -cpu "$cpu" "$STOCKFISH_EXE" bench xiangqi > "$WORK/$cpu.large" 2>&1 || true
        fi
    ) &
done
wait

for pair in $PAIRS; do
    cpu=${pair%%:*}
    arch=$(field "Compilation architecture" < "$WORK/$cpu.compiler")
    bench=$(field "Nodes searched" < "$WORK/$cpu.bench")
    if [ -n "$LARGE" ]; then
        bench="$bench $(field "Nodes searched" < "$WORK/$cpu.large")"
    fi
    echo "$cpu: $arch $bench"
    if [ "$arch" != "${pair##*:}" ] || [ "$bench" != "$native_bench" ]; then
        echo "check_universal.sh: $cpu failed, expected ${pair##*:} $native_bench" >&2
        tail -n 5 "$WORK/$cpu.compiler" "$WORK/$cpu.bench" >&2
        FAIL=1
    fi
done

[ "$FAIL" = 0 ] || exit 1
echo "check_universal.sh: Good! Universal binary has correct hardware detection."
