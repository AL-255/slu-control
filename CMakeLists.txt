cmake_minimum_required(VERSION 3.24)
project(SLUControl VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Statically link MSVC runtime so release binaries are standalone (no VC++ Redistributable required)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Shared hardware & control core library
add_library(slu_core STATIC
    src/core/config.cpp
    src/core/ssam.cpp
    src/core/pd_monitor.cpp
    src/core/cpu_gpu.cpp
    src/core/telemetry.cpp
)

target_include_directories(slu_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_definitions(slu_core PUBLIC
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    _WIN32_WINNT=0x0A00
    NTDDI_VERSION=0x0A00000C
)

if(MSVC)
    target_compile_options(slu_core PUBLIC
        /W4
        /utf-8
        /permissive-
        /Zc:__cplusplus
        /wd4100
        /wd4201
    )
endif()

target_link_libraries(slu_core PUBLIC
    advapi32
    ole32
    oleaut32
    wbemuuid
    setupapi
    cfgmgr32
    hid
    powrprof
    ntdll
    shell32
)

# 1. Native Windows 11 Direct2D GUI Control Console (no console window flash)
add_executable(SLUControl WIN32
    src/main.cpp
    src/ui/curve_widget.cpp
    src/ui/main_window.cpp
    resources/app.rc
)

target_include_directories(SLUControl PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/resources
)

target_link_libraries(SLUControl PRIVATE
    slu_core
    user32
    gdi32
    comctl32
    comdlg32
    dwmapi
    uxtheme
    d2d1
    dwrite
)

if(MSVC)
    target_link_options(SLUControl PRIVATE /MANIFEST:NO)
endif()

# 2. Native Console CLI tool (synchronous PowerShell/Terminal piping & scripting)
add_executable(slu-ctl
    src/cli_main.cpp
    resources/cli.rc
)

target_link_libraries(slu-ctl PRIVATE
    slu_core
)

# 3. Unit tests
add_executable(SLUControlTests
    tests/test_core.cpp
)

target_link_libraries(SLUControlTests PRIVATE
    slu_core
)
