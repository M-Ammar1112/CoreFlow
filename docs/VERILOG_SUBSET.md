# Supported Verilog subset

CoreFlow synthesises **combinational** Verilog-2005. Everything outside this page is rejected with a
`file:line:col: error:` message; nothing is silently ignored.

## Accepted

* `module` with ANSI (`module m(input [3:0] a, output y);`) or non-ANSI headers; `input`, `output`,
  `wire`, `reg` declarations with constant ranges (ascending or descending), `output reg`.
* `parameter` / `localparam` with constant expressions and `#(...)` overrides (named or positional).
* Continuous assignments `assign lhs = expr;` and `wire x = expr;`.
* `always @(*)`, `always @*` and `always @(a or b, c)` with **blocking** assignments, `begin/end`,
  `if/else`, `case` (with `default`, multiple labels). Signals not assigned on every path are reported as
  inferred latches. A `case` whose constant labels cover every value of the subject needs no `default`.
* Operators: `~ & | ^ ~^ ^~`, reductions, `! && ||`, `+ - ` (binary and unary), `== != < <= > >=`,
  `<< >>` (constant or variable shift amount), `?:`, concatenation, replication, bit-select and
  part-select with **constant** indices.
* Number literals in binary/octal/decimal/hex with optional size, up to 64 bits.
* Module hierarchy (named or positional port connections). The top module is auto-detected or given by `--top`.
* Gate primitives are not supported (use expressions).

Widths follow the Verilog context-determined rules (operands are extended to the widest of the
assignment target and the operands; comparison operands use the larger operand width).

## Rejected, with a diagnostic

| Construct | Reason |
|---|---|
| `always @(posedge/negedge ...)`, `initial`, non-blocking `<=` | sequential logic is out of scope |
| latch (incomplete `if`/`case`) | would need state |
| combinational loops (checked per bit) | not a DAG |
| multiple drivers, undriven outputs/internal wires, undeclared signals, assignment to an input | |
| `signed`, `$signed`, arithmetic shift `>>>` | signed semantics not implemented |
| `x`, `z`, `?` in literals | CoreFlow is 2-state |
| `*`, `/`, `%`, `**` | not implemented |
| `generate`, `for`/`while`, `function`, `task`, arrays/memories, `inout`, tri-state | not implemented |
| variable bit/part selects (`a[i]`) | only constant selects |
| literals / signals wider than 64 bits in the RTL reference interpreter | verification limit; synthesis itself has no width cap other than memory |
