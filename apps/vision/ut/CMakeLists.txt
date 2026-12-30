cmake_minimum_required(VERSION 3.14)
project(vision_ut)

# The app's own pieces that don't need a window, compiled in directly.
add_executable(
    vision_ut
    include/test_stream_info.h
    source/test_stream_info.cpp
    include/test_control_bar_state.h
    source/test_control_bar_state.cpp
    include/test_export_progress.h
    source/test_export_progress.cpp
    ../source/timerange.cpp
)

target_include_directories(
    vision_ut PUBLIC
    include
    ../include
)

target_link_libraries(
    vision_ut LINK_PUBLIC
    experimentum
    r_utils
    r_ui_utils
    SDL2::SDL2
)

# Ensure this is built as a console application on Windows
if(WIN32)
    set_target_properties(vision_ut PROPERTIES
        LINK_FLAGS "/SUBSYSTEM:CONSOLE"
    )
    target_compile_definitions(vision_ut PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
