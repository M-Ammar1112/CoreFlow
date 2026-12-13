# CoreFlow

CoreFlow is an open-source **logic synthesis** framework written in C++20. It reads Verilog-2005 and the
synthesizable subset of **SystemVerilog (IEEE 1800-2017 / "Verilog-2019")**, lowers it to a bit-level Boolean network, optimises it (rule-based passes,
ROBDD, AIG, Quine-McCluskey), maps it onto a small JSON-described gate library, analyses the result,
writes a structural netlist and reports, and **verifies** the netlist against the original RTL.

It has no third-party runtime dependencies (no Yosys, no ABC, no Python in the flow). Sequential logic (single clock
domain: flip-flops with optional async reset/set, latches) is mapped to library DFF/DLATCH cells; placement, routing, clock-tree synthesis and GDSII are out of scope.

Supported language features include `logic`/`int`/`signed` types, `always_ff`/`always_comb`, `typedef`/`enum`/packed
`struct`, packages, `generate`, functions/tasks, loops (unrolled), memories, `* / % **`, signed arithmetic, casts,
`casez`/`inside`, gate primitives and a macro preprocessor. See [docs/VERILOG_SUBSET.md](docs/VERILOG_SUBSET.md)
for the exact list; anything outside it is rejected with a located error, never silently ignored.

