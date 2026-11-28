cmake_minimum_required(VERSION 3.22)
project(remoteflash_mobile CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Repo root is four directories up from this file: mobile/android/app/src/main/cpp.
get_filename_component(REMOTEFLASH_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../.." ABSOLUTE)

# Dependency discovery (libsodium, libuv) is handled by the vcpkg toolchain
# chainloaded over the NDK toolchain; the Gradle build and direct NDK builds
# both pass the toolchain through CMAKE_TOOLCHAIN_FILE.

# Core + session compile from the shared repository sources. udp_socket.cpp is
# the legacy winsock transport and stays desktop-only; everything networked on
# mobile goes through UvSocket.
add_library(remoteflash_core STATIC
  ${REMOTEFLASH_ROOT}/core/src/crypto.cpp
  ${REMOTEFLASH_ROOT}/core/src/endpoint.cpp
  ${REMOTEFLASH_ROOT}/core/src/packetizer.cpp
  ${REMOTEFLASH_ROOT}/core/src/reassembler.cpp
  ${REMOTEFLASH_ROOT}/core/src/uv_socket.cpp
)
target_include_directories(remoteflash_core PUBLIC ${REMOTEFLASH_ROOT}/core/include)
target_compile_features(remoteflash_core PUBLIC cxx_std_20)

find_package(unofficial-sodium CONFIG REQUIRED)
find_package(libuv CONFIG REQUIRED)
if(TARGET libuv::uv_a)
  set(REMOTEFLASH_LIBUV libuv::uv_a)
else()
  set(REMOTEFLASH_LIBUV libuv::uv)
endif()
target_link_libraries(remoteflash_core PUBLIC unofficial-sodium::sodium ${REMOTEFLASH_LIBUV})

add_library(remoteflash_session STATIC
  ${REMOTEFLASH_ROOT}/session/stream_client.h
  ${REMOTEFLASH_ROOT}/session/stream_client.cpp
  ${REMOTEFLASH_ROOT}/session/stream_net.cpp
)
target_include_directories(remoteflash_session PUBLIC ${REMOTEFLASH_ROOT}/session)
target_link_libraries(remoteflash_session PUBLIC remoteflash_core)

# JNI bridge + Android-native video pipeline.
add_library(remoteflash_jni SHARED
  remoteflash_jni.cpp
  mediacodec_decoder.h mediacodec_decoder.cpp
)
target_link_libraries(remoteflash_jni PRIVATE remoteflash_session log android mediandk GLESv3 EGL)
