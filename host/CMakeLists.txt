add_executable(mslink_host
  main.cpp
  dxgi_capture.cpp
  nv12_converter.cpp
  ffmpeg_encoder.cpp
)
target_link_libraries(mslink_host PRIVATE mslink_core mslink_ffmpeg d3d11 dxgi dxguid winmm ole32)
