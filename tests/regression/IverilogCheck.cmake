# Independent equivalence check with Icarus Verilog (shares no code with CoreFlow's own verifier).
# Usage: cmake -DCOREFLOW=<exe> -DIVERILOG=<iverilog> -DVVP=<vvp> -DDESIGN=<file.v> -DWORKDIR=<dir>
#              [-DSTRATEGY=hybrid] [-DLIBRARY=generic] [-DOBJECTIVE=area] -P IverilogCheck.cmake
foreach(v COREFLOW IVERILOG VVP DESIGN WORKDIR)
  if(NOT DEFINED ${v})
    message(FATAL_ERROR "missing -D${v}=...")
  endif()
endforeach()
if(NOT DEFINED STRATEGY)
  set(STRATEGY hybrid)
endif()
if(NOT DEFINED LIBRARY)
  set(LIBRARY generic)
endif()
if(NOT DEFINED OBJECTIVE)
  set(OBJECTIVE area)
endif()

get_filename_component(name "${DESIGN}" NAME_WE)
set(run "${WORKDIR}/${name}_${STRATEGY}_${LIBRARY}_${OBJECTIVE}")
file(REMOVE_RECURSE "${run}")

execute_process(COMMAND "${COREFLOW}" synth "${DESIGN}" --output "${run}" --strategy ${STRATEGY}
                        --library ${LIBRARY} --objective ${OBJECTIVE} --no-graphs -q
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "coreflow synth failed (${rc}) for ${DESIGN}:\n${out}\n${err}")
endif()

set(tb "${run}/results/${name}_tb.v")
set(nl "${run}/results/${name}.netlist.v")
set(cells "${run}/results/coreflow_cells.v")

execute_process(COMMAND "${IVERILOG}" -g2005 -o "${run}/rtl.vvp" "${tb}" "${DESIGN}"
                RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "iverilog failed on the RTL:\n${err}")
endif()
execute_process(COMMAND "${IVERILOG}" -g2005 -o "${run}/net.vvp" "${tb}" "${nl}" "${cells}"
                RESULT_VARIABLE rc ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "iverilog failed on the generated netlist:\n${err}")
endif()
execute_process(COMMAND "${VVP}" "${run}/rtl.vvp" OUTPUT_FILE "${run}/rtl.out" RESULT_VARIABLE rc)
execute_process(COMMAND "${VVP}" "${run}/net.vvp" OUTPUT_FILE "${run}/net.out" RESULT_VARIABLE rc2)
if(NOT rc EQUAL 0 OR NOT rc2 EQUAL 0)
  message(FATAL_ERROR "vvp failed")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" -E compare_files "${run}/rtl.out" "${run}/net.out" RESULT_VARIABLE diff)
file(STRINGS "${run}/rtl.out" lines)
list(LENGTH lines nlines)
if(NOT diff EQUAL 0 OR nlines EQUAL 0)
  message(FATAL_ERROR "Icarus simulation mismatch for ${name} (${STRATEGY}/${LIBRARY}/${OBJECTIVE}); see ${run}/rtl.out and net.out")
endif()
message(STATUS "OK ${name} ${STRATEGY}/${LIBRARY}/${OBJECTIVE}: ${nlines} vectors identical in Icarus Verilog")
