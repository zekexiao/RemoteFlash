add_executable(remoteflash_host
  main.cpp
  host_network.cpp
  input_inject.cpp
  cursor_shape.cpp
  device_id.cpp
  clipboard_sync.cpp
  file_receiver.cpp
  passwords.cpp
  dxgi_capture.cpp
  nv12_converter.cpp
  ffmpeg_encoder.cpp
)
if(WIN32)
  target_sources(remoteflash_host PRIVATE resources.rc)
endif()

target_link_libraries(remoteflash_host PRIVATE remoteflash_core remoteflash_ffmpeg d3d11 dxgi dxguid winmm ole32)
