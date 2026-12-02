add_executable(remoteflash_tests core_tests.cpp)
target_link_libraries(remoteflash_tests PRIVATE remoteflash_core)
add_test(NAME remoteflash_tests COMMAND remoteflash_tests)

# Manual loopback probe: connects to a running host, waits for activation,
# then reports a network change. Needs a host process and a desktop, so it is
# built but not registered with CTest.
if(TARGET remoteflash_session)
  add_executable(remoteflash_session_probe session_probe.cpp)
  target_include_directories(remoteflash_session_probe PRIVATE ${CMAKE_SOURCE_DIR}/session)
  target_link_libraries(remoteflash_session_probe PRIVATE remoteflash_session)
endif()

# Relay TCP end-to-end: starts master and forwarder on their default ports
# (47810/47811), so it holds the "relay_ports" resource and needs them free.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND AND TARGET remoteflash_master AND TARGET remoteflash_forwarder)
  add_test(NAME relay_tcp_e2e
    COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/relay_tcp_e2e.py
            $<TARGET_FILE_DIR:remoteflash_master>)
  set_tests_properties(relay_tcp_e2e PROPERTIES RESOURCE_LOCK relay_ports TIMEOUT 60)
endif()
