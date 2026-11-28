find_package(Qt6 6.7 REQUIRED COMPONENTS Quick GuiPrivate ShaderTools QuickControls2 Network)
qt_standard_project_setup(REQUIRES 6.7)
qt_policy(SET QTP0004 NEW)

# Shared QML components (Geist palette, buttons, fields, ...). The very same
# sources are compiled into both executables' QML modules: the two processes
# can never share a compiled-in module, so each gets its own copy of the types
# under its own URI. Source reuse is total; binary duplication is a few KB of
# compiled QML.
set(REMOTEFLASH_SHARED_QML
  qml/shared/Geist.qml
  qml/shared/GeistButton.qml
  qml/shared/GeistField.qml
  qml/shared/NavItem.qml
  qml/shared/FieldLabel.qml
  qml/shared/StatusDot.qml
  qml/shared/CopyLink.qml
)
set_source_files_properties(qml/shared/Geist.qml PROPERTIES QT_QML_SINGLETON_TYPE TRUE)

# ---------------------------------------------------------------------------
# remoteflash_client: pure session process. One process per remote connection; a
# decoder/driver crash only takes down its own window.
# ---------------------------------------------------------------------------
qt_add_executable(remoteflash_client
  main.cpp
  connect_args.h
  stream_client.h stream_client.cpp
  video_decoder.h video_decoder.cpp
)

qt_add_qml_module(remoteflash_client
  URI remoteflash
  VERSION 1.0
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

target_link_libraries(remoteflash_client PRIVATE remoteflash_core remoteflash_ffmpeg Qt6::Quick Qt6::GuiPrivate Qt6::QuickControls2 Qt6::Network)

# ---------------------------------------------------------------------------
# remoteflash: control center. No video pipeline at all - it only manages settings,
# history, the share backend and the session processes.
# ---------------------------------------------------------------------------
qt_add_executable(remoteflash
  control_main.cpp
  connect_args.h
)

qt_add_qml_module(remoteflash
  URI remoteflashmain
  VERSION 1.0
  QML_FILES
    qml/Main.qml
    qml/HomePage.qml
    qml/Sidebar.qml
    qml/HomeView.qml
    qml/HistoryView.qml
    qml/SettingsView.qml
    ${REMOTEFLASH_SHARED_QML}
  SOURCES
    host_process.h host_process.cpp
    history_model.h
    relay_probe.h
    session_launcher.h
)

target_link_libraries(remoteflash PRIVATE remoteflash_core Qt6::Quick Qt6::QuickControls2 Qt6::Network)

if(WIN32)
  target_link_libraries(remoteflash_client PRIVATE d3d11 dxguid)

  get_target_property(_remoteflash_qmake Qt6::qmake IMPORTED_LOCATION)
  get_filename_component(_remoteflash_qt_bin "${_remoteflash_qmake}" DIRECTORY)
  foreach(deploy_target remoteflash_client remoteflash)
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
              "$<TARGET_FILE_DIR:${deploy_target}>/qml/QtQuick/Controls/Windows"
              "$<TARGET_FILE_DIR:${deploy_target}>/qml/QtQuick/Controls/FluentWinUI3"
              # QML debugger plugins are development infrastructure.
              "$<TARGET_FILE_DIR:${deploy_target}>/qmltooling"
              # Plain UDP throughout; no TLS backend is ever loaded.
              "$<TARGET_FILE_DIR:${deploy_target}>/tls"
    )
  endforeach()

  # Everything the control center needs at runtime sits next to it: remoteflash,
  # remoteflash_client (same output dir already) and remoteflash_host (copied here).
  if(TARGET remoteflash_host)
    add_custom_target(remoteflash_client_runtime ALL
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:remoteflash_host>" "$<TARGET_FILE_DIR:remoteflash>/remoteflash_host.exe"
    )
    add_dependencies(remoteflash_client_runtime remoteflash remoteflash_host)
  endif()
endif()
