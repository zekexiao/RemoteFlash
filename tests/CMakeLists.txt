add_executable(tf_core_tests core_tests.cpp)
target_link_libraries(tf_core_tests PRIVATE tf_core)
add_test(NAME tf_core_tests COMMAND tf_core_tests)
