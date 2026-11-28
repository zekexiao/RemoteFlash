find_package(Qt6 6.7 REQUIRED COMPONENTS Quick GuiPrivate ShaderTools QuickControls2 Network)
qt_standard_project_setup(REQUIRES 6.7)
qt_policy(SET QTP0004 NEW)

# Shared QML components (Geist palette, buttons, fields, ...). The very same
# sources are compiled into both executables' QML modules: the two processes
# can never share a compiled-in module, so each gets its own copy of the types
# under its own URI. Source reuse is total; binary duplication is a few KB of
# compiled QML.
set(TF_SHARED_QML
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
# tf_client: pure session process. One process per remote connection; a
# decoder/driver crash only takes down its own window.
# ---------------------------------------------------------------------------
qt_add_executable(tf_client
  main.cpp
  connect_args.h
  stream_client.h stream_client.cpp
  video_decoder.h video_decoder.cpp
)

qt_add_qml_module(tf_client
  URI TypeFast
  VERSION 1.0
  QML_FILES
    qml/SessionWindow.qml
    qml/RemoteView.qml
    qml/RemoteCursor.qml
    ${TF_SHARED_QML}
  SOURCES
    video_item.h video_item.cpp
)

qt6_add_shaders(tf_client "tf_client_shaders"
  PREFIX "/"
  FILES
    shaders/nv12.vert
    shaders/nv12.frag
)

target_link_libraries(tf_client PRIVATE tf_core tf_ffmpeg Qt6::Quick Qt6::GuiPrivate Qt6::QuickControls2 Qt6::Network)

# ---------------------------------------------------------------------------
# tf_main: control center. No video pipeline at all - it only manages settings,
# history, the share backend and the session processes.
# ---------------------------------------------------------------------------
qt_add_executable(tf_main
  control_main.cpp
  connect_args.h
)

qt_add_qml_module(tf_main
  URI TypeFastMain
  VERSION 1.0
  QML_FILES
    qml/Main.qml
    qml/HomePage.qml
    qml/Sidebar.qml
    qml/HomeView.qml
    qml/HistoryView.qml
    qml/SettingsView.qml
    ${TF_SHARED_QML}
  SOURCES
    host_process.h host_process.cpp
    history_model.h
    relay_probe.h
    session_launcher.h
)

target_link_libraries(tf_main PRIVATE tf_core Qt6::Quick Qt6::QuickControls2 Qt6::Network)

if(WIN32)
  target_link_libraries(tf_client PRIVATE d3d11 dxguid)

  get_target_property(_tf_qmake Qt6::qmake IMPORTED_LOCATION)
  get_filename_component(_tf_qt_bin "${_tf_qmake}" DIRECTORY)
  foreach(deploy_target tf_client tf_main)
    add_custom_command(TARGET ${deploy_target} POST_BUILD
      COMMAND "${_tf_qt_bin}/windeployqt.exe" --qmldir "${CMAKE_CURRENT_SOURCE_DIR}/qml" --verbose 0
              --no-translations --no-system-d3d-compiler --no-opengl-sw --no-compiler-runtime
              "$<TARGET_FILE:${deploy_target}>"
    )
  endforeach()

  # Everything the control center needs at runtime sits next to it: tf_main,
  # tf_client (same output dir already) and tf_host (copied here).
  if(TARGET tf_host)
    add_custom_target(tf_client_runtime ALL
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:tf_host>" "$<TARGET_FILE_DIR:tf_main>/tf_host.exe"
    )
    add_dependencies(tf_client_runtime tf_main tf_host)
  endif()
endif()
