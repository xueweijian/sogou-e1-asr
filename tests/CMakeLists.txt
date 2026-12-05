add_executable(test_dsp
    test_dsp.cpp
)
target_link_libraries(test_dsp PRIVATE sogou_core)
add_test(NAME unit_dsp COMMAND test_dsp)

add_executable(test_ring_and_catchup
    test_ring_and_catchup.cpp
)
target_link_libraries(test_ring_and_catchup PRIVATE sogou_core sogou_asr)
add_test(NAME integration_ring_catchup COMMAND test_ring_and_catchup)

add_executable(test_core_modules
    test_core_modules.cpp
)
target_link_libraries(test_core_modules PRIVATE sogou_core sogou_asr)
add_test(NAME unit_core_modules COMMAND test_core_modules)

if(TARGET sogou_ui OR TARGET sogou_http)
    add_executable(test_ui_and_http
        test_ui_and_http.cpp
    )
    target_link_libraries(test_ui_and_http PRIVATE sogou_core_iface)
    if(TARGET sogou_ui)
        target_compile_definitions(test_ui_and_http PRIVATE SOGOU_ENABLE_UI)
        target_link_libraries(test_ui_and_http PRIVATE sogou_ui)
    endif()
    if(TARGET sogou_http)
        target_compile_definitions(test_ui_and_http PRIVATE SOGOU_ENABLE_HTTP)
        target_link_libraries(test_ui_and_http PRIVATE sogou_http)
    endif()
    add_test(NAME integration_ui_http COMMAND test_ui_and_http)
endif()

if(UNIX)
    find_program(SH_EXECUTABLE sh)
    if(SH_EXECUTABLE)
        add_test(NAME script_escape_hatch
            COMMAND "${SH_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/test_escape_hatch.sh"
        )
    endif()
endif()
