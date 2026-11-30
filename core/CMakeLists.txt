find_package(unofficial-sodium CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)

# libuv comes from vcpkg on Windows developer machines and from the system
# package manager inside the Linux Docker build; support both.
find_package(libuv CONFIG QUIET)
if(NOT TARGET libuv::uv AND NOT TARGET libuv::uv_a)
  find_path(LIBUV_INCLUDE_DIR uv.h REQUIRED)
  find_library(LIBUV_LIBRARY NAMES uv libuv REQUIRED)
  add_library(libuv::uv UNKNOWN IMPORTED)
  set_target_properties(libuv::uv PROPERTIES
    IMPORTED_LOCATION "${LIBUV_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${LIBUV_INCLUDE_DIR}")
  message(STATUS "using system libuv: ${LIBUV_LIBRARY}")
endif()

add_library(remoteflash_core STATIC
  src/crypto.cpp
  src/endpoint.cpp
  src/packetizer.cpp
  src/reassembler.cpp
  src/udp_socket.cpp
  src/log.cpp
  src/uv_socket.cpp
  src/uv_tcp.cpp
)
target_include_directories(remoteflash_core PUBLIC include)
target_link_libraries(remoteflash_core PUBLIC unofficial-sodium::sodium spdlog::spdlog $<IF:$<TARGET_EXISTS:libuv::uv_a>,libuv::uv_a,libuv::uv>)
if(WIN32)
  target_link_libraries(remoteflash_core PUBLIC ws2_32)
endif()
