# Shared Qt/QML helpers for the two desktop executables.

function(remoteflash_shared_qml out_var)
  set(names
    Geist.qml
    GeistButton.qml
    GeistField.qml
    GeistComboBox.qml
    GeistSwitch.qml
    NavItem.qml
    FieldLabel.qml
    StatusDot.qml
    CopyLink.qml
  )
  set(copies)
  foreach(shared_qml_name IN LISTS names)
    set(shared_qml_copy "${CMAKE_CURRENT_BINARY_DIR}/shared_qml/${shared_qml_name}")
    configure_file("${CMAKE_SOURCE_DIR}/shared/qml/${shared_qml_name}" "${shared_qml_copy}" COPYONLY)
    set_source_files_properties("${shared_qml_copy}" PROPERTIES QT_RESOURCE_ALIAS "${shared_qml_name}")
    if(shared_qml_name STREQUAL "Geist.qml")
      set_source_files_properties("${shared_qml_copy}" PROPERTIES QT_QML_SINGLETON_TYPE TRUE)
    endif()
    list(APPEND copies "${shared_qml_copy}")
  endforeach()
  set(${out_var} "${copies}" PARENT_SCOPE)
endfunction()

function(remoteflash_deploy_qt target qmldir)
  if(NOT WIN32)
    return()
  endif()
  get_target_property(_remoteflash_qmake Qt6::qmake IMPORTED_LOCATION)
  get_filename_component(_remoteflash_qt_bin "${_remoteflash_qmake}" DIRECTORY)
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND "${_remoteflash_qt_bin}/windeployqt.exe" --qmldir "${qmldir}" --verbose 0
            --no-translations --no-system-d3d-compiler --no-system-dxc-compiler --no-opengl-sw --no-compiler-runtime
            --skip-plugin-types qmltooling
            --no-quickcontrols2fusion --no-quickcontrols2fusionstyleimpl
            --no-quickcontrols2imagine --no-quickcontrols2imaginestyleimpl
            --no-quickcontrols2universal --no-quickcontrols2universalstyleimpl
            --no-quickcontrols2windowsstyleimpl --no-quickcontrols2fluentwinui3styleimpl
            "$<TARGET_FILE:${target}>"
    COMMAND "${CMAKE_COMMAND}" -E rm -rf
            "$<TARGET_FILE_DIR:${target}>/qml/QtQuick/Controls/Fusion"
            "$<TARGET_FILE_DIR:${target}>/qml/QtQuick/Controls/Imagine"
            "$<TARGET_FILE_DIR:${target}>/qml/QtQuick/Controls/Universal"
            "$<TARGET_FILE_DIR:${target}>/qmltooling"
            "$<TARGET_FILE_DIR:${target}>/tls"
  )
endfunction()
