# Changelog

## 0.1.0 (unreleased)

First functional version.

* Verilog-2005 combinational subset front end (lexer, parser, AST, elaboration with width inference,
  bit-level lowering, hierarchy, parameters, `always @*` symbolic execution).
* Rejection of sequential logic, latches, combinational loops, multiple drivers, undeclared/undriven
  signals, signed arithmetic and X/Z.
* Bit-level DAG IR, rule-based optimisation passes and a cost-gated pass manager.
* ROBDD, AIG (strash, rewriting, balancing) and Quine-McCluskey engines; strategies basic/bdd/aig/qm/hybrid.
* Library-driven technology mapping (3-input cut matching) with generic, NAND-only and NOR-only JSON libraries.
* Analysis, structural Verilog / JSON / DOT / SVG output, txt/JSON/CSV/HTML reports.
* Verification: independent RTL interpreter, exhaustive/random simulation, BDD proof, optional SAT miter,
  re-parse of the written netlist.
* CLI (`synth`, `verify`, `visualize`, `benchmark`), YAML configuration, Catch2 + CTest suite
  (unit, integration, negative regression, Icarus Verilog cross-checks when available).
