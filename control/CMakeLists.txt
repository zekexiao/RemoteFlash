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

remoteflash_shared_qml(REMOTEFLASH_SHARED_QML)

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
    qml/ControlCenter.qml
    qml/TitleBar.qml
    qml/HomePage.qml
    qml/Sidebar.qml
    qml/HomeView.qml
    qml/ShareCard.qml
    qml/ConnectCard.qml
    qml/RecentConnectionRow.qml
    qml/DevicesView.qml
    qml/DeviceRow.qml
    qml/DeviceEditDialog.qml
    qml/GroupNameDialog.qml
    qml/GroupMenu.qml
    qml/DeviceDeletePopup.qml
    qml/GroupChip.qml
    qml/SettingsView.qml
    qml/SettingsSection.qml
    qml/ShareSettingsSection.qml
    qml/ConnectSettingsSection.qml
    qml/AccountSettingsSection.qml
    qml/LogSettingsSection.qml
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
    host_broker.h host_broker.cpp
    account_client.h account_client.cpp
    service_link.h service_link.cpp
    elevation.h elevation.cpp
    elevated_start.h elevated_start.cpp
    single_instance.h single_instance.cpp
    close_to_tray_filter.h close_to_tray_filter.cpp
    log_manager.h log_manager.cpp
    device_model.h device_model.cpp
    relay_probe.h relay_probe.cpp
    session_launcher.h session_launcher.cpp
    ${CMAKE_SOURCE_DIR}/shared/child_job.h
    ${CMAKE_SOURCE_DIR}/shared/secret_store.h
    ${CMAKE_SOURCE_DIR}/shared/service_protocol.h
)

target_include_directories(remoteflash PRIVATE ${CMAKE_SOURCE_DIR}/shared)
target_link_libraries(remoteflash PRIVATE remoteflash_core Qt6::Quick Qt6::QuickControls2 Qt6::Network Qt6::Widgets QWindowKit::Quick)
if(WIN32)
  target_link_libraries(remoteflash PRIVATE crypt32)
endif()

if(WIN32)

  remoteflash_deploy_qt(remoteflash "${CMAKE_CURRENT_SOURCE_DIR}/qml")

  # Everything the control center needs at runtime sits next to it: remoteflash,
  # remoteflash_client (same output dir already) and remoteflash_host (copied here).
  if(TARGET remoteflash_host)
    add_custom_target(remoteflash_client_runtime ALL
      COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:remoteflash_host>" "$<TARGET_FILE_DIR:remoteflash>/remoteflash_host.exe"
    )
    add_dependencies(remoteflash_client_runtime remoteflash remoteflash_host)
  endif()
endif()
