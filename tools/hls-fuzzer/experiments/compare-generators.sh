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
# Each run writes its statistics to "$OUTPUT_DIR/<target>.json" via the fuzzer's
# '--json-output', which is what plot_statistics.py consumes:
#
#   plot_statistics.py <out>/random-c.json <out>/resource-sharing.json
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

TARGETS=(resource-sharing random-c)

mkdir -p "$OUTPUT_DIR"
# Each target runs with its working directory set to its own scratch directory,
# so every path derived from OUTPUT_DIR has to be absolute to survive that 'cd'.
OUTPUT_DIR="$(cd -- "$OUTPUT_DIR" &>/dev/null && pwd)"

# Runs one target for DURATION, leaving its statistics in
# "$OUTPUT_DIR/<target>.json".
#   $1: target name
run_target() {
  local target="$1"
  local run_dir="$OUTPUT_DIR/$target"
  local log="$OUTPUT_DIR/$target.log"
  local stats="$OUTPUT_DIR/$target.json"

  rm -rf "$run_dir"
  mkdir -p "$run_dir"
  rm -f "$stats"

  echo ">>> Running target '$target' for $DURATION ($THREADS threads)..." >&2
  # 'timeout' sends SIGTERM at DURATION; the fuzzer then stops claiming new
  # programs, lets in-flight verifications finish, and writes a final report.
  # '-k 60s' hard-kills if a straggler verification runs long after that.
  #
  # The report is rewritten as programs are verified and every write is atomic,
  # so even a hard kill leaves a complete report rather than a truncated one.
  # The log therefore carries only diagnostics.
  (
    cd "$run_dir"
    timeout -k 60s "$DURATION" "$HLS_FUZZER" --target "$target" \
      -j "$THREADS" --statistics --json-output "$stats"
  ) >"$log" 2>&1 || true

  if [[ ! -s "$stats" ]]; then
    echo "error: target '$target' produced no statistics; see $log" >&2
    return 1
  fi

  echo ">>> Target '$target' done; statistics in $stats" >&2
}

for target in "${TARGETS[@]}"; do
  run_target "$target"
done

# Report the two runs side by side. The JSON files are the artifact the plotting
# script reads; this is only a glance at how far each run got.
echo
echo "======================================================================"
echo " Comparison: ${TARGETS[*]}  (each ran for $DURATION)"
echo "======================================================================"
for target in "${TARGETS[@]}"; do
  python3 - "$OUTPUT_DIR/$target.json" "$target" <<'EOF'
import json
import sys

with open(sys.argv[1]) as f:
    report = json.load(f)

categories = ", ".join(sorted(report["statistics"])) or "(none)"
print(f"\n# {sys.argv[2]}")
print(f"  programs tested:  {report['numPrograms']}")
print(f"  bugs found:       {report['numBugs']}")
print(f"  tests per second: {report['testsPerSecond']:.3f}")
print(f"  statistics:       {categories}")
EOF
done

echo
echo "Raw logs:   $OUTPUT_DIR/<target>.log"
echo "Statistics: $OUTPUT_DIR/<target>.json"
echo
echo "Plot them with:"
echo "  $DYNAMATIC_DIR/plot_statistics.py \\"
echo "      $OUTPUT_DIR/random-c.json $OUTPUT_DIR/resource-sharing.json"
echo
echo "Plot the II system's wanted-vs-achieved accuracy (resource-sharing only) with:"
echo "  $DYNAMATIC_DIR/plot_exact_ii.py $OUTPUT_DIR/resource-sharing.json"
