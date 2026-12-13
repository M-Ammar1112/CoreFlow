# CoreFlow guide

CoreFlow turns a Verilog-2005 / SystemVerilog module into an optimised gate-level netlist and checks that the
netlist still behaves like the source. This package contains a **statically linked** `coreflow` executable:
it needs no installed libraries and runs on any Linux machine of the same CPU architecture (see `BUILD_INFO.txt`).

```
coreflow-<version>-<os>-<arch>/
  bin/coreflow          the tool
  examples/*.v          sample combinational designs
  examples/sequential/  flip-flop / latch / FSM designs
  examples/systemverilog/  SystemVerilog designs (arithmetic, generate, enums, structs, memories, ...)
  libraries/*.json      the built-in gate libraries (generic, nand, nor) - also usable as templates
  configs/*.yaml        sample configuration
  Guide.md  README.md  LICENSE  BUILD_INFO.txt
```

## 1. Quick start

```bash
tar xzf coreflow-*.tar.gz && cd coreflow-*/
./bin/coreflow --version
./bin/coreflow synth examples/full_adder.v
```

Optionally put it on your PATH: `export PATH="$PWD/bin:$PATH"` (or copy `bin/coreflow` to `/usr/local/bin`).

`synth` writes a run directory (default `runs/<design name>/`) and prints a summary. Open
`runs/full_adder/reports/report.html` in a browser for the full report.

## 2. Commands

| Command | Purpose |
|---|---|
| `coreflow synth <design.v>... [options]` | synthesise, map, analyse, verify, write reports |
| `coreflow synth --config <file.yaml>` | same, driven by a YAML (or JSON) configuration |
| `coreflow verify <design.v> <netlist.v> [options]` | check an existing netlist against its RTL |
| `coreflow visualize <netlist.json> [options]` | write a Graphviz DOT file (and SVG if `dot` is installed) |
| `coreflow benchmark <dir\|file.v>... [options]` | compare all strategies on a set of designs |
| `coreflow --help`, `coreflow --version` | |

### synth options

| Option | Values / default |
|---|---|
| `--top <module>` | top module (default: the only module that is not instantiated by another) |
| `--strategy` | `basic`, `bdd`, `aig`, `qm`, `hybrid` (default `hybrid`) |
| `--objective` | `area` (default), `delay`, `balanced` |
| `--library` | `generic` (default), `nand`, `nor`, or a path to your own library JSON or Liberty `.lib` file |
| `--dont-use <globs>` | comma-separated Liberty cell-name patterns to ignore (e.g. `"*lpflow*"`) |
| `--emit <list>` | extra files next to the netlist: `blif`, `aag`, `aig`, `yosys` (default `blif,yosys`; `none`) - see `docs/FORMATS.md` |
| `--output <dir>` | run directory (default `runs/<design>`) |
| `--name <name>` | design name used in file names |
| `--config <file>` | configuration file; command-line options override it |
| `--max-iterations <n>` | pass-manager iteration limit (default 10) |
| `--no-verify` | skip verification |
| `--vectors <n>`, `--seed <n>` | random simulation vectors (1000) and seed (42) |
| `--sat` | additionally run the SAT miter check |
| `--no-graphs`, `--no-html` | skip graph / HTML output |
| `-D NAME[=VALUE]`, `-I <dir>`, `-f <filelist>` | predefine a macro, add an include directory, read sources/options from a file list (repeatable) |
| `--ignore-initial` | skip `initial` blocks with a warning instead of rejecting them |
| `--x-as-zero` | resolve `x`/`z` don't-care bits in expressions to 0 (with a warning) |
| `-v`, `-q` | verbose / quiet |

Strategies in one line each: `basic` = rule-based Boolean passes; `bdd` = ROBDD resynthesis with variable
ordering and node/time limits; `aig` = and-inverter-graph strashing, rewriting, balancing; `qm` =
Quine-McCluskey two-level minimisation of small cones; `hybrid` = tries all of them per design and keeps the best.
Every result is mapped with the chosen library and **adopted only if it is strictly better** under the objective,
so the output is never worse than the unoptimised mapping.

### Exit codes

`0` success - `1` usage or configuration error - `2` RTL rejected (syntax error, unsupported construct,
latch, loop, ...) - `3` verification found a mismatch - `4` internal or I/O error.

## 3. What you get (run directory)

```
runs/<design>/
  results/      <name>.netlist.v (structural Verilog)   <name>.netlist.json   coreflow_cells.v (cell models)
                <name>_tb.v (testbench)
  reports/      summary.rpt  optimization.rpt  area.rpt  timing.rpt  verification.rpt
                statistics.json  statistics.csv  report.html
  graphs/       *.dot (and *.svg when Graphviz `dot` is on the PATH)
  intermediate/ ast, boolean_network, optimized_network, aig.json, qm.json (when those engines ran)
  logs/         run log
  config.resolved.yaml   manifest.json
```

To simulate a result with Icarus Verilog: `iverilog -o sim results/<name>.netlist.v results/coreflow_cells.v results/<name>_tb.v && vvp sim`.

## 4. Configuration file

