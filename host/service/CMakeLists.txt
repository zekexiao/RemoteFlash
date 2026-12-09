add_executable(remoteflash_service
  main.cpp
  service.cpp
  ../device_id.cpp
)

target_link_libraries(remoteflash_service PRIVATE remoteflash_core advapi32 userenv wtsapi32 crypt32)
target_include_directories(remoteflash_service PRIVATE ${CMAKE_SOURCE_DIR}/host/common)
