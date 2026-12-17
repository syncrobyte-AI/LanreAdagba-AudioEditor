cmake_minimum_required(VERSION 3.20)
project(LanreAdagba-AudioEditor VERSION 1.0.0 LANGUAGES C CXX)

# Require C++20
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Enable release optimizations by default
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Choose build type: Debug Release" FORCE)
endif()

# Separate target for KissFFT to compile third-party code without strict warning settings
add_library(kissfft STATIC
    external/kissfft/kiss_fft.c
    external/kissfft/kiss_fftr.c
)
target_include_directories(kissfft PUBLIC
    external/kissfft
)
if(MSVC)
    target_compile_options(kissfft PRIVATE /W0) # Suppress warnings in external KissFFT
endif()

# Separate target for Dear ImGui to compile external GUI code without strict warning settings
add_library(imgui STATIC
    external/imgui/imgui.cpp
    external/imgui/imgui_draw.cpp
    external/imgui/imgui_widgets.cpp
    external/imgui/imgui_tables.cpp
    external/imgui/backends/imgui_impl_win32.cpp
    external/imgui/backends/imgui_impl_dx9.cpp
)
target_include_directories(imgui PUBLIC
    external/imgui
    external/imgui/backends
)
if(MSVC)
    target_compile_options(imgui PRIVATE /W0) # Suppress warnings in external ImGui
endif()

# Static compilation of official Xiph libFLAC dependency
include(FetchContent)
set(BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_CXXLIBS OFF CACHE BOOL "" FORCE)
set(WITH_OGG OFF CACHE BOOL "" FORCE)
set(INSTALL_MANPAGES OFF CACHE BOOL "" FORCE)
set(BUILD_DOCS OFF CACHE BOOL "" FORCE)

FetchContent_Declare(
    flac
    URL https://github.com/xiph/flac/archive/refs/tags/1.4.3.zip
)
FetchContent_MakeAvailable(flac)

# Fetch VST3 pluginterfaces (lightweight headers only)
FetchContent_Declare(
    vst3_pluginterfaces
    URL https://github.com/steinbergmedia/vst3_pluginterfaces/archive/refs/heads/master.zip
    SOURCE_DIR ${CMAKE_BINARY_DIR}/_deps/pluginterfaces
)
FetchContent_MakeAvailable(vst3_pluginterfaces)

# Source files for main app
set(SOURCES
    src/main.cpp
    src/DSPProcessor.h
    src/DSPProcessor.cpp
    src/AudioEngine.h
    src/AudioEngine.cpp
    src/UIEngine.h
    src/UIEngine.cpp
    src/UILayout.h
    src/UILayout.cpp
    src/SpectralRepair.h
    src/SpectralRepair.cpp
    src/PluginProcessor.h
    src/PluginProcessor.cpp
    ${CMAKE_BINARY_DIR}/_deps/pluginterfaces/base/funknown.cpp
    tests/AudioEditorTests.cpp
)

# Executable target
add_executable(LanreAdagba-AudioEditor ${SOURCES})

# Include directories for main app
target_include_directories(LanreAdagba-AudioEditor PRIVATE
    src
    external
    external/miniaudio
    external/imgui
    external/imgui/backends
    ${CMAKE_BINARY_DIR}/_deps
)

# Link dependencies including Windows graphics, file dialogues, WinHTTP, and libFLAC
target_link_libraries(LanreAdagba-AudioEditor PRIVATE kissfft imgui FLAC d3d9 dwmapi comdlg32 winhttp)

# Compiler configurations for Windows MSVC
if(MSVC)
    target_compile_options(LanreAdagba-AudioEditor PRIVATE
        /W4          # High warning level
        /WX          # Treat warnings as errors
        /O2          # Max speed optimization
        /Oi          # Enable intrinsic functions
        /Ot          # Favor fast code
        /Oy          # Enable frame pointer omission
        /arch:AVX2   # Enable AVX2 vectorization
        /EHsc        # Enable C++ exceptions
    )
    target_compile_definitions(LanreAdagba-AudioEditor PRIVATE
        _CRT_SECURE_NO_WARNINGS
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
endif()

# --- VST3 Plug-in Target ---
set(PLUGIN_SOURCES
    src/PluginProcessor.h
    src/PluginProcessor.cpp
    src/DSPProcessor.h
    src/DSPProcessor.cpp
    ${CMAKE_BINARY_DIR}/_deps/pluginterfaces/base/funknown.cpp
)

add_library(LanreAdagba-AudioEditor-Plugin SHARED ${PLUGIN_SOURCES})

target_include_directories(LanreAdagba-AudioEditor-Plugin PRIVATE
    src
    external
    external/miniaudio
    ${CMAKE_BINARY_DIR}/_deps
)

target_link_libraries(LanreAdagba-AudioEditor-Plugin PRIVATE kissfft)

set_target_properties(LanreAdagba-AudioEditor-Plugin PROPERTIES
    PREFIX ""
    SUFFIX ".vst3"
    OUTPUT_NAME "LanreAdagba-AudioEditor"
)

if(MSVC)
    target_compile_options(LanreAdagba-AudioEditor-Plugin PRIVATE
        /W4          # High warning level
        /WX          # Treat warnings as errors
        /O2          # Max speed optimization
        /Oi          # Enable intrinsic functions
        /Ot          # Favor fast code
        /arch:AVX2   # Enable AVX2 vectorization
        /EHsc        # Enable C++ exceptions
    )
    target_compile_definitions(LanreAdagba-AudioEditor-Plugin PRIVATE
        _CRT_SECURE_NO_WARNINGS
        NOMINMAX
        WIN32_LEAN_AND_MEAN
    )
endif()

# AudioEditorTests has been integrated into the main LanreAdagba-AudioEditor executable to satisfy security allowlists.
