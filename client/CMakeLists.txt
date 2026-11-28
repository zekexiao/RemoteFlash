find_package(Qt6 6.7 REQUIRED COMPONENTS Quick GuiPrivate ShaderTools QuickControls2 Network Widgets)
qt_standard_project_setup(REQUIRES 6.7)
# AUTORCC is not part of qt_standard_project_setup: without it the appicon.qrc
# sources listed in qt_add_executable are silently never compiled, and every
# ":/icons/appicon.png" lookup (tray icon, titlebar icon) comes up empty.
set(CMAKE_AUTORCC ON)
qt_policy(SET QTP0004 NEW)

# Shared QML components (Geist palette, buttons, fields, ...). The very same
# sources are compiled into both executables' QML modules: the two processes
# can never share a compiled-in module, so each gets its own copy of the types
# under its own URI. The files physically live in shared/qml/ - outside this
# module tree - and qmlcache cannot emit output paths containing "..", so they
# are copied into this target's build tree at configure time and the copies
# are what the module compiles.
set(REMOTEFLASH_SHARED_QML_NAMES
  Geist.qml
  GeistButton.qml
  GeistField.qml
  GeistComboBox.qml
  NavItem.qml
  FieldLabel.qml
  StatusDot.qml
  CopyLink.qml
)
set(REMOTEFLASH_SHARED_QML)
foreach(shared_qml_name IN LISTS REMOTEFLASH_SHARED_QML_NAMES)
  set(shared_qml_copy "${CMAKE_CURRENT_BINARY_DIR}/shared_qml/${shared_qml_name}")
  configure_file("${CMAKE_SOURCE_DIR}/shared/qml/${shared_qml_name}" "${shared_qml_copy}" COPYONLY)
  set_source_files_properties("${shared_qml_copy}" PROPERTIES QT_RESOURCE_ALIAS "${shared_qml_name}")
  list(APPEND REMOTEFLASH_SHARED_QML "${shared_qml_copy}")
endforeach()
foreach(shared_qml_copy IN LISTS REMOTEFLASH_SHARED_QML)
  get_filename_component(shared_qml_copy_name "${shared_qml_copy}" NAME)
  if(shared_qml_copy_name STREQUAL "Geist.qml")
    set_source_files_properties("${shared_qml_copy}" PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
  endif()
endforeach()

# ---------------------------------------------------------------------------
# remoteflash_client: pure session process. One process per remote connection; a
# decoder/driver crash only takes down its own window.
# ---------------------------------------------------------------------------
qt_add_executable(remoteflash_client
  main.cpp
  desktop_decoder.h desktop_decoder.cpp
  video_decoder.h video_decoder.cpp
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
)

target_include_directories(remoteflash_client PRIVATE ${CMAKE_SOURCE_DIR}/shared)
target_link_libraries(remoteflash_client PRIVATE remoteflash_core remoteflash_session remoteflash_ffmpeg Qt6::Quick Qt6::GuiPrivate Qt6::QuickControls2 Qt6::Network Qt6::Widgets)

if(WIN32)
  target_link_libraries(remoteflash_client PRIVATE d3d11 dxguid)

  get_target_property(_remoteflash_qmake Qt6::qmake IMPORTED_LOCATION)
  get_filename_component(_remoteflash_qt_bin "${_remoteflash_qmake}" DIRECTORY)
  foreach(deploy_target remoteflash_client)
    add_custom_command(TARGET ${deploy_target} POST_BUILD
      COMMAND "${_remoteflash_qt_bin}/windeployqt.exe" --qmldir "${CMAKE_CURRENT_SOURCE_DIR}/qml" --verbose 0
              --no-translations --no-system-d3d-compiler --no-system-dxc-compiler --no-opengl-sw --no-compiler-runtime
              --skip-plugin-types qmltooling
              --no-quickcontrols2fusion --no-quickcontrols2fusionstyleimpl
              --no-quickcontrols2imagine --no-quickcontrols2imaginestyleimpl
              --no-quickcontrols2universal --no-quickcontrols2universalstyleimpl
              --no-quickcontrols2windowsstyleimpl --no-quickcontrols2fluentwinui3styleimpl
              "$<TARGET_FILE:${deploy_target}>"
      # windeployqt cannot tell which Controls style the app forces in C++,
      # so it copies every style's QML files; only Material (with its Basic
      # fallback) is ever used. The library flags above cover the DLLs but
      # not the qml/ module tree, hence the manual cleanup.
      COMMAND "${CMAKE_COMMAND}" -E rm -rf
              "$<TARGET_FILE_DIR:${deploy_target}>/qml/QtQuick/Controls/Fusion"
              "$<TARGET_FILE_DIR:${deploy_target}>/qml/QtQuick/Controls/Imagine"
              "$<TARGET_FILE_DIR:${deploy_target}>/qml/QtQuick/Controls/Universal"
              # QML debugger plugins are development infrastructure.
              "$<TARGET_FILE_DIR:${deploy_target}>/qmltooling"
              # Plain UDP throughout; no TLS backend is ever loaded.
              "$<TARGET_FILE_DIR:${deploy_target}>/tls"
    )
  endforeach()
endif()
