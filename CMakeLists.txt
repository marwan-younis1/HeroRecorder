cmake_minimum_required(VERSION 3.24)

project(HeroRecorder LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# Common Engine Sources
set(ENGINE_SOURCES
    native/src/engine/audio_device_manager.cpp
    native/src/engine/wasapi_capture.cpp
    native/src/engine/process_loopback_capture.cpp
    native/src/engine/audio_pipeline.cpp
    native/src/engine/capture_selection.cpp
    native/src/engine/settings.cpp
)

# Native GUI Executable
add_executable(HeroRecorder WIN32
    native/src/main.cpp
    native/src/ui/app_window.cpp
    native/src/ui/settings_dialog.cpp
    native/res/HeroRecorder.rc
    ${ENGINE_SOURCES}
)

target_compile_definitions(HeroRecorder PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(HeroRecorder PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(HeroRecorder PRIVATE ole32 oleaut32 oleacc avrt uuid comctl32 dwmapi shlwapi winmm shell32 mf mfplat mfreadwrite mfuuid propsys strmiids mmdevapi windowsapp)

# Test Harness Executable
add_executable(HeroRecorderTest
    native/src/test_harness.cpp
    native/src/ui/settings_dialog.cpp
    ${ENGINE_SOURCES}
)

target_compile_definitions(HeroRecorderTest PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_compile_options(HeroRecorderTest PRIVATE /W4 /permissive- /EHsc)
target_link_libraries(HeroRecorderTest PRIVATE ole32 oleaut32 oleacc avrt uuid comctl32 dwmapi shlwapi winmm shell32 mf mfplat mfreadwrite mfuuid propsys strmiids mmdevapi)

