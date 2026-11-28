add_executable(mslink_tests core_tests.cpp)
target_link_libraries(mslink_tests PRIVATE mslink_core)
add_test(NAME mslink_tests COMMAND mslink_tests)
