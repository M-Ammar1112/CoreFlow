# Contributing

```
cmake --preset debug && cmake --build --preset debug -j
ctest --preset debug --output-on-failure
```

* C++20, GCC and Clang, no third-party runtime dependencies. Format with `clang-format` (repo `.clang-format`).
* Every algorithm change needs a test; every optimisation must keep `equivalent(before, after)` true -
  the property tests in `tests/unit` build random networks for this purpose.
* Do not claim more than was shown: random simulation is `SIMULATION_PASSED`, never a proof; library
  area/delay numbers are illustrative.
* Update `docs/` and the known-limitations list when behaviour changes.
* Run `cmake --preset asan` before sending changes that touch IR, BDD, AIG or the mapper.
