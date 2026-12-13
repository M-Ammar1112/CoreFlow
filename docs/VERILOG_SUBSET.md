# Supported Verilog / SystemVerilog subset

CoreFlow synthesises **Verilog-2005 and the synthesizable subset of SystemVerilog (IEEE 1800-2017, which
is also the "Verilog-2019" language level)** into a gate-level netlist. Files ending in `.sv` and `.v` are
parsed by the same front end. Combinational logic and **single-clock-domain sequential** logic are supported.

"Synthesizable subset" is the honest scope: SystemVerilog is mostly a *verification* language (classes,
interfaces, randomisation, assertions, DPI, ...) and none of that describes hardware. Everything
that does describe hardware and is listed below is supported; everything else is rejected with a
`file:line:col: error:` message. Nothing is silently ignored, with the single exception of
concurrent/immediate **assertions** (`assert`, `assume`, `cover`), which have no hardware meaning.

## How the front end works

```
source -> preprocessor -> lexer -> parser (surface AST) -> specializer -> core AST -> elaborator -> Boolean network
                                                                                 \-> RTL interpreter (verification)
```

The *specializer* resolves everything that is static: parameters, `generate`, loop unrolling, function/task
inlining, typedefs/enums/structs, packages, memories. Its output is the small "core" language that the
elaborator lowers to gates and that the independent RTL interpreter executes for verification.

## Accepted

**Preprocessor**: `` `define `` (with arguments), `` `undef ``, `` `ifdef `` / `` `ifndef `` / `` `elsif `` / `` `else `` /
`` `endif ``, `` `include `` (searched relative to the including file), `` `timescale `` / `` `default_nettype `` (ignored).

**Source options and real-world idioms**

* Command line: `-D NAME[=VALUE]`, `-I dir`, `-f filelist` (also `design.defines`, `design.include_dirs` in the YAML
  config). A file list has one source per line, `//` and `#` comments, `-D`, `-I`, nested `-f`, `+define+A=1+B` and
  `+incdir+dir` entries; relative paths are relative to the current directory.