> **Status: v0.2.0, alpha.** CoreFlow is a small, readable logic synthesis tool for learning, research and quick
> experiments with custom gate libraries. It is **not** a replacement for Yosys + ABC or a complete flow like
> OpenLane, and its optimisation and mapping quality is well behind ABC. See [How it compares](#how-it-compares).

> Library area/delay numbers are **illustrative estimates** (NAND2 = 1.0), not silicon data.
> Random simulation is reported as `SIMULATION_PASSED` and is never presented as a proof.

## How it compares

| | CoreFlow | Yosys + ABC | OpenLane / OpenROAD |
|---|---|---|---|
| Scope | RTL to mapped netlist, with built-in verification | RTL to netlist, large pass ecosystem | full RTL to GDSII flow |
| Language | synthesizable SystemVerilog subset, one clock | most Verilog/SV (more with plugins) | via Yosys |
| Mapping | 3-input cuts, JSON libraries and Liberty (area + estimated delay) | mature, timing-driven, Liberty | real PDKs |
| Placement, routing, timing sign-off | no | no | yes |

Where CoreFlow is different: verification is part of every run (an independent RTL interpreter, BDD proofs,
exhaustive simulation, honest `SIMULATION_PASSED` vs `PROVEN_EQUIVALENT` statuses); the whole pipeline (parser,
BDD, AIG, Quine-McCluskey, mapper) is a few readable C++20 files with no external tools; a gate library is a tiny
JSON file; and it ships as one static binary. Use Yosys/OpenLane for real chips; use CoreFlow to learn, teach,
prototype algorithms, or map small blocks onto a custom gate set. It has only been tested on its own examples
so far: please report designs it rejects or mis-handles.

## Build

Requirements: a C++20 compiler (GCC or Clang), CMake >= 3.24, Ninja or Make. Tests use Catch2 v3
(found with `find_package`, otherwise fetched). Optional: Graphviz `dot` (SVG output), Icarus Verilog
(extra regression tests).

```
cmake --preset release && cmake --build --preset release -j
ctest --preset release --output-on-failure
```

Clean and rebuild from scratch:

```
# remove the build tree (presets build into build/<preset>/)
rm -rf build/release
cmake --preset release && cmake --build --preset release -j

# or, keeping the configuration, only remove built objects first
cmake --build --preset release --target clean
cmake --build --preset release -j

# without presets
rm -rf build && cmake -S . -B build -DCMAKE_BUILD_TYPE=Release && cmake --build build -j
```

The executable is `build/release/app/coreflow` (or `build/app/coreflow` without presets).
`rm -rf build` removes only generated files; sources are never touched. Add `-DCOREFLOW_BUILD_TESTS=OFF`
to skip Catch2 and the tests.

Presets: `debug`, `release`, `asan` (address + UB sanitizers), `ci`, `make-release` (Unix Makefiles).
CMake options: `COREFLOW_BUILD_TESTS`, `COREFLOW_BUILD_BENCHMARKS`, `COREFLOW_ENABLE_SANITIZERS`,
`COREFLOW_ENABLE_GRAPHVIZ`, `COREFLOW_ENABLE_SAT`, `COREFLOW_WARNINGS_AS_ERRORS`.
`cmake --install build --prefix <dir>` installs the `coreflow` executable, the `coreflow_lib` library,
headers and a CMake package.

## Use

```
coreflow synth examples/full_adder.v --strategy hybrid --objective area --library generic
coreflow synth examples/systemverilog/mac_pipe.sv      # SystemVerilog works the same way
coreflow synth -f files.f -DWIDTH=16 -I rtl/include --top soc   # file lists, defines, include dirs
coreflow synth --config configs/full_adder.yaml
coreflow verify examples/full_adder.v runs/full_adder/results/full_adder.netlist.v
coreflow visualize runs/full_adder/results/full_adder.netlist.json
coreflow benchmark examples/
```

Source options: `-D NAME[=VALUE]`, `-I dir`, `-f filelist`, `--ignore-initial` (skip `initial` blocks with a warning),
`--x-as-zero` (resolve `x` don't-care bits to 0). `SYNTHESIS` is predefined. See [docs/VERILOG_SUBSET.md](docs/VERILOG_SUBSET.md).

Inputs may also be **BLIF** or **AIGER** files (`coreflow synth design.blif`); `--emit blif,aag,aig,yosys` writes the
optimised network / the mapped netlist as BLIF, AIGER or Yosys-compatible JSON (default `blif,yosys`). See
[docs/FORMATS.md](docs/FORMATS.md).

Strategies: `basic`, `bdd`, `aig`, `qm`, `hybrid`. Objectives: `area`, `delay`, `balanced`. Libraries:
`generic`, `nand`, `nor`, your own JSON file (see `libraries/`) or a **Liberty `.lib`** file (`--library cells.lib`, optionally
`--dont-use "*lpflow*,*_16"`; see [docs/LIBRARIES.md](docs/LIBRARIES.md)). Exit codes: 0 success, 1 usage or
configuration error, 2 RTL rejected, 3 verification mismatch, 4 internal error.

Each run writes a directory (`runs/<design>/` by default) with `config.resolved.yaml`, `intermediate/`
(AST, Boolean networks, AIG/QM data), `results/` (structural Verilog, JSON, cell models, testbench),
`graphs/` (DOT/SVG), `reports/` (summary, optimisation, area, timing, verification, statistics JSON/CSV,
`report.html`), `logs/` and `manifest.json`.

### Progress log

By default `synth` prints what it is doing, stage by stage, so that large designs do not look hung: sources parsed
(lines, modules), elaboration (parameters, generate, unrolling, inlining), size of the Boolean network, baseline
mapping, each optimisation round (AIG rewrite/balance, BDD/QM cones accepted or rejected with the resulting
area/delay/cells), technology mapping, analysis and every verification step. `-q` shows warnings and errors only,
`-v` adds debug output; the full log is always saved to `logs/synthesis.log`. For netlists above 400 cells the SVG
rendering is skipped (Graphviz cannot lay them out in reasonable time); the DOT files are still written.

## Verification

| Status | Meaning |
|---|---|
| `PROVEN_EQUIVALENT` | BDD/SAT proof, or exhaustive enumeration of all input combinations |
| `SIMULATION_PASSED` | seeded random vectors only (evidence, not proof) |
| `NOT_EQUIVALENT` | a counterexample was found and is reported |
| `INCONCLUSIVE` | BDD/SAT limit reached |
| `NOT_RUN` | verification disabled or unavailable |

The RTL is evaluated by a separate word-level interpreter that shares no code with the elaborator, the
mapped netlist is simulated bit-parallel, a BDD proof compares the lowered network with the mapped one,
and the written `netlist.v` is re-parsed and checked again. Designs up to 18 input bits are checked
exhaustively by default.

## Documentation

* [docs/VERILOG_SUBSET.md](docs/VERILOG_SUBSET.md) - what is accepted and what is rejected
* [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) - modules and data flow
* [docs/VERIFICATION.md](docs/VERIFICATION.md) - what each check proves
* [docs/BENCHMARKS.md](docs/BENCHMARKS.md) - measured strategy comparison on `examples/`

## Known limitations

* SystemVerilog support is the **synthesizable subset**: no interfaces, classes, `initial`, delays, `while`
  loops, dynamic arrays, `real`/`string`, `parameter type`, unpacked structs, arrays of instances or hierarchical
  references (full list in [docs/VERILOG_SUBSET.md](docs/VERILOG_SUBSET.md)). Designs are 2-state: `x`/`z`
  are accepted only in case labels and wildcard comparisons.
* Division by zero gives an all-ones quotient (a simulator would give `x`); multipliers and dividers are plain
  array/restoring structures, so large ones (32x32) produce big netlists and slow BDD proofs (the flow falls back to
  simulation, reported as `SIMULATION_PASSED`).
* Memories are flattened to flip-flops (one per bit); there is no RAM macro mapping.
* `a + b + c` becomes two chained ripple adders; there is no arithmetic resubstitution or carry-lookahead
  generation, so adder-heavy designs see little gain.
* Mapping uses 3-input cuts and an area-flow heuristic, not an optimal covering. AIG rewriting is local
  (two-level), not cut-based. The SAT solver is a basic DPLL for small miters.
* Delay is a nominal per-cell sum along paths; there is no load- or slew-dependent timing. The Liberty reader takes
  `area` and a table-mean delay only (see docs/LIBRARIES.md for what it skips).
* RTL signals above 64 bits cannot be checked by the independent RTL interpreter (formal and netlist
  checks still run).
* Results of the BDD and QM strategies are only adopted when the mapped cost improves, so they often
  equal `basic` on small designs (see the benchmarks).

## License

MIT, see [LICENSE](LICENSE).
