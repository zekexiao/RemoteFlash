cmake_minimum_required(VERSION 3.22)
project(remoteflash_android CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Repository root: avalonia/native/android is three levels down.
get_filename_component(REMOTEFLASH_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

# Dependencies (libsodium, libuv) are prebuilt static libs in the vcpkg
# installed tree. Linked by direct path rather than find_package: cross-build
# find-root-path rules make config discovery fragile, and the archives are
# fixed files that never move.
if(ANDROID_ABI STREQUAL "arm64-v8a")
  set(VCPKG_TRIPLET arm64-android)
elseif(ANDROID_ABI STREQUAL "x86_64")
  set(VCPKG_TRIPLET x64-android)
else()
  message(FATAL_ERROR "Unsupported Android ABI: ${ANDROID_ABI}")
endif()
set(VCPKG_ANDROID "${REMOTEFLASH_ROOT}/vcpkg_installed/${VCPKG_TRIPLET}")
add_library(remoteflash_sodium STATIC IMPORTED GLOBAL)
set_target_properties(remoteflash_sodium PROPERTIES
  IMPORTED_LOCATION "${VCPKG_ANDROID}/lib/libsodium.a"
  INTERFACE_INCLUDE_DIRECTORIES "${VCPKG_ANDROID}/include")
add_library(remoteflash_uv STATIC IMPORTED GLOBAL)
set_target_properties(remoteflash_uv PROPERTIES
  IMPORTED_LOCATION "${VCPKG_ANDROID}/lib/libuv.a"
  INTERFACE_INCLUDE_DIRECTORIES "${VCPKG_ANDROID}/include")

# Core + session compile from the shared repository source lists. The
# desktop-only core sources (winsock transport, spdlog logger) are left out;
# everything networked on mobile goes through UvSocket, and android_log.cpp
# provides the logger.
include(${REMOTEFLASH_ROOT}/cmake/RemoteflashSources.cmake)
remoteflash_prefix_sources(remoteflash_core_sources ${REMOTEFLASH_ROOT} ${REMOTEFLASH_CORE_PORTABLE_SOURCES})
add_library(remoteflash_core STATIC ${remoteflash_core_sources})
target_include_directories(remoteflash_core PUBLIC ${REMOTEFLASH_ROOT}/core/include)
target_compile_features(remoteflash_core PUBLIC cxx_std_20)

target_link_libraries(remoteflash_core PUBLIC remoteflash_sodium remoteflash_uv)

remoteflash_prefix_sources(remoteflash_session_sources ${REMOTEFLASH_ROOT} ${REMOTEFLASH_SESSION_SOURCES})
add_library(remoteflash_session STATIC ${remoteflash_session_sources})
target_include_directories(remoteflash_session PUBLIC ${REMOTEFLASH_ROOT}/session)
target_link_libraries(remoteflash_session PUBLIC remoteflash_core)

# Android C ABI + MediaCodec video pipeline. The Avalonia Android head loads
# libremoteflash_ffi.so through the shared DllImport resolver.
add_library(remoteflash_ffi SHARED
  ../common/decode_loop.h
  ../common/rf_ffi_common.cpp
  ../common/rf_ffi_session.h
  android_log.cpp
  rf_ffi.cpp
  session_holder.h
  sps_dimensions.h
  mediacodec_decoder.h mediacodec_decoder.cpp
)
set_target_properties(remoteflash_ffi PROPERTIES OUTPUT_NAME remoteflash_ffi)
target_include_directories(remoteflash_ffi PRIVATE ../include ../common)
target_link_libraries(remoteflash_ffi PRIVATE remoteflash_session log android mediandk GLESv3 EGL)
