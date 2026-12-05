cmake_minimum_required(VERSION 3.16)

include(FetchContent)

set(SOGOU_LVGL_DIR "" CACHE PATH "Optional local path to pre-fetched LVGL v9.x source tree")

set(LV_LVGL_H_INCLUDE_SIMPLE ON CACHE BOOL "" FORCE)
set(LV_CONF_INCLUDE_SIMPLE ON CACHE BOOL "" FORCE)
set(LV_CONF_PATH "${CMAKE_CURRENT_SOURCE_DIR}/lv_conf.h" CACHE PATH "" FORCE)
set(LV_CONF_BUILD_DISABLE_THORVG_INTERNAL ON CACHE BOOL "" FORCE)
set(LV_CONF_BUILD_DISABLE_EXAMPLES ON CACHE BOOL "" FORCE)
set(LV_CONF_BUILD_DISABLE_DEMOS ON CACHE BOOL "" FORCE)

if(SOGOU_LVGL_DIR AND EXISTS "${SOGOU_LVGL_DIR}/CMakeLists.txt")
    message(STATUS "Using local LVGL from SOGOU_LVGL_DIR=${SOGOU_LVGL_DIR}")
    add_subdirectory("${SOGOU_LVGL_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/lvgl_build")
else()
    FetchContent_Declare(
        lvgl
        URL https://github.com/lvgl/lvgl/archive/refs/tags/v9.2.2.tar.gz
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    FetchContent_MakeAvailable(lvgl)
endif()

add_library(sogou_ui STATIC
    e1_hal.cpp
    e1_ui.cpp
    fonts/font_e1_zh_20.c
)

target_include_directories(sogou_ui
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}
)

find_package(Threads REQUIRED)

target_link_libraries(sogou_ui
    PUBLIC
        sogou_core_iface
        lvgl::lvgl
        Threads::Threads
)

target_compile_features(sogou_ui PUBLIC cxx_std_17)
