cmake_minimum_required(VERSION 3.16)

add_library(sogou_http STATIC
    http_server.cpp
)

target_include_directories(sogou_http
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

find_package(Threads REQUIRED)

target_link_libraries(sogou_http
    PUBLIC
        sogou_core_iface
        Threads::Threads
)

if(WIN32)
    target_link_libraries(sogou_http PUBLIC ws2_32)
endif()

target_compile_features(sogou_http PUBLIC cxx_std_17)
