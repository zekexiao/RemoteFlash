include(${CMAKE_SOURCE_DIR}/cmake/RemoteflashLibuv.cmake)

# libsodium: vcpkg config on Windows dev machines, system library in the
# Docker build. Only the HMAC primitive is used (forwarder registration auth).
find_package(unofficial-sodium CONFIG QUIET)
if(NOT TARGET unofficial-sodium::sodium)
  find_path(SODIUM_INCLUDE_DIR sodium.h REQUIRED)
  find_library(SODIUM_LIBRARY NAMES sodium libsodium REQUIRED)
  add_library(unofficial-sodium::sodium UNKNOWN IMPORTED)
  set_target_properties(unofficial-sodium::sodium PROPERTIES
    IMPORTED_LOCATION "${SODIUM_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${SODIUM_INCLUDE_DIR}")
  message(STATUS "using system libsodium: ${SODIUM_LIBRARY}")
endif()

# Shared kernel: libuv socket glue used by both relay-role binaries.
add_library(remoteflash_relay_common STATIC common.h common.cpp)
target_include_directories(remoteflash_relay_common PUBLIC ../core/include ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(remoteflash_relay_common PUBLIC remoteflash_libuv unofficial-sodium::sodium)
if(WIN32)
  target_link_libraries(remoteflash_relay_common PUBLIC ws2_32)
endif()

# remoteflash_master: discovery only - registrations, forwarder liveness, pairing
# coordination. Sees tiny control datagrams, never video traffic.
add_executable(remoteflash_master master_main.cpp)
target_link_libraries(remoteflash_master PRIVATE remoteflash_relay_common)

# remoteflash_forwarder: pure data plane - token-bound forwarding of opaque datagrams.
# Run as many as bandwidth requires.
add_executable(remoteflash_forwarder forwarder_main.cpp)
target_link_libraries(remoteflash_forwarder PRIVATE remoteflash_relay_common)
