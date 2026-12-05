#!/bin/bash
# Tests of the trainer library. Run from src/ after building it, e.g. with
#   make trainer-lib ARCH=x86-64-avx2 largeboards=yes
# For a library built with sanitizers, pass the same ones for the test driver,
# e.g. SANITIZE="-fsanitize=thread" for sanitize=thread.
# Usage: ../tests/trainer_lib.sh [library] [variants...]

error() {
  echo "trainer library test failed on line $1"
  exit 1
}
trap 'error ${LINENO}' ERR

LIB=$(realpath "${1:-libfsf_trainer.so}")
[ $# -gt 0 ] && shift
VARIANTS=${@:-chess crazyhouse loop chessgi seirawan shouse placement cfour 3check makruk atomic duck xiangqi shogi capablanca grand ataxx flipello modern racingkings}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

g++ -std=c++17 -O2 $SANITIZE -Itrainer ../tests/trainer/driver.cpp "$LIB" -Wl,-rpath,"$(dirname "$LIB")" -o "$TMP/driver"

echo "trainer library testing started"

# Broken and invalid training data must be rejected without crashing
python3 ../tests/trainer/mkfsf.py "$TMP"
for f in "$TMP"/*.fsf "$TMP"/*.fsf.gz; do
  variant=$(basename "$f" .fsf | sed -n 's/.*_//p')
  "$TMP/driver" stream "" "${variant:-chess}" GVN "$f" 4 8 > /dev/null 2>&1
  # A cyclic stream must end even if no position can be used
  timeout 120 "$TMP/driver" stream "" "${variant:-chess}" GVN "$f" 4 8 cyclic > /dev/null 2>&1 \
    || [ $? -ne 124 ] || { echo "cyclic stream of $(basename "$f") does not end"; exit 1; }
done

# Compressed data must give the same positions as uncompressed data
expected=$("$TMP/driver" stream "" chess GVN "$TMP/good.fsf" 4 8 2> /dev/null | sed 's/.*: //')
for f in goodgz.fsf goodgzmulti.fsf.gz goodgzstored.fsf.gz; do
  result=$("$TMP/driver" stream "" chess GVN "$TMP/$f" 4 8 2> /dev/null | sed 's/.*: //')
  [ "$result" = "$expected" ] || { echo "$f: $result instead of $expected"; exit 1; }
done

# Incremental updates, refreshes and FENs of the training data must agree
"$TMP/driver" incr variants.ini 2 100 $VARIANTS

# Mirrored feature sets must have the same features for both colors
"$TMP/driver" sym variants.ini 2 100 $VARIANTS 2> /dev/null

echo "trainer library testing OK"
