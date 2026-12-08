# `cmake --build <dir> --target coreflow_benchmark` runs every strategy over examples/ and writes
# benchmark.csv / benchmark.md into <build>/benchmarks. Only added with -DCOREFLOW_BUILD_BENCHMARKS=ON.
add_custom_target(coreflow_benchmark
  COMMAND coreflow benchmark ${PROJECT_SOURCE_DIR}/examples --output ${CMAKE_CURRENT_BINARY_DIR} -q
  DEPENDS coreflow
  WORKING_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}
  COMMENT "Running the CoreFlow strategy benchmark over examples/"
  VERBATIM)
