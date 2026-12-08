add_executable(coreflow main.cpp)
target_link_libraries(coreflow PRIVATE coreflow_lib coreflow_warnings)
install(TARGETS coreflow RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
