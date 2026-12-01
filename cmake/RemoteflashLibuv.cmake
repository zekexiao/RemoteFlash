# libuv comes from vcpkg on Windows developer machines and from the system
# package manager inside the Linux Docker build; support both. Defines
# remoteflash_libuv, linked by the core library and the relay services.
if(TARGET remoteflash_libuv)
  return()
endif()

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

add_library(remoteflash_libuv INTERFACE)
if(TARGET libuv::uv_a)
  target_link_libraries(remoteflash_libuv INTERFACE libuv::uv_a)
else()
  target_link_libraries(remoteflash_libuv INTERFACE libuv::uv)
endif()