* `SYNTHESIS` is predefined (like Yosys and commercial tools), so `` `ifndef SYNTHESIS `` simulation-only code is skipped.
* Escaped identifiers (`\count[0] `) are accepted, and written back escaped in the netlist.
* String literals are 8-bit-per-character vectors (up to 8 characters), as in standard Verilog. Longer strings
  (e.g. `parameter STYLE = "FIBONACCI"`) become a 64-bit hash with a warning: only `==` / `!=` against another
  string is meaningful.
* `$error` / `$fatal` / `$warning` / `$info` at module or generate level are evaluated at elaboration (an error
  aborts with the message; a warning is reported). Inside processes they stay ignored.
* Unpacked `struct { ... }` is accepted and given the packed layout (unpacked unions are rejected).
* Function-local arrays (`reg [7:0] t [0:3];` inside a function) are supported and unrolled like memories.
* `{0{x}}` (zero replication, e.g. `{W-N{1'b0}}` with `W == N`) yields no bits; a negative count is an error.
* `--ignore-initial`: `initial` blocks and `reg x = value;` declaration initialisers are skipped with a warning
  (power-up values are not synthesised). Without the option they are rejected, so the behaviour is never silently changed.
* `--x-as-zero`: `x`/`z` ("don't care") bits in ordinary expressions are resolved to 0 with a warning, in the
  synthesised netlist and in the RTL reference interpreter alike. Without the option they are rejected.
* A signal that is read but never driven is an error only when the undriven bit can reach an output or a
  register; otherwise it is a warning (the value is unused).
* Registers whose value can never reach an output (directly or through other registers) are removed, and the
  log says how many.
* Constant conditions (parameter switches) prune the dead branch of `if`, `?:`, `&&`, `||`, so code that is only
  reachable for another parameter value is not elaborated.

**Declarations and types**

* ANSI and non-ANSI module headers; `input`, `output`, `wire`, `reg`, `logic`, `bit`, `byte`, `shortint`, `int`,
  `longint`, `integer`, `signed` / `unsigned`, constant ranges (ascending or descending).
* Packed multi-dimensional arrays (`logic [3:0][7:0] x`), unpacked arrays / **memories** (`logic [7:0] mem [0:15]`,
  `mem [16]`) with constant or **dynamic** indices (read -> multiplexer tree, write -> decoder).
* `typedef` (aliases), `enum` (with a base type, explicit or auto-numbered values), `struct packed`, `union packed`,
  member access `s.field` (read and write), assignment patterns `'{...}` for packed structs/arrays.
* `parameter` / `localparam` (typed or untyped) with constant expressions and `#(...)` overrides (named,
  positional, `.*`).
* `package` / `endpackage`, `import pkg::*;`, `import pkg::name;`, `pkg::name`; declarations in `$unit`.

**Statements and processes**

* `assign`, `wire x = expr;`, `always @*`, `always @(a or b)`, `always_comb`, `always_latch`, `always_ff`,
  `always @(posedge clk [or negedge rst_n])`. Blocking `=` in combinational blocks, non-blocking `<=` in clocked ones.
* `if` / `else`, `case`, `casez`, `casex`, `case ... inside`, `unique` / `unique0` / `priority` qualifiers,
  wildcard labels (`4'b1??0`), `default`.
* Loops with constant bounds are **unrolled**: `for` (including `int i` declared in the loop and `i++`, `i += n`),
  `repeat`, `foreach`; `break` and `continue` inside them.
* `function` / `task` (`automatic` or static) with `input` / `output` / `inout` arguments, default arguments,
  local variables, `return`, nested calls, constant functions in parameter expressions. They are inlined; recursion is rejected.
* `generate` (`for`, `if`, `case`, named blocks, `genvar`, nested) -- also without the `generate` keyword.
* Module hierarchy: named, positional, `.name` and `.*` port connections, parameter overrides.
* Gate primitives: `and nand or nor xor xnor not buf` (any number of inputs, optional instance names).

**Expressions**

* Bitwise, reduction (`& ~& | ~| ^ ~^`), logical, comparison, `==?` / `!=?` (wildcard), `inside`, `?:`,
  concatenation, replication, bit/part-select, **indexed part-select** (`x[i +: 4]`, `x[i -: 4]`) with dynamic
  `i`, dynamic bit-select.
* Arithmetic: `+ - * / % **`, unary `+ -`, shifts `<< >> <<< >>>`.
  `*` is an array multiplier, `/` and `%` are restoring dividers (signed and unsigned); `**` needs a constant
  exponent or base 2. Division by zero yields an all-ones quotient and a remainder equal to the dividend (documented, deterministic;
  a simulator would give `x`).
* **Signed arithmetic** with the IEEE context rules: `signed` declarations, `$signed`, `$unsigned`,
  size casts `8'(x)`, signed casts `signed'(x)`, sign extension, signed comparison, arithmetic shift `>>>`.
* Literals in binary/octal/decimal/hex with optional size and `s` flag; fill literals `'0`, `'1`; `x`/`z`/`?`
  digits **only** in case labels, `==?`, `!=?` and `inside` (CoreFlow synthesises 2-state logic).
* System functions: `$clog2 $bits $size $high $low $left $right $signed $unsigned $countones $onehot $onehot0
  $isunknown $pow` (constant-evaluable where the standard requires it).

**Sequential**: flip-flops, latches, asynchronous reset/set (active high/low, constant reset value), rising/falling
clock edge, enable folding, synchronous reset. See the table below for the limits.

Widths follow the standard context-determined rules (operands extended to the widest of the target and the
operands; comparison operands use the larger operand width; signedness is propagated through the expression).

## Rejected, with a diagnostic

| Construct | Reason |
|---|---|
| `initial` (unless `--ignore-initial`), `final`, delays (`#5`), `wait`, event controls inside a process, `fork` | not synthesizable |
| `interface` / `modport`, `class`, `program`, `checker`, DPI, randomisation, `string`, `real`, `event`, dynamic / associative arrays, queues | not hardware, or not supported |
| unpacked `union`, `parameter type`, arrays of module instances, hierarchical references (`top.a.b`) | not implemented |
| `while` / `do-while` / `forever` loops, recursion | no static bound |
| `inout`, tri-state (`z`), `wand`/`wor`, `supply0/1` | 2-state logic only |
| `x`, `z`, `?` literals outside wildcard contexts (unless `--x-as-zero`) | CoreFlow is 2-state |
| `**` with a non-constant exponent (other than base 2) | not implemented |
| more than one clock, derived/gated clocks or resets (clock/reset must be a top-level input, optionally inverted) | single clock domain only |
| non-constant reset values, more than one asynchronous reset | |
| non-blocking `<=` in a combinational block, mixing `=` and `<=` on one bit | |
| combinational loops (checked per bit) | not a DAG |
| multiple drivers, undriven outputs/internal wires, undeclared signals, assignment to an input | |
| inferred latches in `always_comb` (a latch in a plain `always @*` is allowed unless `--no-latches`) | |
| literals / signals wider than 64 bits in the RTL reference interpreter | verification limit; synthesis itself has no width cap other than memory |

## Semantics worth knowing

* A dynamic read index that is out of range returns the last element; out-of-range dynamic writes are dropped.
* Memories are flattened into one signal per word (`mem[i]`); a synchronous-write memory therefore becomes
  `depth x width` flip-flops. Keep depth small -- this is logic synthesis, not a memory compiler.
* A function result that is not assigned on every path defaults to 0 (never a latch).
* Large multipliers/dividers produce large netlists (a 16x16 multiplier is ~1000 gates). Graphviz SVG rendering is skipped for
  netlists above 400 cells (DOT is always written).
