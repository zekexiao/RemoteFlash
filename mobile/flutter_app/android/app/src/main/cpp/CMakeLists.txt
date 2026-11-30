cmake_minimum_required(VERSION 3.22)
project(remoteflash_mobile CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Repo root is seven directories up from this file: mobile/flutter_app/android/app/src/main/cpp.
get_filename_component(REMOTEFLASH_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../../.." ABSOLUTE)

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
set(VCPKG_ANDROID "${REMOTEFLASH_ROOT}/mobile/vcpkg_installed/${VCPKG_TRIPLET}")
add_library(remoteflash_sodium STATIC IMPORTED GLOBAL)
set_target_properties(remoteflash_sodium PROPERTIES
  IMPORTED_LOCATION "${VCPKG_ANDROID}/lib/libsodium.a"
  INTERFACE_INCLUDE_DIRECTORIES "${VCPKG_ANDROID}/include")
add_library(remoteflash_uv STATIC IMPORTED GLOBAL)
set_target_properties(remoteflash_uv PROPERTIES
  IMPORTED_LOCATION "${VCPKG_ANDROID}/lib/libuv.a"
  INTERFACE_INCLUDE_DIRECTORIES "${VCPKG_ANDROID}/include")

# Core + session compile from the shared repository sources. udp_socket.cpp is
# the legacy winsock transport and stays desktop-only; everything networked on
# mobile goes through UvSocket.
add_library(remoteflash_core STATIC
  ${REMOTEFLASH_ROOT}/core/src/crypto.cpp
  ${REMOTEFLASH_ROOT}/core/src/endpoint.cpp
  ${REMOTEFLASH_ROOT}/core/src/packetizer.cpp
  ${REMOTEFLASH_ROOT}/core/src/reassembler.cpp
  ${REMOTEFLASH_ROOT}/core/src/uv_socket.cpp
  ${REMOTEFLASH_ROOT}/core/src/uv_tcp.cpp
)
target_include_directories(remoteflash_core PUBLIC ${REMOTEFLASH_ROOT}/core/include)
target_compile_features(remoteflash_core PUBLIC cxx_std_20)

target_link_libraries(remoteflash_core PUBLIC remoteflash_sodium remoteflash_uv)

add_library(remoteflash_session STATIC
  ${REMOTEFLASH_ROOT}/session/stream_client.h
  ${REMOTEFLASH_ROOT}/session/stream_client.cpp
  ${REMOTEFLASH_ROOT}/session/stream_net.cpp
)
target_include_directories(remoteflash_session PUBLIC ${REMOTEFLASH_ROOT}/session)
target_link_libraries(remoteflash_session PUBLIC remoteflash_core)

# JNI bridge + Android-native video pipeline.
add_library(remoteflash_jni SHARED
  android_log.cpp
  remoteflash_jni.cpp
  rf_ffi.cpp
  mediacodec_decoder.h mediacodec_decoder.cpp
)
target_link_libraries(remoteflash_jni PRIVATE remoteflash_session log android mediandk GLESv3 EGL)
