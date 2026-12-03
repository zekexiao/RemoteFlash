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
endif()

target_link_libraries(remoteflash_host PRIVATE remoteflash_core remoteflash_ffmpeg remoteflash_windows_media winmm ole32 wtsapi32)
target_include_directories(remoteflash_host PRIVATE ${CMAKE_SOURCE_DIR}/shared)
