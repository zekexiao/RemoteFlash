find_package(libuv CONFIG REQUIRED)

add_executable(tf_relay main.cpp)
target_include_directories(tf_relay PRIVATE ../core/include)
target_link_libraries(tf_relay PRIVATE $<IF:$<TARGET_EXISTS:libuv::uv_a>,libuv::uv_a,libuv::uv>)
