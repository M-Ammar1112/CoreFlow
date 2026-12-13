# Cell libraries

CoreFlow maps onto one cell library per run (`--library`, `technology.library`). Three kinds are accepted:

| Value | Meaning |
|---|---|
| `generic`, `nand`, `nor` | built-in libraries (area relative to NAND2 = 1.0, delays in arbitrary units - illustrative, not silicon data) |
| `file.json` | your own library in CoreFlow's JSON format (see `libraries/generic.json`) |
| `file.lib` | a Synopsys **Liberty** file |

## Liberty support

Read from every `cell` group:

* `area` (library units) and, for the output pin, `function` - a Boolean expression of the input pins using `!`, `'`,
  `*`, `&`, juxtaposition (AND), `+`, `|`, `^`, parentheses and the constants 0/1. Cells with 1 to 6 inputs.
* Sequential cells: a rising-edge `ff` whose `next_state` is a single data pin, with an optional **active-low**
  asynchronous `clear` (reset to 0) or `preset` (set to 1); an active-high `latch` with a single data pin. The pin
  names (`D`, `CLK`, `RESET_B`, `Q`, ...) are taken from the file and used in the netlist.
* Delay: the **mean of all `cell_rise` / `cell_fall` table entries** on the output pin (flip-flops: clock-to-Q; setup:
  mean of the `setup_*` constraint tables), converted to ns with `time_unit`. This is a rough estimate: slew and load
  are not modelled yet, so do not compare it with a signoff STA.

Skipped, reported in the log (one line per reason with an example cell): multi-output cells (adders, tie cells),
`bus`/`bundle`/`statetable`/multi-bit cells, tri-state outputs, clock-gating cells, scan or enable flip-flops,
falling-edge clocks, active-high resets, flip-flops with both clear and preset, latches with an inverted enable,
cells with no inputs, `dont_use : true` and cells matching `--dont-use`.

`--dont-use "pat1,pat2"` (or `technology.dont_use: [...]` in the YAML) excludes cells by glob (`*`, `?`). For a
general-purpose mapping you normally want to drop clock-tree buffers, delay cells and low-power variants, for example
`--dont-use "*lpflow*,*clkbuf*,*clkdlybuf*,*dlygate*,*dlymetal*,*probe*,*bufbuf*"` for sky130_fd_sc_hd.

The smallest-area cell of a kind is preferred when CoreFlow needs a buffer or a flip-flop. The library must still be
functionally complete (an inverter and a NAND or NOR are enough; the mapper decomposes the rest) and must contain a
flip-flop kind for every register style the design uses (plain, async reset, async set), otherwise mapping stops
with a message naming the missing kind.

## Smoke test

`scripts/liberty_smoke.sh` downloads the SkyWater `sky130_fd_sc_hd` typical-corner library on demand (into the
git-ignored `bench_cache/`), synthesises six of the examples onto it and checks that verification passes. The library
is not part of this repository.

## Not supported (yet)

Liberty timing interpolation (slew/load), multiple corners, power numbers, wire load, `pg_pin` handling (power pins are
ignored), `ff` groups with expressions on `clocked_on` or `next_state`, and multi-output cells.
