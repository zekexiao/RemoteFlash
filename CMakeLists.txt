cmake_minimum_required(VERSION 3.24)
project(remoteflash VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  add_compile_options(/W4 /utf-8 /permissive-)
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
  # Incremental linking litters the unified output directory with .ilk files.
  add_link_options(/INCREMENTAL:NO)
endif()

# All executables and their runtime DLLs land in one directory so the output
# is directly usable/shippable; debug symbols are kept apart.
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_PDB_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/symbols)

option(REMOTEFLASH_BUILD_HOST "Build the host (controlled side)" ${WIN32})
option(REMOTEFLASH_BUILD_CLIENT "Build the Qt client (controlling side)" ON)
option(REMOTEFLASH_BUILD_TESTS "Build unit tests" ON)

# The relay services (master/forwarder) only need the header-only relay
# protocol, so they build without the core library and its libsodium
# dependency - that is what makes the small Docker image possible.
if(REMOTEFLASH_BUILD_HOST OR REMOTEFLASH_BUILD_CLIENT OR REMOTEFLASH_BUILD_TESTS)
  add_subdirectory(core)
  add_subdirectory(session)
endif()

if(REMOTEFLASH_BUILD_HOST OR REMOTEFLASH_BUILD_CLIENT)
  find_package(FFMPEG REQUIRED)
  add_library(remoteflash_ffmpeg INTERFACE)
  target_include_directories(remoteflash_ffmpeg SYSTEM INTERFACE ${FFMPEG_INCLUDE_DIRS})
  target_link_directories(remoteflash_ffmpeg INTERFACE ${FFMPEG_LIBRARY_DIRS})
  target_link_libraries(remoteflash_ffmpeg INTERFACE ${FFMPEG_LIBRARIES})
endif()

if(REMOTEFLASH_BUILD_HOST)
  add_subdirectory(platform)
  add_subdirectory(host)
  if(WIN32)
    add_subdirectory(service)
  endif()
endif()
add_subdirectory(relay)
if(REMOTEFLASH_BUILD_CLIENT)
  include(cmake/RemoteflashQt.cmake)
  add_subdirectory(client)
  add_subdirectory(control)
endif()
if(REMOTEFLASH_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
