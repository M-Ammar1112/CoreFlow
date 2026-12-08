# CoreFlow architecture and roadmap

CoreFlow is a small, self-contained combinational logic synthesis tool: Verilog-2005 subset in,
structural gate-level Verilog out. Every algorithm (parser, optimiser, ROBDD, AIG, Quine-McCluskey,
mapper, verifier) is implemented in this repository. There is no dependency on Yosys, ABC or any other
EDA tool; Graphviz (`dot`) is only used, optionally, to render SVG.

## Data flow

```
 Verilog text ──Lexer──▶ tokens ──Parser──▶ AST (frontend/ast.hpp)
                                              │
                          Elaborator (symbol table, width inference, semantic checks,
                          hierarchy flattening, bit-level lowering)
                                              ▼
                              Boolean network  (ir/network.hpp, a bit-level DAG)
                                              │
                    ┌─────────── synthesis strategies (synthesis/strategies.cpp) ────────────┐
                    │ basic : pass manager (optimization/)                                    │
                    │ bdd   : ROBDD build (3 variable orders) → MUX network → cleanup         │
                    │ aig   : AIG build → rewrite/balance → gate network → cleanup            │
                    │ qm    : per-output Quine-McCluskey on small cones                       │
                    │ hybrid: basic + AIG + selective BDD / QM cone replacement               │
                    └─────────────────────────────────────────────────────────────────────────┘
                                              ▼   (every candidate is mapped & costed;
                                                   a candidate that worsens the cost is rejected)
                              optimised Boolean network
                                              │  Mapper (mapping/): legalisation/decomposition for the
                                              │  library, 3-input cut enumeration, truth-table matching,
                                              │  area-flow / arrival DP, cover extraction
                                              ▼
                              MappedNetlist (mapping/netlist.hpp)
                                              │
              Analysis (area, depth, fan-out, arrival, critical path) · Reports · Verilog/JSON/DOT writers
                                              ▼
                       Verification: RTL AST interpreter vs. mapped-netlist simulation,
                       BDD proof (lowered network ≡ netlist), re-parse of the written netlist.v
```

The AST, the Boolean network and the mapped netlist are three separate representations
(`frontend::Module`, `ir::Network`, `mapping::MappedNetlist`).

## Modules

| Directory      | Responsibility |
|----------------|----------------|
| `utils`        | diagnostics with source locations, JSON, YAML subset, logger, stage timers, truth tables |
| `frontend`     | lexer, AST, recursive-descent parser, elaborator (semantic checks + bit-level lowering) |
| `ir`           | `Network` DAG (topo sort, cycle detection, cones, fan-out, replace, dead-node removal), rule-driven `NetBuilder` with structural hashing |
| `optimization` | independently switchable Boolean passes and the iterative pass manager |
| `synthesis`    | ROBDD, AIG, Quine-McCluskey, strategies, cost model, flow driver, configuration |
| `mapping`      | JSON cell library, mapped netlist, technology mapper |
| `analysis`     | area / depth / fan-out / arrival-time / critical-path analysis |
| `verification` | bit-parallel simulators, independent RTL interpreter, equivalence checker |
| `reporting`    | netlist writers (Verilog, JSON, DOT), reports (txt, JSON, CSV, HTML), run directory layout |

## Design decisions

* **Placeholders for loop detection.** During elaboration every signal bit is a `BUFFER` placeholder
  that is later connected to its driver. Combinational loops then show up as real cycles in the
  graph, at bit granularity, and are reported with the signal names on the cycle.
* **Always blocks** are executed symbolically: the state maps each assigned bit to a network node,
  `if`/`case` merge states with MUXes, and a bit that is not assigned on every path is reported
  as an inferred latch.
* **Cost-gated optimisation.** Every pass/strategy result is mapped with the selected library and
  accepted only if the cost tuple (objective, gates, depth) strictly improves. Hence the output is
  never worse than the lowered input under the selected objective.
* **Honest verification.** Exhaustive/random simulation and BDD proof are separate results
  with separate statuses; random simulation is never reported as a proof (see `docs/VERIFICATION.md`).
* **Determinism.** No hashing of pointers, no unordered iteration that affects output, seeded RNG.

## Roadmap

| Phase | Content | Status |
|-------|---------|--------|
| 1 | CMake, lexer, parser, AST, elaboration, Boolean network, basic optimisation, generic mapping, Verilog export, simulation, CLI | done |
| 2 | ROBDD, AIG, QM, pass manager, hybrid strategy | done |
| 3 | cost-based cut mapping, area/timing analysis, critical path | done |
| 4 | YAML config flow, reports (txt/json/csv/html), DOT/SVG, equivalence checking, benchmark comparison | done |
| 5 | documentation, CI, install/export, contribution guide | done |
| next | cut-based AIG rewriting, Liberty parsing, a stronger (CDCL) SAT solver than the current DPLL miter check, LUT mapping, ISCAS-85 (license permitting), multiplier/divider lowering | open |

## Testing

`tests/unit` (JSON/YAML/config, lexer/parser, elaboration, network, passes, BDD, AIG, QM, mapping,
simulation, RTL interpreter, SAT), `tests/integration` (every example x strategy, NAND/NOR libraries,
cost gating, determinism), `tests/regression` (17 invalid designs that must be rejected with a located
message) and CLI tests. When Icarus Verilog is installed, every example is also synthesised with four
strategy/library/objective combinations and the generated netlist is simulated against the RTL in
`iverilog`, which provides a check independent of CoreFlow's own simulators. Property tests compare
random networks before and after each pass, AIG conversion, BDD round trip, QM and mapping.
