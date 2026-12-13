# Changelog

## Unreleased (0.2.0 in development)

* Benchmarks: results of `scripts/bench_public.sh` on picorv32, the EPFL suite and small open-source blocks are in
  docs/BENCHMARKS.md, including the known quality gap on sequential designs.
* Not in 0.2.0 (still rejected with a located error): `parameter type`, arrays of module instances, `while` loops,
  hierarchical references, top-level `inout`.
* New: BLIF and AIGER (`aag`/`aig`) input to `synth`, BLIF/AIGER output and Yosys-compatible JSON netlists (`--emit`,
  `output.emit`; default `blif,yosys`). Registers with asynchronous reset/set are refused by BLIF/AIGER (warning, no file).
  Cross-checked by Yosys in CTest (`yosys.*`). See docs/FORMATS.md.
* New: Liberty (`.lib`) reader (`--library cells.lib`, `--dont-use`, `technology.dont_use`): combinational cells, rising-edge
  flip-flops with active-low async clear/preset, latches; area and a table-mean delay estimate; skipped cells are
  reported. Flip-flop pin names now come from the library. `scripts/liberty_smoke.sh` runs sky130 (downloaded, not shipped).
* `scripts/bench_public.sh`: runs CoreFlow (and Yosys+ABC when installed) on public designs (picorv32 and the EPFL
  suite are downloaded on demand, never committed) and writes a Markdown table; list in `benchmarks/public_designs.txt`.
* CLI/config: `-D`, `-I`, `-f filelist`, `--ignore-initial`, `--x-as-zero`; `SYNTHESIS` is predefined.
* Fixed: netlists with escaped identifiers (`\count[0] `) were written unescaped and could not be re-read.
* New: string literals as vectors; dead-branch pruning for constant conditions; removal of registers that cannot
  influence any output; time budget for per-cone QM/BDD resynthesis (`optimization.cone_time_budget_seconds`).
* Fixed: an RTL-interpreter limit (signals wider than 64 bits) was reported as `NOT_EQUIVALENT` for the re-parse check;
  it is now `INCONCLUSIVE` with the reason.
* New: unpacked structs, module/generate-level `$error`/`$fatal`/`$warning`, long string parameters (hashed, equality
  only, with a warning), function-local arrays, zero replication, `reg x = v;` initialisers under `--ignore-initial`;
  "never driven" is an error only if the bit reaches an output or register.
* New: `verification.rtl_time_budget_seconds` (default 60) bounds RTL-interpreter simulation; truncated runs are reported
  with the number of vectors actually compared.

## 0.1.0 - 2026-12-13 (alpha)

### SystemVerilog (IEEE 1800-2017 synthesizable subset)

* New preprocessor (`define/`ifdef/`include), full SystemVerilog lexer and parser, and a *specializer* pass that
  resolves parameters, packages, typedefs/enums/packed structs and unions, `generate`, loop unrolling, function/task
  inlining and memories before elaboration (shared by the elaborator and the RTL interpreter).
* Signed arithmetic with IEEE context rules, `* / % **`, `>>>`, casts, `inside`, wildcard `casez`/`==?`, indexed
  part-selects and dynamic bit/word selects, gate primitives, `logic`/`int`/`always_ff`/`always_comb`.
* Progress log for big designs (parse/elaborate/map/optimise/verify stages), SVG rendering skipped above 400 cells.
* `examples/systemverilog/` (15 designs), unit tests against C++ reference models, Icarus `-g2012` cross-checks.
* Fixed: function results not assigned on every path no longer infer latches; constant-false `if` guards around
  out-of-range indices (after unrolling) are pruned instead of rejected.

### Sequential synthesis

* Flip-flops, latches, asynchronous reset/set, sequential verification (`DFF`/`DFFR`/`DFFS`/`DLATCH` cells).

### Core

First functional version.

* Verilog-2005 combinational subset front end (lexer, parser, AST, elaboration with width inference,
  bit-level lowering, hierarchy, parameters, `always @*` symbolic execution).
* Rejection of combinational loops, multiple drivers, undeclared/undriven signals and X/Z values.
* Bit-level DAG IR, rule-based optimisation passes and a cost-gated pass manager.
* ROBDD, AIG (strash, rewriting, balancing) and Quine-McCluskey engines; strategies basic/bdd/aig/qm/hybrid.
* Library-driven technology mapping (3-input cut matching) with generic, NAND-only and NOR-only JSON libraries.
* Analysis, structural Verilog / JSON / DOT / SVG output, txt/JSON/CSV/HTML reports.
* Verification: independent RTL interpreter, exhaustive/random simulation, BDD proof, optional SAT miter,
  re-parse of the written netlist.
* CLI (`synth`, `verify`, `visualize`, `benchmark`), YAML configuration, Catch2 + CTest suite
  (unit, integration, negative regression, Icarus Verilog cross-checks when available).
