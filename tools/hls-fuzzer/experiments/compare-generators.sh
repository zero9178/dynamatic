#!/usr/bin/env bash
#
# Simple comparison experiment for the HLS fuzzer.
#
# Runs both the 'random-c' and 'resource-sharing' targets for a fixed amount of
# time and reports the II, Sharing, and CFG Complexity statistics each of them
# gathered. Because 'random-c' is now compiled with the same flow as
# 'resource-sharing' (FPGA'20 buffer placement + credit-based sharing), the two
# reports are directly comparable: they only differ in *how the programs were
# generated*, so the numbers isolate the effect of the program generator on
# loop/cycle/fan-in structure, achievable sharing, and initiation intervals.
#
# Usage:
#   compare-generators.sh [DURATION] [THREADS] [OUTPUT_DIR]
#
#   DURATION    how long to run each target, as a 'timeout(1)' spec
#               (e.g. '300', '5m', '1h'). Default: 5m.
#   THREADS     worker threads per target. Default: number of CPUs.
#   OUTPUT_DIR  scratch + results directory.
#               Default: ./compare-generators-out-<timestamp>.
#
# The hls-fuzzer binary is taken from the same build directory as this checkout
# (build/bin/hls-fuzzer); override it with the HLS_FUZZER environment variable.

set -euo pipefail

DURATION="${1:-5m}"
THREADS="${2:-$(nproc)}"
OUTPUT_DIR="${3:-$(pwd)/compare-generators-out-$(date +%Y%m%d-%H%M%S)}"

# Locate the fuzzer binary. It must live next to the 'dynamatic' executable, as
# it derives the dynamatic path from its own location.
SCRIPT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" &>/dev/null && pwd)"
DYNAMATIC_DIR="$(cd -- "$SCRIPT_DIR/../../.." &>/dev/null && pwd)"
HLS_FUZZER="${HLS_FUZZER:-$DYNAMATIC_DIR/build/bin/hls-fuzzer}"

if [[ ! -x "$HLS_FUZZER" ]]; then
  echo "error: hls-fuzzer not found at '$HLS_FUZZER' (build it, or set HLS_FUZZER)" >&2
  exit 1
fi

mkdir -p "$OUTPUT_DIR"

# Runs one target for DURATION and writes its final statistics block to
# "$OUTPUT_DIR/<target>.stats.txt".
#   $1: target name
run_target() {
  local target="$1"
  local run_dir="$OUTPUT_DIR/$target"
  local log="$OUTPUT_DIR/$target.log"
  local stats="$OUTPUT_DIR/$target.stats.txt"

  rm -rf "$run_dir"
  mkdir -p "$run_dir"

  echo ">>> Running target '$target' for $DURATION ($THREADS threads)..." >&2
  # 'timeout' sends SIGTERM at DURATION; the fuzzer then stops claiming new
  # programs, lets in-flight verifications finish, and prints a final report.
  # '-k 60s' hard-kills if a straggler verification runs long after that.
  (
    cd "$run_dir"
    timeout -k 60s "$DURATION" "$HLS_FUZZER" --target "$target" \
      -j "$THREADS" --statistics
  ) >"$log" 2>&1 || true

  # Extract the final statistics block: everything printed after the "Final
  # statistics" marker. If the run was hard-killed before it could print one,
  # fall back to the last heartbeat's block (everything after the last
  # "Current test rate:" line).
  if grep -q "===== Final statistics =====" "$log"; then
    awk '/===== Final statistics =====/{found=1; next} found' "$log" >"$stats"
  else
    tac "$log" | awk '/Current test rate:/{exit} {print}' | tac >"$stats"
  fi

  echo ">>> Target '$target' done; statistics in $stats" >&2
}

run_target random-c
run_target resource-sharing

# Report the two runs side by side.
print_section() {
  local target="$1"
  echo
  echo "########################################################################"
  echo "# $target"
  echo "########################################################################"
  cat "$OUTPUT_DIR/$target.stats.txt"
}

echo
echo "======================================================================"
echo " Comparison: random-c vs resource-sharing  (each ran for $DURATION)"
echo "======================================================================"
print_section random-c
print_section resource-sharing
echo
echo "Raw logs: $OUTPUT_DIR/{random-c,resource-sharing}.log"
