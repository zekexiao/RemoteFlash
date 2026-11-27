find_package(unofficial-sodium CONFIG REQUIRED)

add_library(tf_core STATIC
  src/crypto.cpp
  src/packetizer.cpp
  src/reassembler.cpp
  src/udp_socket.cpp
)
target_include_directories(tf_core PUBLIC include)
target_link_libraries(tf_core PUBLIC unofficial-sodium::sodium)
if(WIN32)
  target_link_libraries(tf_core PUBLIC ws2_32)
endif()
