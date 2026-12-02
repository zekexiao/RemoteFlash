include(${CMAKE_SOURCE_DIR}/cmake/RemoteflashLibuv.cmake)

# libsodium: vcpkg config on Windows dev machines, system library in the
# Docker build. The forwarder still uses the C++ HMAC helper.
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

# Shared kernel: libuv socket glue used by the forwarder.
add_library(remoteflash_relay_common STATIC common.h common.cpp)
target_include_directories(remoteflash_relay_common PUBLIC ../core/include ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(remoteflash_relay_common PUBLIC remoteflash_libuv unofficial-sodium::sodium)
if(WIN32)
  target_link_libraries(remoteflash_relay_common PUBLIC ws2_32)
endif()

# The discovery/rendezvous daemon is Go (relay-go/). Build it into the same
# output directory as the C++ forwarder so the existing scripts and packaging
# keep working. Set REMOTEFLASH_BUILD_GO_MASTER=OFF for a C++-only forwarder
# build (for example the C++ stage of the relay Docker image).
option(REMOTEFLASH_BUILD_GO_MASTER "Build the Go master daemon" ON)
if(REMOTEFLASH_BUILD_GO_MASTER)
  find_program(GO_EXECUTABLE go)
  if(NOT GO_EXECUTABLE)
    message(FATAL_ERROR "Go is required to build remoteflash_master; install Go or set REMOTEFLASH_BUILD_GO_MASTER=OFF")
  endif()
  file(GLOB_RECURSE REMOTEFLASH_GO_MASTER_SOURCES CONFIGURE_DEPENDS
    ${CMAKE_SOURCE_DIR}/relay-go/*.go
    ${CMAKE_SOURCE_DIR}/relay-go/go.mod
    ${CMAKE_SOURCE_DIR}/relay-go/admin.html
  )
  add_custom_target(remoteflash_master ALL
    COMMAND ${GO_EXECUTABLE} build -trimpath
            -o ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/remoteflash_master${CMAKE_EXECUTABLE_SUFFIX} .
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}/relay-go
    DEPENDS ${REMOTEFLASH_GO_MASTER_SOURCES}
    COMMENT "Building Go master (relay-go)"
    VERBATIM
  )
endif()

# remoteflash_forwarder: pure data plane - token-bound forwarding of opaque datagrams.
# Run as many as bandwidth requires.
add_executable(remoteflash_forwarder forwarder_main.cpp)
target_link_libraries(remoteflash_forwarder PRIVATE remoteflash_relay_common)
