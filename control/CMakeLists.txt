find_package(Qt6 6.7 REQUIRED COMPONENTS Quick QuickControls2 Network Widgets)
qt_standard_project_setup(REQUIRES 6.7)
# AUTORCC is not part of qt_standard_project_setup: without it the appicon.qrc
# sources listed in qt_add_executable are silently never compiled, and every
# ":/icons/appicon.png" lookup (tray icon, titlebar icon) comes up empty.
set(CMAKE_AUTORCC ON)
qt_policy(SET QTP0004 NEW)

# QWindowKit: frameless window with native Windows behavior (snap layouts,
# resize margins, system buttons). Static quick-only build fetched from the
# pinned release tag; not in the vcpkg registry snapshot this project uses.
include(FetchContent)
set(QWINDOWKIT_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(QWINDOWKIT_BUILD_QUICK ON CACHE BOOL "" FORCE)
set(QWINDOWKIT_BUILD_WIDGETS OFF CACHE BOOL "" FORCE)
set(QWINDOWKIT_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(QWINDOWKIT_BUILD_DOCUMENTATIONS OFF CACHE BOOL "" FORCE)
set(QWINDOWKIT_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(QWindowKit
  GIT_REPOSITORY https://github.com/stdware/qwindowkit.git
  GIT_TAG 1.5.0
  GIT_SHALLOW TRUE
  GIT_SUBMODULES qmsetup
)
FetchContent_MakeAvailable(QWindowKit)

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
# remoteflash: control center. No video pipeline at all - it only manages settings,
# history, the share backend and the session processes.
# ---------------------------------------------------------------------------
qt_add_executable(remoteflash
  control_main.cpp
  appicon.qrc
)
if(WIN32)
  set_target_properties(remoteflash PROPERTIES WIN32_EXECUTABLE TRUE)
  target_sources(remoteflash PRIVATE resources.rc)
endif()

qt_add_qml_module(remoteflash
  URI remoteflashmain
  VERSION 1.0
  # The shared components are configure-time copies outside the source module
  # tree, whose relative paths qmlcache cannot encode; these files are small
  # and the cache would save microseconds, so cache generation is off.
  NO_CACHEGEN
  QML_FILES
    qml/Main.qml
    qml/HomePage.qml
    qml/Sidebar.qml
    qml/HomeView.qml
    qml/DevicesView.qml
    qml/DeviceRow.qml
    qml/GroupChip.qml
    qml/SettingsView.qml
    qml/TitleButton.qml
    qml/IconButton.qml
    qml/FormRow.qml
    ${REMOTEFLASH_SHARED_QML}
  RESOURCES
    qml/icons/nav-home.svg
    qml/icons/nav-history.svg
    qml/icons/nav-settings.svg
    qml/icons/icon-copy.svg
    qml/icons/icon-eye.svg
    qml/icons/icon-eye-off.svg
    qml/icons/icon-refresh.svg
    qml/icons/icon-device.svg
    qml/icons/icon-chevron.svg
    qml/icons/nav-devices.svg
  SOURCES
    host_process.h host_process.cpp
    log_manager.h
    device_model.h
    relay_probe.h
    session_launcher.h
)

target_include_directories(remoteflash PRIVATE ${CMAKE_SOURCE_DIR}/shared)
target_link_libraries(remoteflash PRIVATE remoteflash_core Qt6::Quick Qt6::QuickControls2 Qt6::Network Qt6::Widgets QWindowKit::Quick)

if(WIN32)

  get_target_property(_remoteflash_qmake Qt6::qmake IMPORTED_LOCATION)
  get_filename_component(_remoteflash_qt_bin "${_remoteflash_qmake}" DIRECTORY)
  foreach(deploy_target remoteflash)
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

  # Everything the control center needs at runtime sits next to it: remoteflash,
  # remoteflash_client (same output dir already) and remoteflash_host (copied here).
  if(TARGET remoteflash_host)
    add_custom_target(remoteflash_client_runtime ALL
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:remoteflash_host>" "$<TARGET_FILE_DIR:remoteflash>/remoteflash_host.exe"
    )
    add_dependencies(remoteflash_client_runtime remoteflash remoteflash_host)
  endif()
endif()