```yaml
design:
  name: full_adder
  top: full_adder
  sources:
    - examples/full_adder.v        # relative paths are resolved from the current directory
synthesis:
  strategy: hybrid
  objective: area
  max_iterations: 10
technology:
  library: generic                  # generic | nand | nor | file.json | file.lib
  # dont_use: ["*lpflow*"]          # Liberty cell-name globs to ignore
verification:
  enabled: true
  mode: auto                       # auto | exhaustive | random
  random_vectors: 1000
  rtl_time_budget_seconds: 60        # cap on RTL-interpreter simulation time (0 = unlimited)
  seed: 42
output:
  directory: runs/full_adder
```

Unknown keys and invalid values are rejected with a message naming the problem. Run from the package directory:
`./bin/coreflow synth --config configs/full_adder.yaml`.

## 5. Verification - what the status means

| Status | Meaning |
|---|---|
| `PROVEN_EQUIVALENT` | formal proof (BDD/SAT) or exhaustive enumeration of every input combination |
| `SIMULATION_PASSED` | only seeded random vectors were compared - evidence, **not** a proof |
| `NOT_EQUIVALENT` | a counterexample was found and is printed |
| `INCONCLUSIVE` | a BDD/SAT limit was reached |
| `NOT_RUN` | verification was disabled |

Designs with up to 18 input bits are checked exhaustively by default. The RTL is evaluated by a separate
interpreter that shares no code with the synthesiser. Check any netlist with
`coreflow verify design.v netlist.v [--mode auto|exhaustive|random] [--sat]`.

## 6. Writing designs CoreFlow accepts

CoreFlow reads Verilog-2005 (`.v`) and the **synthesizable subset of SystemVerilog** (IEEE 1800-2017, `.sv`) - both
through the same front end - and handles combinational and single-clock sequential designs.

Accepted, among others: `assign`, `always @*` / `always_comb` / `always_ff` / `always_latch`, `logic` / `int` / `signed`
types, `typedef`, `enum`, packed `struct`/`union`, packages and `import`, parameters, `generate` (`for`/`if`/`case`),
functions and tasks (inlined), `for`/`repeat`/`foreach` loops with constant bounds (unrolled) with `break`/`continue`,
arrays and memories (constant or dynamic index), indexed part-selects `x[i +: 4]`, `+ - * / % **`, signed arithmetic
with `$signed`/`$unsigned`/size casts, `case`/`casez`/`inside` with wildcard labels, gate primitives (`and`, `or`, `xor`, ...),
flip-flops/latches with asynchronous reset/set, module hierarchy (named, positional, `.name`, `.*`), and the macro
preprocessor (`` `define ``, `` `ifdef ``, `` `include ``, ...). Examples are in `examples/systemverilog/`.

Rejected with a `file:line:col: error:` message: `initial`, delays, `while`/`forever` loops, interfaces, classes,
`real`/`string`, `inout`/tri-state, `x`/`z` literals outside case labels and wildcard comparisons, multiple clocks or
derived clocks, inferred latches in `always_comb`, combinational loops, multiple drivers, undriven or undeclared
signals. Division by zero gives an all-ones quotient. The complete list is in the project's `docs/VERILOG_SUBSET.md`.

Big designs: multipliers, dividers and memories expand into many gates (a 16x16 multiplier is about 1000 gates). The
tool prints what it is doing at each stage and each optimisation round (use `-q` to silence it, `-v` for more); for
netlists above 400 cells the SVG is skipped but the DOT files are written. Verification of such designs may fall back
from a BDD proof to simulation (`SIMULATION_PASSED`).

## 7. Custom gate libraries

Copy `libraries/generic.json`, edit the cells (name, input pins, a Boolean `function` such as
`"~(A & B)"` or `"S ? B : A"`, `area`, `delay`) and pass it with `--library my_lib.json`. A library must be
functionally complete; CoreFlow decomposes gates a library lacks (e.g. NAND-only). The shipped numbers
are **illustrative estimates, not silicon data**.

### Liberty libraries

`--library path/to/cells.lib` reads a Liberty file directly (the extension must be `.lib`). Supported: single-output
combinational cells with a `function` (1 to 6 inputs), rising-edge flip-flops with optional active-low asynchronous
clear or preset, and active-high latches. Skipped, with a count and an example per reason in the log: multi-output,
bus, tri-state and clock-gating cells, scan/enable flip-flops, falling-edge clocks, active-high resets, tie cells and
cells marked `dont_use`. Use `--dont-use "glob,glob"` (or `technology.dont_use` in the YAML) to exclude more, for
example low-power or clock-tree cells. Area is the Liberty `area`; delay is the mean of the cell's `cell_rise` /
`cell_fall` table entries (ns) - an **estimate**, with no slew or load modelling. `scripts/liberty_smoke.sh` runs a
smoke test on the SkyWater sky130 library (downloaded on demand, not shipped).

## 8. Troubleshooting

* `RTL rejected` - read the message; it names the file, line, column and reason.
* SVG not produced - install Graphviz (`dot`), or the netlist has more than 400 cells (too large to lay out); DOT files are still written.
* The tool seems silent for a while on a big design - run without `-q`: each stage and optimisation round is logged, and the same log is saved in `logs/synthesis.log`.
* A strategy shows 0 % gain - no strictly better mapping was found; the unoptimised mapping is kept.
* Large designs: verification may report `INCONCLUSIVE` (BDD limit) or fall back to random simulation;
  see `reports/verification.rpt` for exactly what was checked.
