# Windows C ABI library consumed by the Avalonia desktop head. It reuses the
# shared session/core sources and the D3D11VA decode pipeline; only the
# presenter is Avalonia-specific (it hands decoded frames to a child HWND).
if(NOT WIN32)
  message(FATAL_ERROR "avalonia/native currently only builds on Windows")
endif()

add_library(remoteflash_avalonia_ffi SHARED
  win/rf_ffi_win.cpp
  win/d3d11_video_renderer.h win/d3d11_video_renderer.cpp
  win/keyboard_hook.h win/keyboard_hook.cpp
  win/decoder/desktop_decoder.h
  win/decoder/desktop_decoder.cpp
  win/decoder/video_decoder.h
  win/decoder/video_decoder.cpp
)

target_include_directories(remoteflash_avalonia_ffi PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
  ${CMAKE_CURRENT_SOURCE_DIR}/win
  ${CMAKE_CURRENT_SOURCE_DIR}/win/decoder
)

target_link_libraries(remoteflash_avalonia_ffi PRIVATE
  remoteflash_session
  remoteflash_ffmpeg
  d3d11
  d3d10
  d3dcompiler
  dxgi
)

set_target_properties(remoteflash_avalonia_ffi PROPERTIES
  OUTPUT_NAME remoteflash_ffi
  # Keep the shared ABI visible: C# resolves rf_* by name.
  WINDOWS_EXPORT_ALL_SYMBOLS OFF
)
