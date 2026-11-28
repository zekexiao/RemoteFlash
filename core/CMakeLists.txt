find_package(unofficial-sodium CONFIG REQUIRED)

add_library(mslink_core STATIC
  src/crypto.cpp
  src/packetizer.cpp
  src/reassembler.cpp
  src/udp_socket.cpp
)
target_include_directories(mslink_core PUBLIC include)
target_link_libraries(mslink_core PUBLIC unofficial-sodium::sodium)
if(WIN32)
  target_link_libraries(mslink_core PUBLIC ws2_32)
endif()
