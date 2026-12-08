# Interface target carrying the project's warning flags (no global flags).
add_library(coreflow_warnings INTERFACE)
if(MSVC)
  target_compile_options(coreflow_warnings INTERFACE /W4 $<$<BOOL:${COREFLOW_WARNINGS_AS_ERRORS}>:/WX>)
else()
  target_compile_options(coreflow_warnings INTERFACE
    -Wall -Wextra -Wpedantic -Wshadow -Wnon-virtual-dtor -Woverloaded-virtual
    $<$<BOOL:${COREFLOW_WARNINGS_AS_ERRORS}>:-Werror>)
endif()
