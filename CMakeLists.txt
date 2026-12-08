cmake_minimum_required(VERSION 3.24)

project(CoreFlow
  VERSION 0.1.0
  DESCRIPTION "Open-source combinational logic synthesis framework"
  LANGUAGES CXX)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# ---------------------------------------------------------------- options
option(COREFLOW_BUILD_TESTS       "Build the Catch2 unit/integration tests" ON)
option(COREFLOW_BUILD_BENCHMARKS  "Add the benchmark targets (strategy comparison over examples/)" OFF)
option(COREFLOW_ENABLE_SANITIZERS "Build with AddressSanitizer and UndefinedBehaviorSanitizer" OFF)
option(COREFLOW_ENABLE_GRAPHVIZ   "Render SVG graphs through Graphviz 'dot' when it is installed" ON)
option(COREFLOW_ENABLE_SAT        "Enable the built-in SAT (DPLL) equivalence checker" ON)
option(COREFLOW_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_BINARY_DIR)
  message(FATAL_ERROR "In-source builds are not supported. Use: cmake -S . -B build")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(GNUInstallDirs)
include(CoreFlowWarnings)
include(CoreFlowSanitizers)

if(COREFLOW_ENABLE_GRAPHVIZ)
  find_program(COREFLOW_DOT_EXECUTABLE dot)
  if(COREFLOW_DOT_EXECUTABLE)
    message(STATUS "Graphviz found: ${COREFLOW_DOT_EXECUTABLE}")
  else()
    message(STATUS "Graphviz 'dot' not found: SVG output disabled (DOT files are still written)")
  endif()
endif()

add_subdirectory(src)
add_subdirectory(app)

if(COREFLOW_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

if(COREFLOW_BUILD_BENCHMARKS)
  add_subdirectory(benchmarks)
endif()

# ---------------------------------------------------------------- install
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(DIRECTORY libraries/ DESTINATION ${CMAKE_INSTALL_DATADIR}/coreflow/libraries
        FILES_MATCHING PATTERN "*.json")
install(DIRECTORY examples/ DESTINATION ${CMAKE_INSTALL_DATADIR}/coreflow/examples
        FILES_MATCHING PATTERN "*.v")
install(DIRECTORY configs/ DESTINATION ${CMAKE_INSTALL_DATADIR}/coreflow/configs
        FILES_MATCHING PATTERN "*.yaml")
install(FILES LICENSE README.md DESTINATION ${CMAKE_INSTALL_DOCDIR})

include(CMakePackageConfigHelpers)
install(EXPORT CoreFlowTargets
  NAMESPACE coreflow::
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/CoreFlow)
configure_package_config_file(cmake/CoreFlowConfig.cmake.in
  "${CMAKE_CURRENT_BINARY_DIR}/CoreFlowConfig.cmake"
  INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/CoreFlow)
write_basic_package_version_file(
  "${CMAKE_CURRENT_BINARY_DIR}/CoreFlowConfigVersion.cmake"
  VERSION ${PROJECT_VERSION} COMPATIBILITY SameMajorVersion)
install(FILES
  "${CMAKE_CURRENT_BINARY_DIR}/CoreFlowConfig.cmake"
  "${CMAKE_CURRENT_BINARY_DIR}/CoreFlowConfigVersion.cmake"
  DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/CoreFlow)
