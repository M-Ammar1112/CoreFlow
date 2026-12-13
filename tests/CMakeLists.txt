# Catch2 v3: use an installed copy when available, otherwise fetch a pinned release.
find_package(Catch2 3 QUIET)
if(NOT Catch2_FOUND)
  include(FetchContent)
  FetchContent_Declare(Catch2
    GIT_REPOSITORY https://github.com/catchorg/Catch2.git
    GIT_TAG v3.7.1
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(Catch2)
  list(APPEND CMAKE_MODULE_PATH "${catch2_SOURCE_DIR}/extras")
endif()
include(Catch)

add_executable(coreflow_tests
  unit/test_utils.cpp
  unit/test_frontend.cpp
  unit/test_elaborator.cpp
  unit/test_sequential.cpp
  unit/test_systemverilog.cpp
  unit/test_frontend_options.cpp
  unit/test_liberty.cpp
  unit/test_exchange.cpp
  unit/test_network.cpp
  unit/test_optimization.cpp
  unit/test_bdd.cpp
  unit/test_aig.cpp
  unit/test_qm.cpp
  unit/test_mapping.cpp
  unit/test_verification.cpp
  integration/test_flow.cpp
  regression/test_invalid_designs.cpp)
target_link_libraries(coreflow_tests PRIVATE coreflow_lib coreflow_warnings Catch2::Catch2WithMain)
target_include_directories(coreflow_tests PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(coreflow_tests PRIVATE COREFLOW_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
catch_discover_tests(coreflow_tests
  WORKING_DIRECTORY ${PROJECT_SOURCE_DIR}
  PROPERTIES TIMEOUT 1800)

# ---- command-line behaviour (exit codes)
set(CF $<TARGET_FILE:coreflow>)
add_test(NAME cli.version COMMAND ${CF} --version)
add_test(NAME cli.help COMMAND ${CF} --help)
add_test(NAME cli.no_args COMMAND ${CF})
set_tests_properties(cli.no_args PROPERTIES WILL_FAIL TRUE)
add_test(NAME cli.unknown_option COMMAND ${CF} synth --bogus x.v)
set_tests_properties(cli.unknown_option PROPERTIES WILL_FAIL TRUE)
add_test(NAME cli.synth_full_adder
  COMMAND ${CF} synth ${PROJECT_SOURCE_DIR}/examples/full_adder.v --output ${CMAKE_CURRENT_BINARY_DIR}/cli_fa -q)
add_test(NAME cli.synth_config
  COMMAND ${CF} synth --config ${PROJECT_SOURCE_DIR}/configs/full_adder.yaml --output ${CMAKE_CURRENT_BINARY_DIR}/cli_cfg -q
  WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
add_test(NAME cli.filelist_and_defines
  COMMAND ${CF} synth -f tests/regression/filelist_test.f -DFOO=1 -I examples --ignore-initial --x-as-zero
          --output ${CMAKE_CURRENT_BINARY_DIR}/cli_filelist -q --no-graphs
  WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
add_test(NAME cli.liberty_library
  COMMAND ${CF} synth ${PROJECT_SOURCE_DIR}/examples/sequential/counter4.v --library ${PROJECT_SOURCE_DIR}/tests/data/mini.lib
          --dont-use "*lpflow*" --output ${CMAKE_CURRENT_BINARY_DIR}/cli_liberty -q --no-graphs)
add_test(NAME cli.liberty_missing COMMAND ${CF} synth ${PROJECT_SOURCE_DIR}/examples/full_adder.v --library /nonexistent.lib -q)
set_tests_properties(cli.liberty_missing PROPERTIES WILL_FAIL TRUE)
add_test(NAME cli.synth_blif
  COMMAND ${CF} synth ${PROJECT_SOURCE_DIR}/examples/exchange/adder2.blif --output ${CMAKE_CURRENT_BINARY_DIR}/cli_blif
          --emit blif,aag,aig,yosys -q --no-graphs)
add_test(NAME cli.synth_aiger
  COMMAND ${CF} synth ${PROJECT_SOURCE_DIR}/examples/exchange/half_adder.aag --output ${CMAKE_CURRENT_BINARY_DIR}/cli_aag -q --no-graphs)
add_test(NAME cli.bad_emit COMMAND ${CF} synth ${PROJECT_SOURCE_DIR}/examples/full_adder.v --emit vhdl -q)
set_tests_properties(cli.bad_emit PROPERTIES WILL_FAIL TRUE)
add_test(NAME cli.missing_filelist COMMAND ${CF} synth -f /nonexistent.f -q)
set_tests_properties(cli.missing_filelist PROPERTIES WILL_FAIL TRUE)
add_test(NAME cli.verify_ok
  COMMAND ${CF} verify ${PROJECT_SOURCE_DIR}/examples/full_adder.v ${CMAKE_CURRENT_BINARY_DIR}/cli_fa/results/full_adder.netlist.v -q)
set_tests_properties(cli.verify_ok PROPERTIES DEPENDS cli.synth_full_adder)
add_test(NAME cli.verify_mismatch  # a netlist of a different function must be rejected (exit code 3)
  COMMAND ${CF} verify ${PROJECT_SOURCE_DIR}/examples/half_adder.v ${PROJECT_SOURCE_DIR}/tests/regression/wrong_half_adder.v -q)
set_tests_properties(cli.verify_mismatch PROPERTIES WILL_FAIL TRUE)
add_test(NAME cli.visualize
  COMMAND ${CF} visualize ${CMAKE_CURRENT_BINARY_DIR}/cli_fa/results/full_adder.netlist.json --output ${CMAKE_CURRENT_BINARY_DIR}/cli_fa/viz)
set_tests_properties(cli.visualize PROPERTIES DEPENDS cli.synth_full_adder)
add_test(NAME cli.benchmark
  COMMAND ${CF} benchmark ${PROJECT_SOURCE_DIR}/examples/full_adder.v ${PROJECT_SOURCE_DIR}/examples/mux4.v --output ${CMAKE_CURRENT_BINARY_DIR}/cli_bench -q)
add_test(NAME cli.rejects_latch_when_disabled
  COMMAND ${CF} synth ${PROJECT_SOURCE_DIR}/tests/regression/invalid/latch.v --no-latches --output ${CMAKE_CURRENT_BINARY_DIR}/cli_latch -q)
set_tests_properties(cli.rejects_latch_when_disabled PROPERTIES WILL_FAIL TRUE)
add_test(NAME cli.synth_sequential
  COMMAND ${CF} synth ${PROJECT_SOURCE_DIR}/examples/sequential/counter4.v --output ${CMAKE_CURRENT_BINARY_DIR}/cli_counter -q)

# ---- independent simulation check with Icarus Verilog
find_program(COREFLOW_IVERILOG iverilog)
find_program(COREFLOW_VVP vvp)
if(COREFLOW_IVERILOG AND COREFLOW_VVP)
  file(GLOB example_designs "${PROJECT_SOURCE_DIR}/examples/*.v" "${PROJECT_SOURCE_DIR}/examples/sequential/*.v")
  # SystemVerilog examples that Icarus can also read (it lacks 'inside', '{} patterns and defines x for /0)
  foreach(sv alu_sv fsm_enum func_popcount gate_prims gen_adder mac_pipe mul8 pkg_types regfile smul8)
    list(APPEND example_designs "${PROJECT_SOURCE_DIR}/examples/systemverilog/${sv}.sv")
  endforeach()
  foreach(design IN LISTS example_designs)
    get_filename_component(dname "${design}" NAME_WE)
    foreach(cfg "hybrid;generic;area" "basic;nand;area" "aig;nor;delay" "bdd;generic;balanced")
      list(GET cfg 0 s)
      list(GET cfg 1 l)
      list(GET cfg 2 o)
      add_test(NAME iverilog.${dname}.${s}.${l}.${o}
        COMMAND ${CMAKE_COMMAND} -DCOREFLOW=$<TARGET_FILE:coreflow> -DIVERILOG=${COREFLOW_IVERILOG} -DVVP=${COREFLOW_VVP}
                -DDESIGN=${design} -DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}/iverilog -DSTRATEGY=${s} -DLIBRARY=${l} -DOBJECTIVE=${o}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/regression/IverilogCheck.cmake)
    endforeach()
  endforeach()
else()
  message(STATUS "Icarus Verilog not found: iverilog.* regression tests are skipped")
endif()

# Exchange formats cross-checked by Yosys (optional tool).
find_program(COREFLOW_YOSYS yosys)
if(COREFLOW_YOSYS)
  foreach(spec full_adder:full_adder alu:alu comparator:comparator priority_encoder:priority_encoder
               ripple_adder4:ripple_adder4 mux4:mux4)
    string(REPLACE ":" ";" parts ${spec})
    list(GET parts 0 dname)
    list(GET parts 1 top)
    add_test(NAME yosys.${dname}
      COMMAND ${CMAKE_COMMAND} -DCOREFLOW=$<TARGET_FILE:coreflow> -DYOSYS=${COREFLOW_YOSYS}
              -DDESIGN=${PROJECT_SOURCE_DIR}/examples/${dname}.v -DTOP=${top}
              -DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}/yosys
              -P ${CMAKE_CURRENT_SOURCE_DIR}/regression/YosysCheck.cmake)
  endforeach()
  foreach(spec seq_detector:seq_detector latch_dlatch:latch_dlatch)
    string(REPLACE ":" ";" parts ${spec})
    list(GET parts 0 dname)
    list(GET parts 1 top)
    add_test(NAME yosys.seq.${dname}
      COMMAND ${CMAKE_COMMAND} -DCOREFLOW=$<TARGET_FILE:coreflow> -DYOSYS=${COREFLOW_YOSYS}
              -DDESIGN=${PROJECT_SOURCE_DIR}/examples/sequential/${dname}.v -DTOP=${top} -DSEQ=1
              -DWORKDIR=${CMAKE_CURRENT_BINARY_DIR}/yosys
              -P ${CMAKE_CURRENT_SOURCE_DIR}/regression/YosysCheck.cmake)
  endforeach()
else()
  message(STATUS "Yosys not found: yosys.* exchange-format cross-checks are skipped")
endif()
