if(WIN32)
  # Media backend: capture, pixel conversion and hardware encoding. Kept as a
  # separate target so host orchestration never includes vendor/FFmpeg headers.
  add_library(remoteflash_windows_media STATIC
    media/d3d11_video_converter.cpp
    media/dxgi_frame_source.cpp
    media/ffmpeg_encoder.cpp
    media/windows_media.cpp
  )
  target_include_directories(remoteflash_windows_media
    PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/media
  )
  target_link_libraries(remoteflash_windows_media
    PUBLIC remoteflash_core
    PRIVATE d3d11 dxgi dxguid windowsapp remoteflash_ffmpeg
  )
  target_compile_features(remoteflash_windows_media PUBLIC cxx_std_20)
endif()

add_executable(remoteflash_host
  main.cpp
  host_network.cpp
  host_transport.cpp
  host_app.cpp
  host_input.cpp
  host_relay.cpp
  input_inject.cpp
  cursor_shape.cpp
  device_id.cpp
  clipboard_sync.cpp
  desktop.cpp
  file_receiver.cpp
  passwords.cpp
)
if(WIN32)
  target_sources(remoteflash_host PRIVATE resources.rc)
  # rc.exe does not report its #include/inline files, so teach the build that
  # resources.rc depends on the icon it embeds.
  set_source_files_properties(resources.rc PROPERTIES
    OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/appicon.ico")
endif()

target_link_libraries(remoteflash_host PRIVATE remoteflash_core remoteflash_ffmpeg remoteflash_windows_media winmm ole32 wtsapi32)
target_include_directories(remoteflash_host PRIVATE ${CMAKE_SOURCE_DIR}/host/common)

if(WIN32)
  add_subdirectory(service)
endif()
