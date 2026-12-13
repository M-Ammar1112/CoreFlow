#!/usr/bin/env bash
# Runs CoreFlow (and Yosys + ABC when installed) on public designs and writes a Markdown table.
#   scripts/bench_public.sh [-t SECONDS] [-o results.md] [-l list.txt] [name ...]
# Designs are downloaded into bench_cache/ on demand; nothing third-party is committed.
# Cell counts are indicative only: CoreFlow maps to its 9-cell generic library, Yosys to
# AND/NAND/OR/NOR/XOR/XNOR/MUX/NOT via `abc -g`; flip-flops are counted separately.
set -uo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
CF="${COREFLOW:-$ROOT/build/app/coreflow}"
[ -x "$CF" ] || CF="$ROOT/build/release/app/coreflow"
TIMEOUT=600; OUT="$ROOT/bench_cache/results.md"; LIST="$ROOT/benchmarks/public_designs.txt"
while getopts "t:o:l:" o; do case $o in t) TIMEOUT=$OPTARG;; o) OUT=$OPTARG;; l) LIST=$OPTARG;; *) exit 2;; esac; done
shift $((OPTIND-1))
WANT=" $* "; ALL=0; [ -z "$*" ] && ALL=1
CACHE="$ROOT/bench_cache"; mkdir -p "$CACHE/runs"
HAVE_Y=0; command -v yosys >/dev/null && HAVE_Y=1

cf_json() { python3 -I -c '
import json,sys
d=json.load(open(sys.argv[1]));r=d["result"]
print(r["cells"]-r["registers"],r["registers"],d["verification"]["overall"],round(d["runtime_seconds"]["total"],1))' "$1"; }
y_json() { python3 -I -c '
import json,sys
d=json.load(open(sys.argv[1]));m=d["design"] if "num_cells_by_type" in d.get("design",{}) else list(d["modules"].values())[0]
t=m["num_cells_by_type"];ff=sum(v for k,v in t.items() if "DFF" in k or "DLATCH" in k or "SDFF" in k)
print(m["num_cells"]-ff,ff)' "$1"; }

{
echo "# Public design benchmark"
echo; echo "Generated $(date -u +%F) by scripts/bench_public.sh with $("$CF" --version)$([ $HAVE_Y = 1 ] && echo ", $(yosys -V | cut -d' ' -f1-2)"). Timeout ${TIMEOUT}s per tool."
echo "Cell counts are **indicative** (different gate sets); flip-flops are listed separately. \`reject\` = CoreFlow refused the design (reason shown)."
echo; echo "| design | CoreFlow gates | FFs | status | time (s) | Yosys+ABC gates | FFs | time (s) |"
echo "|---|---:|---:|---|---:|---:|---:|---:|"
} > "$OUT"

grep -v '^\s*#' "$LIST" | while IFS='|' read -r name url top _ flags; do
  name=$(echo $name); url=$(echo $url); top=$(echo $top); flags=$(echo $flags)
  [ -z "$name" ] && continue
  [ $ALL = 1 ] || case "$WANT" in *" $name "*) ;; *) continue;; esac
  files=""; okdl=1; k=0
  for u in ${url//,/ }; do
    f="$CACHE/${name}_$k.v"; k=$((k+1))
    [ -s "$f" ] || curl -fsSL "$u" -o "$f" || { okdl=0; break; }
    files="$files $f"
  done
  [ $okdl = 1 ] || { echo "| $name | download failed | | | | | | |" >> "$OUT"; continue; }
  f="$files"
  run="$CACHE/runs/$name"; rm -rf "$run"
  s=$(date +%s%N)
  msg=$(timeout "$TIMEOUT" "$CF" synth $f --top "$top" --output "$run" --no-graphs --no-html -q $flags 2>&1); rc=$?
  e=$(date +%s%N); cft=$(( (e - s) / 100000000 )); cft="$((cft/10)).$((cft%10))"
  if [ $rc = 0 ] && [ -f "$run/reports/statistics.json" ]; then
    read -r g ff st t <<<"$(cf_json "$run/reports/statistics.json")"; cfcol="$g | $ff | $st | $t"
  elif [ $rc = 124 ]; then cfcol="timeout | | | $cft"
  else reason=$(echo "$msg" | grep -m1 -E 'error|Error' | sed 's/^.*error: //' | cut -c1-70 | tr '|' '/'); cfcol="reject | | ${reason:-exit $rc} | $cft"; fi
  ycol="n/a | | "
  if [ $HAVE_Y = 1 ]; then
    ys=$(date +%s%N)
    if timeout "$TIMEOUT" yosys -q -p "read_verilog -sv $f; hierarchy -check -top $top; synth -top $top -flatten; abc -g AND,NAND,OR,NOR,XOR,XNOR,MUX; opt_clean; tee -q -o $run.y.json stat -json" >/dev/null 2>&1; then
      ye=$(date +%s%N); read -r yg yf <<<"$(y_json "$run.y.json")"
      ycol="$yg | $yf | $(( (ye - ys) / 1000000000 ))"
    else ycol="failed | | "; fi
  fi
  echo "| $name | $cfcol | $ycol |" >> "$OUT"
  echo "done $name" >&2
done
echo "wrote $OUT"; cat "$OUT"
