#!/usr/bin/env bash
# Smoke test of the Liberty reader on a real PDK library (SkyWater sky130_fd_sc_hd, typical corner).
# The library is downloaded on demand into bench_cache/ (git-ignored) and never committed.
# Usage: scripts/liberty_smoke.sh [coreflow-binary]
set -euo pipefail
cd "$(dirname "$0")/.."
CF="${1:-build/app/coreflow}"
LIB=bench_cache/sky130_fd_sc_hd__tt_025C_1v80.lib
URL=https://raw.githubusercontent.com/efabless/skywater-pdk-libs-sky130_fd_sc_hd/master/timing/sky130_fd_sc_hd__tt_025C_1v80.lib
mkdir -p bench_cache
[ -s "$LIB" ] || curl -fsSL -m 300 -o "$LIB" "$URL"
# clock/delay buffers, low-power cells and probes are not meant for general logic mapping
DONT='*lpflow*,*clkbuf*,*clkdlybuf*,*dlygate*,*dlymetal*,*probe*,*bufbuf*,*lpf*'
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
fail=0
for ex in examples/full_adder.v examples/alu.v examples/priority_encoder.v examples/sequential/counter4.v \
          examples/sequential/seq_detector.v examples/sequential/shift_reg8.v; do
  log=$("$CF" synth "$ex" --library "$LIB" --dont-use "$DONT" --output "$OUT/r" --no-graphs -q 2>&1) || true
  st=$(printf '%s\n' "$log" | sed -n 's/^ *Overall status *: *//p' | head -1)
  area=$(printf '%s\n' "$log" | sed -n 's/^ *Estimated area *[0-9.]* *\([0-9.]*\).*/\1/p' | head -1)
  printf '%-40s %-20s area %s\n' "$ex" "${st:-FAILED}" "${area:-?}"
  case "$st" in PROVEN_EQUIVALENT|SIMULATION_PASSED) ;; *) fail=1 ;; esac
done
exit $fail
