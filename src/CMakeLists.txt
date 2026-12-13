include(EmbedLibraries)
set(COREFLOW_EMBEDDED_LIBS "${CMAKE_CURRENT_BINARY_DIR}/builtin_libraries.cpp")
coreflow_embed_libraries("${COREFLOW_EMBEDDED_LIBS}")

add_library(coreflow_lib STATIC
  utils/diagnostics.cpp
  utils/json.cpp
  utils/yaml.cpp
  utils/logger.cpp
  ir/network.cpp
  ir/builder.cpp
  frontend/preprocess.cpp
  frontend/specialize.cpp
  frontend/lexer.cpp
  frontend/parser.cpp
  frontend/ast.cpp
  frontend/elaborator.cpp
  optimization/passes.cpp
  optimization/pass_manager.cpp
  synthesis/bdd.cpp
  synthesis/aig.cpp
  synthesis/qm.cpp
  synthesis/cost.cpp
  synthesis/strategies.cpp
  synthesis/config.cpp
  synthesis/flow.cpp
  synthesis/benchmark.cpp
  mapping/library.cpp
  mapping/liberty.cpp
  io/exchange.cpp
  mapping/netlist.cpp
  mapping/mapper.cpp
  analysis/analysis.cpp
  verification/simulator.cpp
  verification/rtl_eval.cpp
  verification/sat.cpp
  verification/equivalence.cpp
  verification/seq_model.cpp
  reporting/netlist_writer.cpp
  reporting/reports.cpp
  reporting/run_directory.cpp
  "${COREFLOW_EMBEDDED_LIBS}")
add_library(coreflow::coreflow_lib ALIAS coreflow_lib)

target_include_directories(coreflow_lib PUBLIC
  $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
  $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_compile_features(coreflow_lib PUBLIC cxx_std_20)
target_link_libraries(coreflow_lib PRIVATE coreflow_warnings PUBLIC coreflow_sanitizers)
target_compile_definitions(coreflow_lib PUBLIC
  COREFLOW_VERSION_STRING="${PROJECT_VERSION}"
  COREFLOW_ENABLE_SAT_CHECK=$<BOOL:${COREFLOW_ENABLE_SAT}>
  COREFLOW_ENABLE_GRAPHVIZ_SVG=$<BOOL:${COREFLOW_ENABLE_GRAPHVIZ}>)

install(TARGETS coreflow_lib coreflow_warnings coreflow_sanitizers
  EXPORT CoreFlowTargets
  ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
  INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
