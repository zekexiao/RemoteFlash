find_package(libuv CONFIG REQUIRED)

# Shared kernel: libuv socket glue used by both relay-role binaries.
add_library(tf_relay_common STATIC common.h common.cpp)
target_include_directories(tf_relay_common PUBLIC ../core/include ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(tf_relay_common PUBLIC $<IF:$<TARGET_EXISTS:libuv::uv_a>,libuv::uv_a,libuv::uv>)
if(WIN32)
  target_link_libraries(tf_relay_common PUBLIC ws2_32)
endif()

# tf_master: discovery only - registrations, forwarder liveness, pairing
# coordination. Sees tiny control datagrams, never video traffic.
add_executable(tf_master master_main.cpp)
target_link_libraries(tf_master PRIVATE tf_relay_common)

# tf_forwarder: pure data plane - token-bound forwarding of opaque datagrams.
# Run as many as bandwidth requires.
add_executable(tf_forwarder forwarder_main.cpp)
target_link_libraries(tf_forwarder PRIVATE tf_relay_common)
