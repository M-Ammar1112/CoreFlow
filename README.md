# CoreFlow

CoreFlow is an open-source **combinational logic synthesis** framework written in C++20. It reads a
subset of Verilog-2005, lowers it to a bit-level Boolean network, optimises it (rule-based passes,
ROBDD, AIG, Quine-McCluskey), maps it onto a small JSON-described gate library, analyses the result,
writes a structural netlist and reports, and **verifies** the netlist against the original RTL.

It has no third-party runtime dependencies (no Yosys, no ABC, no Python in the flow). Sequential logic (single clock
domain: flip-flops with optional async reset/set, latches) is mapped to library DFF/DLATCH cells; placement, routing, clock-tree synthesis and GDSII are out of scope.

> Library area/delay numbers are **illustrative estimates** (NAND2 = 1.0), not silicon data.
> Random simulation is reported as `SIMULATION_PASSED` and is never presented as a proof.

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
coreflow synth --config configs/full_adder.yaml
coreflow verify examples/full_adder.v runs/full_adder/results/full_adder.netlist.v
coreflow visualize runs/full_adder/results/full_adder.netlist.json
coreflow benchmark examples/
```

Strategies: `basic`, `bdd`, `aig`, `qm`, `hybrid`. Objectives: `area`, `delay`, `balanced`. Libraries:
`generic`, `nand`, `nor` or your own JSON file (see `libraries/`). Exit codes: 0 success, 1 usage or
configuration error, 2 RTL rejected, 3 verification mismatch, 4 internal error.

Each run writes a directory (`runs/<design>/` by default) with `config.resolved.yaml`, `intermediate/`
(AST, Boolean networks, AIG/QM data), `results/` (structural Verilog, JSON, cell models, testbench),
`graphs/` (DOT/SVG), `reports/` (summary, optimisation, area, timing, verification, statistics JSON/CSV,
`report.html`), `logs/` and `manifest.json`.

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

* No `*`, `/`, `%`, signed arithmetic, generate/for/function/task, memories or variable bit-selects.
* `a + b + c` becomes two chained ripple adders; there is no arithmetic resubstitution or carry-lookahead
  generation, so adder-heavy designs see little gain.
* Mapping uses 3-input cuts and an area-flow heuristic, not an optimal covering. AIG rewriting is local
  (two-level), not cut-based. The SAT solver is a basic DPLL for small miters.
* Delay is a nominal per-cell sum along paths; there is no load- or slew-dependent timing and no Liberty
  parser.
* RTL signals above 64 bits cannot be checked by the independent RTL interpreter (formal and netlist
  checks still run).
* Results of the BDD and QM strategies are only adopted when the mapped cost improves, so they often
  equal `basic` on small designs (see the benchmarks).

## License

MIT, see [LICENSE](LICENSE).
