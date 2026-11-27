find_package(Qt6 6.7 REQUIRED COMPONENTS Quick GuiPrivate ShaderTools)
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
  QML_FILES qml/Main.qml
  SOURCES video_item.h video_item.cpp
)

qt6_add_shaders(tf_client "tf_client_shaders"
  PREFIX "/"
  FILES
    shaders/nv12.vert
    shaders/nv12.frag
)

target_link_libraries(tf_client PRIVATE tf_core tf_ffmpeg Qt6::Quick Qt6::GuiPrivate)
if(WIN32)
  target_link_libraries(tf_client PRIVATE d3d11 dxguid)
endif()
