add_executable(tf_host
  main.cpp
  dxgi_capture.cpp
  nv12_converter.cpp
  ffmpeg_encoder.cpp
)
target_link_libraries(tf_host PRIVATE tf_core tf_ffmpeg d3d11 dxgi dxguid winmm ole32)
