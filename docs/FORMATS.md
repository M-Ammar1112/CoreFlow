# Exchange formats

CoreFlow reads and writes the usual open logic-synthesis interchange formats, so it can sit in a larger flow
(ABC, Yosys, mockturtle, AIGER-based model checkers, ...).

| Format | Read (as `synth` input) | Written (next to the netlist) |
|---|---|---|
| Verilog / SystemVerilog | yes (the main input) | structural `*.netlist.v` (always) |
| BLIF | `coreflow synth design.blif` | `results/<name>.blif` (default) - the optimised Boolean network |
| AIGER (`aag` ASCII, `aig` binary) | `coreflow synth design.aag` / `.aig` | `results/<name>.aag`, `results/<name>.aig` (on request) |
| Yosys JSON | no | `results/<name>.yosys.json` (default) - the mapped netlist, `write_json` dialect |
| CoreFlow netlist JSON | `coreflow visualize` | `results/<name>.netlist.json` (always) |

Choose what is written with `--emit blif,aag,aig,yosys` (`--emit none` for nothing) or `output.emit` in the YAML.
The defaults are `blif` and `yosys`.

## What a BLIF / AIGER input does in the flow

The network read from the file replaces the Verilog front end; optimisation, mapping, analysis and the netlist writers
are the normal ones. Verification still runs, but there is **no RTL to interpret**, so "RTL vs netlist" becomes
"network read from the file vs netlist" (exhaustive or random simulation plus the BDD/SAT proof) and the report says so.
For sequential inputs the re-parse co-simulation is reported `INCONCLUSIVE` (it needs RTL).

Signals named `a[0] a[1] ...` (contiguous from 0) become one vector port `a`; other bracketed names are flattened
(`x[3]` alone becomes `x_3`).

## BLIF

Supported: `.model`, `.inputs`, `.outputs`, `.clock` (as an input), `.names` with on-set or off-set covers (forward
references allowed, loops rejected), `.latch in out [type control] [init]` with types `re`, `fe`, `ah`, `al`; a latch
without a type uses a rising edge of an input named `clk` (added when missing); line continuations and comments.
Latch initial values are ignored (CoreFlow does not synthesise power-up values) and a warning says so when one is
given.

Not supported, and rejected with `file:line: error:`: `.subckt` and other hierarchy, `.gate` / `.mlatch` (mapped BLIF),
`.exdc`, asynchronous latch types (`as`), more than one `.model`.

Writing: one `.names` per gate. Registers become `.latch` lines (`re`, `fe` for a falling-edge clock, `ah` for a level
latch). **Registers with an asynchronous reset or set cannot be written** (BLIF has no way to say so); the run
continues and prints a warning, use `netlist.v` / `netlist.json` / `*.yosys.json` for such designs.

## AIGER

Supported: `aag` and `aig` with the header `M I L O A` (AIGER 1.9 headers with bad-state, constraint, justice or
fairness counts are rejected), symbol table for inputs, latches and outputs, comment section. AIGER has no clock: all
latches use one implicit rising-edge clock, which the reader adds as an input named `clk` (an existing input named
`clk` is used). Latch initial values are ignored. Writing refuses registers with asynchronous reset/set, level-sensitive latches and falling-edge flip-flops (AIGER cannot
express them): such designs raise a warning and no file is written.

## Yosys JSON

`results/<name>.yosys.json` follows the layout of Yosys' `write_json`: one module with `ports` (direction, bit ids),
`cells` (library cell name as `type`, `port_directions`, `connections`) and `netnames`. It can be loaded with
`read_json` (after reading `results/coreflow_cells.v`, which defines the cells) and used with tools such as netlistsvg.
Constants are the strings `"0"` and `"1"`, as in Yosys. CoreFlow does not read Yosys JSON.

## Checked independently

The test-suite (`yosys.*` in CTest, skipped when Yosys is not installed) synthesises examples with `--emit blif,yosys`
and asks Yosys to prove the BLIF and the JSON netlist equivalent to the original RTL (SAT proof for combinational
designs, a 6-step bounded check from the all-zero state for sequential ones). Unit tests round-trip every example
through BLIF and AIGER.

## Limits

* Only combinational logic and single-clock registers without asynchronous reset/set can be exchanged as BLIF/AIGER.
* Mapped (library-cell) BLIF is not read or written; use the structural Verilog or the Yosys JSON for mapped netlists.
* There is no AIGER 1.9 property support, no multiple-model BLIF, no Yosys-JSON input.
