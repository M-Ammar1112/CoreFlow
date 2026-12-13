# CoreFlow architecture and roadmap

CoreFlow is a small, self-contained logic synthesis tool: Verilog-2005 / synthesizable SystemVerilog (IEEE 1800-2017) in,
structural gate-level Verilog out. Every algorithm (parser, optimiser, ROBDD, AIG, Quine-McCluskey,
mapper, verifier) is implemented in this repository. There is no dependency on Yosys, ABC or any other
EDA tool; Graphviz (`dot`) is only used, optionally, to render SVG.

## Data flow

```
 Verilog/SV text ──Preprocessor (`define, `ifdef, `include)──▶ Lexer ──▶ tokens
                                              │ Parser
                                              ▼
                                   surface AST (frontend/ast.hpp: types, generate, functions, ...)
                                              │ Specializer (frontend/specialize.cpp): per-module and
                                              │ per-parameter-set, resolves parameters, packages, typedefs,
                                              │ enums, structs, generate, loop unrolling, function/task
                                              │ inlining, memories -> a small "core" AST
                                              ▼
                          Elaborator (symbol table, width/sign inference, semantic checks,
                          hierarchy flattening, bit-level lowering, multiplier/divider/shifter generation)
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
| `frontend`     | preprocessor, lexer, AST, recursive-descent parser, specializer (static elaboration to the core AST), elaborator (semantic checks + bit-level lowering) |
| `ir`           | `Network` DAG (topo sort, cycle detection, cones, fan-out, replace, dead-node removal), rule-driven `NetBuilder` with structural hashing |
| `optimization` | independently switchable Boolean passes and the iterative pass manager |
| `synthesis`    | ROBDD, AIG, Quine-McCluskey, strategies, cost model, flow driver, configuration |
| `mapping`      | JSON and Liberty cell libraries, mapped netlist, technology mapper |
| `analysis`     | area / depth / fan-out / arrival-time / critical-path analysis |
| `verification` | bit-parallel simulators, independent RTL interpreter, equivalence checker |
| `io`           | BLIF and AIGER readers/writers, Yosys-compatible JSON writer |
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
* **One specializer, two consumers.** Everything static (generate, unrolling, inlining, typedefs, packages,
  memories) is expanded once, by the specializer, into the small core language. The elaborator lowers that to
  gates and the independent RTL interpreter executes it for verification, so the language-level desugaring
  is shared but the *arithmetic* (signed/unsigned semantics, multiplier, divider, shifts, casts, wildcard
  matching) is implemented separately in each and cross-checked by the verifier and by Icarus Verilog.
* **Progress logging.** `runSynthesis` reports every stage (parse, elaborate, baseline map, optimise, map,
  analyse, verify) through the `Logger`; strategies add per-round AIG/BDD/QM messages. The console shows
  Info and above (`-q`: warnings/errors, `-v`: debug) and `logs/synthesis.log` always has everything.
* **Determinism.** No hashing of pointers, no unordered iteration that affects output, seeded RNG.

## Roadmap

| Phase | Content | Status |
|-------|---------|--------|
| 1 | CMake, lexer, parser, AST, elaboration, Boolean network, basic optimisation, generic mapping, Verilog export, simulation, CLI | done |
| 2 | ROBDD, AIG, QM, pass manager, hybrid strategy | done |
| 3 | cost-based cut mapping, area/timing analysis, critical path | done |
| 4 | YAML config flow, reports (txt/json/csv/html), DOT/SVG, equivalence checking, benchmark comparison | done |
| 5 | documentation, CI, install/export, contribution guide | done |
| 6 | sequential synthesis: DFF/DFFR/DFFS/DLATCH, async reset/set, sequential verification | done |
| 7 | SystemVerilog (1800-2017) synthesizable subset: preprocessor, specializer, signed arithmetic, `* / % **`, generate, functions, enums/structs/packages, memories, progress logging | done |
| next | cut-based AIG rewriting, Liberty timing tables (slew/load), a stronger (CDCL) SAT solver than the current DPLL miter check, LUT mapping, multi-clock domains, interfaces, `parameter type`, RAM macro mapping | open |

## Testing

`tests/unit` (JSON/YAML/config, lexer/parser, elaboration, SystemVerilog features checked against C++ reference models, network, passes, BDD, AIG, QM, mapping,
simulation, RTL interpreter, SAT), `tests/integration` (every example x strategy, NAND/NOR libraries,
cost gating, determinism), `tests/regression` (invalid designs that must be rejected with a located
message) and CLI tests. When Icarus Verilog is installed, every example is also synthesised with four
strategy/library/objective combinations and the generated netlist is simulated against the RTL in
`iverilog`, which provides a check independent of CoreFlow's own simulators. Property tests compare
random networks before and after each pass, AIG conversion, BDD round trip, QM and mapping.
