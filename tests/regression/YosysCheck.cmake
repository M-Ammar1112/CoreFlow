# Independent cross-check of the exchange formats with Yosys (shares no code with CoreFlow):
# the BLIF file and the Yosys-JSON netlist written by `coreflow synth` must be equivalent to the original RTL
# (SAT proof for combinational designs, 6-step bounded check from the all-zero state for sequential ones).
# Usage: cmake -DCOREFLOW=<exe> -DYOSYS=<yosys> -DDESIGN=<file.v> -DTOP=<module> -DWORKDIR=<dir> [-DSEQ=1]
#              -P YosysCheck.cmake
foreach(v COREFLOW YOSYS DESIGN TOP WORKDIR)
  if(NOT DEFINED ${v})
    message(FATAL_ERROR "missing -D${v}=...")
  endif()
endforeach()
get_filename_component(name "${DESIGN}" NAME_WE)
set(run "${WORKDIR}/${name}")
file(REMOVE_RECURSE "${run}")
execute_process(COMMAND "${COREFLOW}" synth "${DESIGN}" --output "${run}" --emit blif,yosys --no-graphs -q
                RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "coreflow synth failed (${rc}):\n${out}\n${err}")
endif()
if(DEFINED SEQ)
  set(sat "async2sync\nsat -verify -prove-asserts -set-init-zero -seq 6 miter")
else()
  set(sat "sat -verify -prove-asserts miter")
endif()
foreach(kind blif json)
  if(kind STREQUAL "blif")
    set(read "read_blif -wideports ${run}/results/${name}.blif")
  else()
    set(read "read_verilog ${run}/results/coreflow_cells.v\nread_json ${run}/results/${name}.yosys.json")
  endif()
  file(WRITE "${run}/check_${kind}.ys"
"read_verilog ${DESIGN}
proc
opt_clean
rename ${TOP} gold
${read}
rename ${TOP} gate
proc
miter -equiv -flatten -make_assert gold gate miter
hierarchy -top miter
${sat}
")
  execute_process(COMMAND "${YOSYS}" -q -s "${run}/check_${kind}.ys"
                  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "Yosys says the ${kind} output of ${DESIGN} is NOT equivalent to the RTL (or could not read it):\n${out}\n${err}")
  endif()
endforeach()
