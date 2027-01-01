cmake_minimum_required(VERSION 3.14)
project(revere_ut)

# The app's own pieces that don't need a window, compiled in directly.
add_executable(
    revere_ut
    include/test_configure_state.h
    source/test_configure_state.cpp
    include/test_browser_url.h
    source/test_browser_url.cpp
    ../source/configure_state.cpp
    include/test_tray_status.h
    source/test_tray_status.cpp
    include/test_tray_fetch.h
    source/test_tray_fetch.cpp
    ../source/tray_fetch.cpp
    include/test_plugin_status_line.h
    source/test_plugin_status_line.cpp
    include/test_plugin_setup_pane.h
    source/test_plugin_setup_pane.cpp
    ../source/tray_status.cpp
    ../source/browser_url.cpp
    include/test_cloud_download.h
    source/test_cloud_download.cpp
    ../source/cloud_download.cpp
    include/test_plugin_store_text.h
    source/test_plugin_store_text.cpp
    ../source/plugin_store_text.cpp
    include/test_render_policy.h
    source/test_render_policy.cpp
    include/test_main_window_address.h
    source/test_main_window_address.cpp
    include/test_main_window_stop.h
    source/test_main_window_stop.cpp
    include/test_camera_properties_state.h
    source/test_camera_properties_state.cpp
    include/test_main_window_size.h
    source/test_main_window_size.cpp
    include/test_x11_errors.h
    source/test_x11_errors.cpp
    include/test_camera_properties_pane.h
    source/test_camera_properties_pane.cpp
    include/test_settings_page.h
    source/test_settings_page.cpp
    include/test_scope_end.h
    source/test_scope_end.cpp
    include/test_service_unit.h
    source/test_service_unit.cpp
    ../source/service_unit.cpp
    include/test_service_access.h
    source/test_service_access.cpp
    ../source/service_access.cpp
    include/test_start_checks.h
    source/test_start_checks.cpp
    ../source/utils.cpp
)

target_include_directories(
    revere_ut PUBLIC
    include
    ../include
)

target_link_libraries(
    revere_ut LINK_PUBLIC
    experimentum
    r_utils
    r_http
    r_ui_utils
    # main_window.h's headers (test_plugin_status_line)
    r_storage
    r_disco
    r_vss
)

# Ensure this is built as a console application on Windows
if(WIN32)
    set_target_properties(revere_ut PROPERTIES
        LINK_FLAGS "/SUBSYSTEM:CONSOLE"
    )
    # main_window.h (test_plugin_status_line) uses std::max and a parameter
    # named `small`. r_macro.h includes the full windows.h, whose min/max
    # macros and rpcndr.h's `#define small char` break the header. The app
    # itself only survives because OpenCV's cvdef.h (reached via r_motion)
    # #undefs all three; nothing here includes OpenCV, so define these instead.
    target_compile_definitions(revere_ut PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
endif()
