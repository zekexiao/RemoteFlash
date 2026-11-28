# Platform-neutral remote session: networking, encryption handshake, reliable
# transport, reassembly, input/clipboard/file traffic. No video decoding -
# that is platform-specific and lives in the consuming application.
add_library(remoteflash_session STATIC
  stream_client.h stream_client.cpp
  stream_net.cpp
)

target_include_directories(remoteflash_session PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(remoteflash_session PUBLIC remoteflash_core)
target_compile_features(remoteflash_session PUBLIC cxx_std_20)
