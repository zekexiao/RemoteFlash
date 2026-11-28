find_package(Qt6 6.7 REQUIRED COMPONENTS Quick GuiPrivate ShaderTools QuickControls2 Network)
qt_standard_project_setup(REQUIRES 6.7)
qt_policy(SET QTP0004 NEW)

qt_add_executable(tf_client
  main.cpp
  stream_client.h stream_client.cpp
  video_decoder.h video_decoder.cpp
)

qt_add_qml_module(tf_client
  URI TypeFast
  VERSION 1.0
  QML_FILES
    qml/Main.qml
    qml/HomePage.qml
    qml/SessionWindow.qml
    qml/RemoteView.qml
    qml/RemoteCursor.qml
  SOURCES
    video_item.h video_item.cpp
    host_process.h host_process.cpp
    history_model.h
    relay_probe.h
)

qt6_add_shaders(tf_client "tf_client_shaders"
  PREFIX "/"
  FILES
    shaders/nv12.vert
    shaders/nv12.frag
)

target_link_libraries(tf_client PRIVATE tf_core tf_ffmpeg Qt6::Quick Qt6::GuiPrivate Qt6::QuickControls2 Qt6::Network)
if(WIN32)
  target_link_libraries(tf_client PRIVATE d3d11 dxguid)

  get_target_property(_tf_qmake Qt6::qmake IMPORTED_LOCATION)
  get_filename_component(_tf_qt_bin "${_tf_qmake}" DIRECTORY)
  add_custom_command(TARGET tf_client POST_BUILD
    COMMAND "${_tf_qt_bin}/windeployqt.exe" --qmldir "${CMAKE_CURRENT_SOURCE_DIR}/qml" --verbose 0
            --no-translations --no-system-d3d-compiler --no-opengl-sw --compiler-runtime
            "$<TARGET_FILE:tf_client>"
  )

  if(TARGET tf_host)
    add_custom_target(tf_client_runtime ALL
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:tf_host>" "$<TARGET_FILE_DIR:tf_client>/tf_host.exe"
    )
    add_dependencies(tf_client_runtime tf_client tf_host)
  endif()
endif()
