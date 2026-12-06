cmake_minimum_required(VERSION 3.16)
project(sogou_e1_asr LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

include(CTest)

option(SOGOU_ENABLE_UI "Build LVGL 320x320 UI layer" ON)
option(SOGOU_ENABLE_HTTP "Build embedded WiFi HTTP export server" ON)
option(SOGOU_ENABLE_ALSA "Enable Linux ALSA hw:2,0 hardware capture" OFF)
option(SOGOU_ENABLE_SHERPA_ONNX "Link sherpa-onnx static SDK" OFF)
option(SOGOU_ENABLE_SHERPA_NCNN "Link sherpa-ncnn static SDK" OFF)
option(SOGOU_ENABLE_SENSEVOICE_CPP "Link patched SenseVoice.cpp static SDK" OFF)
option(SOGOU_STATIC_LINK "Link executable statically where supported" OFF)

set(_SOGOU_ACTIVE_BACKENDS 0)
if(SOGOU_ENABLE_SHERPA_ONNX)
    math(EXPR _SOGOU_ACTIVE_BACKENDS "${_SOGOU_ACTIVE_BACKENDS} + 1")
endif()
if(SOGOU_ENABLE_SHERPA_NCNN)
    math(EXPR _SOGOU_ACTIVE_BACKENDS "${_SOGOU_ACTIVE_BACKENDS} + 1")
endif()
if(SOGOU_ENABLE_SENSEVOICE_CPP)
    math(EXPR _SOGOU_ACTIVE_BACKENDS "${_SOGOU_ACTIVE_BACKENDS} + 1")
endif()
if(_SOGOU_ACTIVE_BACKENDS GREATER 1)
    message(FATAL_ERROR "SOGOU_ENABLE_SENSEVOICE_CPP, SOGOU_ENABLE_SHERPA_ONNX, and SOGOU_ENABLE_SHERPA_NCNN are mutually exclusive in a single static binary; build separate SenseVoice and stream binaries.")
endif()

set(SOGOU_SHERPA_ONNX_DIR "" CACHE PATH "Path to sherpa-onnx static SDK root (include/ and lib/)")
set(SOGOU_SHERPA_NCNN_DIR "" CACHE PATH "Path to sherpa-ncnn static SDK root (include/ and lib/)")
set(SOGOU_SENSEVOICE_CPP_DIR "" CACHE PATH "Path to SenseVoice.cpp static SDK root (include/ and lib/)")
set(SOGOU_OUTPUT_NAME "" CACHE STRING "Optional override for executable output filename")

# Auto-detect Linux ALSA if requested or on Linux host/target when headers exist.
if(UNIX AND NOT APPLE AND NOT DEFINED SOGOU_ENABLE_ALSA_USER_SET)
    find_package(ALSA QUIET)
    if(ALSA_FOUND)
        set(SOGOU_ENABLE_ALSA ON CACHE BOOL "Enable Linux ALSA hw:2,0 hardware capture" FORCE)
    endif()
endif()

find_package(Threads REQUIRED)

# Shared C++17 Core <-> UI/HTTP interface library (zero external dependencies)
add_library(sogou_core_iface STATIC
    src/core/ui_bridge.cpp
)
target_include_directories(sogou_core_iface PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core
)
target_compile_features(sogou_core_iface PUBLIC cxx_std_17)

# Core Audio Capture, DSP, Async WAV Writer, NoteStore, Thermal Governor
add_library(sogou_core STATIC
    src/core/audio_dsp.cpp
    src/core/async_wav_writer.cpp
    src/core/audio_capture.cpp
    src/core/note_store.cpp
    src/core/thermal_governor.cpp
    src/core/escape_check.cpp
)
target_include_directories(sogou_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core
)
target_link_libraries(sogou_core PUBLIC
    sogou_core_iface
    Threads::Threads
)
if(SOGOU_ENABLE_ALSA)
    find_package(ALSA REQUIRED)
    target_compile_definitions(sogou_core PUBLIC SOGOU_ENABLE_ALSA)
    target_link_libraries(sogou_core PUBLIC ALSA::ALSA)
endif()

# Streaming & Batch ASR Engine, UtteranceSegmenter, VAD Gate, Transcript/SRT Writers, Adapters
add_library(sogou_asr STATIC
    src/asr/asr_backend_factory.cpp
    src/asr/mock_asr_backend.cpp
    src/asr/sensevoice_cpp_backend.cpp
    src/asr/sherpa_ncnn_backend.cpp
    src/asr/sherpa_onnx_backend.cpp
    src/asr/utterance_segmenter.cpp
    src/asr/vad_gate.cpp
    src/asr/transcript_writer.cpp
    src/asr/asr_engine.cpp
)
target_include_directories(sogou_asr PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/asr
    ${CMAKE_CURRENT_SOURCE_DIR}/src/core
)
target_link_libraries(sogou_asr PUBLIC
    sogou_core_iface
    Threads::Threads
)

if(SOGOU_ENABLE_SHERPA_ONNX)
    if(NOT SOGOU_SHERPA_ONNX_DIR AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/sdk/sherpa-onnx-v2.0.3-linux-aarch64-static/include")
        set(SOGOU_SHERPA_ONNX_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets/sdk/sherpa-onnx-v2.0.3-linux-aarch64-static")
    endif()
    if(EXISTS "${SOGOU_SHERPA_ONNX_DIR}/include")
        target_compile_definitions(sogou_asr PUBLIC SOGOU_ENABLE_SHERPA_ONNX)
        target_include_directories(sogou_asr PUBLIC "${SOGOU_SHERPA_ONNX_DIR}/include")
        file(GLOB SHERPA_ONNX_LIBS "${SOGOU_SHERPA_ONNX_DIR}/lib/*.a")
        if(UNIX AND NOT APPLE)
            target_link_libraries(sogou_asr PUBLIC -Wl,--start-group ${SHERPA_ONNX_LIBS} -Wl,--end-group m dl)
        else()
            target_link_libraries(sogou_asr PUBLIC ${SHERPA_ONNX_LIBS})
        endif()
    else()
        message(WARNING "SOGOU_ENABLE_SHERPA_ONNX=ON but SDK not found at SOGOU_SHERPA_ONNX_DIR=${SOGOU_SHERPA_ONNX_DIR}; falling back to Mock ASR.")
    endif()
endif()

if(SOGOU_ENABLE_SHERPA_NCNN)
    if(NOT SOGOU_SHERPA_NCNN_DIR AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/sdk/sherpa-ncnn/include")
        set(SOGOU_SHERPA_NCNN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets/sdk/sherpa-ncnn")
    endif()
    if(EXISTS "${SOGOU_SHERPA_NCNN_DIR}/include")
        target_compile_definitions(sogou_asr PUBLIC SOGOU_ENABLE_SHERPA_NCNN)
        target_include_directories(sogou_asr PUBLIC "${SOGOU_SHERPA_NCNN_DIR}/include")
        file(GLOB SHERPA_NCNN_LIBS "${SOGOU_SHERPA_NCNN_DIR}/lib/*.a")
        if(UNIX AND NOT APPLE)
            target_link_libraries(sogou_asr PUBLIC -Wl,--start-group ${SHERPA_NCNN_LIBS} -Wl,--end-group m dl)
            # sherpa-ncnn v2.1.15 uses ncnn simpleomp (embedded in libncnn.a); check if libgomp is needed
            find_package(OpenMP QUIET)
            if(OpenMP_CXX_FOUND AND NOT SOGOU_STATIC_LINK)
                target_link_libraries(sogou_asr PUBLIC OpenMP::OpenMP_CXX)
            endif()
        else()
            target_link_libraries(sogou_asr PUBLIC ${SHERPA_NCNN_LIBS})
        endif()
    else()
        message(WARNING "SOGOU_ENABLE_SHERPA_NCNN=ON but SDK not found at SOGOU_SHERPA_NCNN_DIR=${SOGOU_SHERPA_NCNN_DIR}; falling back to Mock ASR.")
    endif()
endif()

if(SOGOU_ENABLE_SENSEVOICE_CPP)
    if(NOT SOGOU_SENSEVOICE_CPP_DIR AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets/sdk/sensevoice-cpp/include")
        set(SOGOU_SENSEVOICE_CPP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/assets/sdk/sensevoice-cpp")
    endif()
    if(EXISTS "${SOGOU_SENSEVOICE_CPP_DIR}/include")
        target_compile_definitions(sogou_asr PUBLIC SOGOU_ENABLE_SENSEVOICE_CPP)
        target_include_directories(sogou_asr PUBLIC
            "${SOGOU_SENSEVOICE_CPP_DIR}/include"
            "${SOGOU_SENSEVOICE_CPP_DIR}/include/sense-voice"
            "${SOGOU_SENSEVOICE_CPP_DIR}/include/ggml"
        )
        file(GLOB SENSEVOICE_LIBS "${SOGOU_SENSEVOICE_CPP_DIR}/lib/*.a")
        if(UNIX AND NOT APPLE)
            target_link_libraries(sogou_asr PUBLIC -Wl,--start-group ${SENSEVOICE_LIBS} -Wl,--end-group m dl)
            if(SOGOU_STATIC_LINK AND CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
                target_link_libraries(sogou_asr PUBLIC -fopenmp)
            else()
                find_package(OpenMP QUIET)
                if(OpenMP_CXX_FOUND)
                    target_link_libraries(sogou_asr PUBLIC OpenMP::OpenMP_CXX)
                endif()
            endif()
        else()
            target_link_libraries(sogou_asr PUBLIC ${SENSEVOICE_LIBS})
        endif()
    else()
        message(WARNING "SOGOU_ENABLE_SENSEVOICE_CPP=ON but SDK not found at SOGOU_SENSEVOICE_CPP_DIR=${SOGOU_SENSEVOICE_CPP_DIR}; falling back to Mock ASR.")
    endif()
endif()

if(SOGOU_ENABLE_HTTP AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/http/CMakeLists.txt")
    add_subdirectory(src/http)
endif()

if(SOGOU_ENABLE_UI AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src/ui/CMakeLists.txt")
    add_subdirectory(src/ui)
endif()

# Main executable (deployed as /userdata/system/SogouE1-sensevoice.bin or SogouE1-stream.bin)
add_executable(SogouE1.bin
    src/app_main.cpp
)
if(SOGOU_OUTPUT_NAME)
    set_target_properties(SogouE1.bin PROPERTIES OUTPUT_NAME "${SOGOU_OUTPUT_NAME}")
elseif(SOGOU_ENABLE_SENSEVOICE_CPP)
    set_target_properties(SogouE1.bin PROPERTIES OUTPUT_NAME "SogouE1-sensevoice.bin")
elseif(SOGOU_ENABLE_SHERPA_NCNN OR SOGOU_ENABLE_SHERPA_ONNX)
    set_target_properties(SogouE1.bin PROPERTIES OUTPUT_NAME "SogouE1-stream.bin")
endif()
target_include_directories(SogouE1.bin PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(SogouE1.bin PRIVATE
    sogou_core
    sogou_asr
    Threads::Threads
)

if(TARGET sogou_http)
    target_compile_definitions(SogouE1.bin PRIVATE SOGOU_ENABLE_HTTP)
    target_link_libraries(SogouE1.bin PRIVATE sogou_http)
endif()

if(TARGET sogou_ui)
    target_compile_definitions(SogouE1.bin PRIVATE SOGOU_ENABLE_UI)
    target_link_libraries(SogouE1.bin PRIVATE sogou_ui)
endif()

if(SOGOU_STATIC_LINK AND UNIX AND NOT APPLE)
    target_link_options(SogouE1.bin PRIVATE -static-libgcc -static-libstdc++)
endif()

if(BUILD_TESTING AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/CMakeLists.txt")
    add_subdirectory(tests)
endif()
