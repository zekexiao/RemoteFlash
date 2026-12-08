# libsodium comes from vcpkg on Windows developer machines and from the system
# package manager on Linux and in the Docker build; support both. Defines
# unofficial-sodium::sodium.
if(TARGET unofficial-sodium::sodium)
  return()
endif()

find_package(unofficial-sodium CONFIG QUIET)
if(NOT TARGET unofficial-sodium::sodium)
  find_path(SODIUM_INCLUDE_DIR sodium.h REQUIRED)
  find_library(SODIUM_LIBRARY NAMES sodium libsodium REQUIRED)
  add_library(unofficial-sodium::sodium UNKNOWN IMPORTED GLOBAL)
  set_target_properties(unofficial-sodium::sodium PROPERTIES
    IMPORTED_LOCATION "${SODIUM_LIBRARY}"
    INTERFACE_INCLUDE_DIRECTORIES "${SODIUM_INCLUDE_DIR}")
  message(STATUS "using system libsodium: ${SODIUM_LIBRARY}")
endif()
