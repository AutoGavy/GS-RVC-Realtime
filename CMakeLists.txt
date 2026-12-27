cmake_minimum_required(VERSION 3.20)
project(GSRVCRealtime VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(GS_RVC_BUILD_TESTS "Build unit tests" ON)

add_library(gs_rvc_core STATIC
    src/core/WorkerClient.cpp
    src/core/Settings.cpp
    src/audio/WasapiEngine.cpp
)

target_include_directories(gs_rvc_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(gs_rvc_core PUBLIC
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    GS_RVC_VERSION_STR="${PROJECT_VERSION}"
)

target_link_libraries(gs_rvc_core PUBLIC
    ole32
    avrt
    mmdevapi
    ksuser
    uuid
)

add_executable(GSRVCRealtime WIN32
    src/main.cpp
    src/ui/AppWindow.cpp
    src/ui/TrayIcon.cpp
    resources/app.rc
)

target_link_libraries(GSRVCRealtime PRIVATE
    gs_rvc_core
    d2d1
    dwrite
    dwmapi
    shell32
    shlwapi
    comdlg32
    uxtheme
    user32
    gdi32
    advapi32
)

foreach(target gs_rvc_core GSRVCRealtime)
    if(MSVC)
        target_compile_options(${target} PRIVATE
            /W4
            /permissive-
            /utf-8
            /Zc:__cplusplus
            $<$<CONFIG:Release>:/O2 /Oi /Ot /GL /arch:AVX2>
        )
        set_property(TARGET ${target} PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
        )
    endif()
endforeach()

if(MSVC)
    target_link_options(GSRVCRealtime PRIVATE
        $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF>
    )
    set_target_properties(GSRVCRealtime PROPERTIES
        LINK_FLAGS "/MANIFEST:NO"
    )
endif()

add_custom_command(TARGET GSRVCRealtime POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:GSRVCRealtime>/worker"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/worker/rvc_worker.py"
        "$<TARGET_FILE_DIR:GSRVCRealtime>/worker/rvc_worker.py"
)

if(GS_RVC_BUILD_TESTS)
    enable_testing()
    add_executable(gs_rvc_tests
        tests/core_tests.cpp
    )
    target_link_libraries(gs_rvc_tests PRIVATE gs_rvc_core)
    if(MSVC)
        target_compile_options(gs_rvc_tests PRIVATE /W4 /permissive- /utf-8 /Zc:__cplusplus)
        set_property(TARGET gs_rvc_tests PROPERTY
            MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
        )
    endif()
    add_test(NAME gs_rvc_tests COMMAND gs_rvc_tests)
endif()
