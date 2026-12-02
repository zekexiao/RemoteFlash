find_package(Qt6 6.7 REQUIRED COMPONENTS Quick GuiPrivate ShaderTools QuickControls2 Network Widgets)
qt_standard_project_setup(REQUIRES 6.7)
# AUTORCC is not part of qt_standard_project_setup: without it the appicon.qrc
# sources listed in qt_add_executable are silently never compiled, and every
# ":/icons/appicon.png" lookup (tray icon, titlebar icon) comes up empty.
set(CMAKE_AUTORCC ON)
qt_policy(SET QTP0004 NEW)

remoteflash_shared_qml(REMOTEFLASH_SHARED_QML)

# ---------------------------------------------------------------------------
# remoteflash_client: pure session process. One process per remote connection; a
# decoder/driver crash only takes down its own window.
# ---------------------------------------------------------------------------
qt_add_executable(remoteflash_client
  main.cpp
  desktop_decoder.h desktop_decoder.cpp
  video_decoder.h video_decoder.cpp
  keyboard_hook.h keyboard_hook.cpp
  network_monitor.h network_monitor.cpp
  appicon.qrc
)
if(WIN32)
  # GUI subsystem: a console-subsidiary build flashes a console window at
  # startup. resources.rc embeds the exe icon; AUTORCC picks up the qrc.
  set_target_properties(remoteflash_client PROPERTIES WIN32_EXECUTABLE TRUE)
  target_sources(remoteflash_client PRIVATE resources.rc)
endif()

qt_add_qml_module(remoteflash_client
  URI remoteflash
  VERSION 1.0
  # The shared components are configure-time copies outside the source module
  # tree, whose relative paths qmlcache cannot encode; these files are small
  # and the cache would save microseconds, so cache generation is off.
  NO_CACHEGEN
  QML_FILES
    qml/SessionWindow.qml
    qml/RemoteView.qml
    qml/RemoteCursor.qml
    ${REMOTEFLASH_SHARED_QML}
  SOURCES
    video_item.h video_item.cpp
)

qt6_add_shaders(remoteflash_client "remoteflash_client_shaders"
  PREFIX "/"
  FILES
    shaders/nv12.vert
    shaders/nv12.frag
    shaders/planar.frag
)

target_include_directories(remoteflash_client PRIVATE ${CMAKE_SOURCE_DIR}/shared)
target_link_libraries(remoteflash_client PRIVATE remoteflash_core remoteflash_session remoteflash_ffmpeg Qt6::Quick Qt6::GuiPrivate Qt6::QuickControls2 Qt6::Network Qt6::Widgets)

if(WIN32)
  target_link_libraries(remoteflash_client PRIVATE d3d11 dxguid iphlpapi)

  remoteflash_deploy_qt(remoteflash_client "${CMAKE_CURRENT_SOURCE_DIR}/qml")
endif()
