# Interface target enabling ASan + UBSan on GCC/Clang when COREFLOW_ENABLE_SANITIZERS is ON.
add_library(coreflow_sanitizers INTERFACE)
if(COREFLOW_ENABLE_SANITIZERS)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(coreflow_sanitizers INTERFACE
      -fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=undefined)
    target_link_options(coreflow_sanitizers INTERFACE -fsanitize=address,undefined)
  else()
    message(WARNING "COREFLOW_ENABLE_SANITIZERS is only supported with GCC/Clang")
  endif()
endif()
