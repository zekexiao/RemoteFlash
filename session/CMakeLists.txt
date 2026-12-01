# Platform-neutral remote session: networking, encryption handshake, reliable
# transport, reassembly, input/clipboard/file traffic. No video decoding -
# that is platform-specific and lives in the consuming application.
include(${CMAKE_SOURCE_DIR}/cmake/RemoteflashSources.cmake)
remoteflash_prefix_sources(remoteflash_session_sources ${CMAKE_SOURCE_DIR} ${REMOTEFLASH_SESSION_SOURCES})
add_library(remoteflash_session STATIC ${remoteflash_session_sources})

target_include_directories(remoteflash_session PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(remoteflash_session PUBLIC remoteflash_core)
target_compile_features(remoteflash_session PUBLIC cxx_std_20)
