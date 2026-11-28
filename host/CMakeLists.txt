add_executable(remoteflash_host
  main.cpp
  dxgi_capture.cpp
  nv12_converter.cpp
  ffmpeg_encoder.cpp
)
target_link_libraries(remoteflash_host PRIVATE remoteflash_core remoteflash_ffmpeg d3d11 dxgi dxguid winmm ole32)
