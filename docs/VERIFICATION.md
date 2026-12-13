# Verification

`coreflow synth` verifies by default; `coreflow verify design.v netlist.v` checks any netlist.

| Check | Method | Strength |
|---|---|---|
| RTL interpreter vs mapped netlist | independent word-level interpreter of the AST (no shared code with the elaborator), bit-parallel simulation of the netlist | exhaustive when the design has <= 18 input bits (`exhaustive_limit`), otherwise seeded random |
| Lowered network vs mapped netlist | ROBDDs in one shared manager, canonical comparison | formal proof; `INCONCLUSIVE` if the node/time limit is hit |
| SAT miter (`--sat`) | Tseitin encoding + basic DPLL | formal proof; `INCONCLUSIVE` at the decision limit |
| Written `netlist.v` | re-parsed with the generated cell models, elaborated and compared with the lowered network | same rules as above |

Overall status (`decideOverall` in `src/synthesis/flow.cpp`):

* `NOT_EQUIVALENT` if any check finds a counterexample (counterexamples are re-evaluated on both networks).
* `PROVEN_EQUIVALENT` if the RTL-vs-netlist comparison was exhaustive, or if a formal check proved the
  lowered network equal to the netlist and the RTL simulation was not run.
* `SIMULATION_PASSED` if the RTL comparison used random vectors only. When a formal proof also exists it
  covers lowered network vs netlist only, and the report says so.
* `INCONCLUSIVE` otherwise. Random simulation is never reported as a proof.

Language features: the RTL interpreter executes the same specialised (core) program as the elaborator but
implements signed/unsigned arithmetic, `* / % **`, shifts, casts and wildcard comparison independently; the
arithmetic examples under `examples/systemverilog/` are additionally cross-checked against Icarus Verilog in CTest
(division by zero excluded: CoreFlow defines it as an all-ones quotient, simulators give `x`).

Limits: RTL simulation has a time budget (`verification.rtl_time_budget_seconds`, default 60 s): on designs where
the interpreter is slow (e.g. large unrolled constant functions such as LFSR/CRC mask generators) it stops early and the
result says how many vectors were actually compared (still `SIMULATION_PASSED`, never a proof). The interpreter
handles signals up to 64 bits; BDDs can blow up on multiplier-like
structure (hence the limits and the INCONCLUSIVE status); the DPLL solver is meant for small miters.
