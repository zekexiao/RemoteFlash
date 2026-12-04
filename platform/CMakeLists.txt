add_library(remoteflash_desktop_media INTERFACE)
target_include_directories(remoteflash_desktop_media INTERFACE ${CMAKE_SOURCE_DIR} ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(remoteflash_desktop_media INTERFACE remoteflash_core)
target_compile_features(remoteflash_desktop_media INTERFACE cxx_std_20)

if(WIN32)
  add_library(remoteflash_windows_media STATIC
    windows/dxgi_frame_source.cpp
    windows/d3d11_video_converter.cpp
    windows/ffmpeg_encoder.cpp
    windows/windows_media.cpp
  )
  target_link_libraries(remoteflash_windows_media
    PUBLIC remoteflash_desktop_media
    PRIVATE d3d11 dxgi dxguid windowsapp remoteflash_ffmpeg
  )
endif()
