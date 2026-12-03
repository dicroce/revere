cmake_minimum_required(VERSION 3.14)

if(APPLE)
    project(revere_app LANGUAGES CXX OBJCXX)
else()
    project(revere_app)
endif()

# Generate version header (uses REVERE_VERSION_STRING, REVERE_GIT_REVISION, REVERE_GIT_DESCRIBE from root)
configure_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/include/revere_version.h.in
    ${CMAKE_BINARY_DIR}/generated/revere_version.h
    @ONLY
)

include(FetchContent)

# Set RPATH - skip for packaged builds (Flatpak/Snap use standard library paths)
if(NOT PACKAGED_BUILD)
    if(APPLE)
        set(CMAKE_INSTALL_RPATH "@executable_path/../lib;@executable_path")
        set(CMAKE_BUILD_RPATH "@executable_path/../lib;@executable_path/../../libs/r_utils;@executable_path/../../libs/r_ui_utils;@executable_path/../../libs/r_av;@executable_path/../../libs/r_pipeline;@executable_path/../../libs/r_storage;@executable_path/../../libs/r_motion;@executable_path/../../libs/r_onvif;@executable_path/../../libs/r_http;@executable_path/../../libs/r_db;@executable_path/../../libs/r_fakey;@executable_path/../../libs/r_cameras")
    else()
        set(CMAKE_INSTALL_RPATH $ORIGIN)
    endif()
endif()

FetchContent_Declare(
    traypp
    GIT_REPOSITORY https://github.com/dicroce/traypp
    GIT_TAG master
)

FetchContent_MakeAvailable(traypp)

# On macOS, patch traypp: show app in Cmd-Tab / Dock. The menu bar icon
# (R-menubar.png) stays a template image, so it follows the menu bar's colour.
if(APPLE)
    file(READ ${traypp_SOURCE_DIR}/tray/src/core/macos/tray.mm TRAY_MM_CONTENT)
    string(REPLACE "[nsIcon setTemplate:NO]" "[nsIcon setTemplate:YES]" TRAY_MM_CONTENT "${TRAY_MM_CONTENT}")
    string(REPLACE "NSApplicationActivationPolicyAccessory" "NSApplicationActivationPolicyRegular" TRAY_MM_CONTENT "${TRAY_MM_CONTENT}")
    file(WRITE ${traypp_SOURCE_DIR}/tray/src/core/macos/tray.mm "${TRAY_MM_CONTENT}")
endif()

FetchContent_Declare(
    pugixml
    GIT_REPOSITORY https://github.com/zeux/pugixml.git
    GIT_TAG        v1.15
)

set(PUGIXML_BUILD_SHARED OFF CACHE BOOL "")
set(PUGIXML_INSTALL OFF CACHE BOOL "Disable pugixml install target")

FetchContent_MakeAvailable(pugixml)

file(GLOB REVERE_HEADERS
    ${CMAKE_CURRENT_SOURCE_DIR}/include/*.h
)

file(GLOB REVERE_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/source/*.cpp
)

if(${CMAKE_SYSTEM_NAME} MATCHES "Windows")
    add_executable(
        revere WIN32
        ${REVERE_HEADERS}
        ${REVERE_SOURCES}
        revere.rc
    )
elseif(${CMAKE_SYSTEM_NAME} MATCHES "Darwin")
    add_executable(
        revere MACOSX_BUNDLE
        ${REVERE_HEADERS}
        ${REVERE_SOURCES}
        ${CMAKE_CURRENT_SOURCE_DIR}/source/macos_activation.mm
        ${CMAKE_CURRENT_SOURCE_DIR}/source/vision_launch.mm
    )
    target_link_libraries(revere "-framework AppKit")
else()
    add_executable(
        revere
        ${REVERE_HEADERS}
        ${REVERE_SOURCES}
    )
endif()

#target_compile_definitions(
#    revere PUBLIC
#    USE_STD_FILESYSTEM
#)

# revere loads the motion plugins beside it but doesn't link them, so nothing else makes sure they're rebuilt with it.
# One left from before a change to revere's libraries doesn't load (r_motion_plugin.h, R_MOTION_PLUGIN_ABI_VERSION).
foreach(_motion_plugin yolox_motion_plugin test_plugin)
    if(TARGET ${_motion_plugin})
        add_dependencies(revere ${_motion_plugin})
    endif()
endforeach()

target_include_directories(
    revere PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${CMAKE_BINARY_DIR}/generated>
    $<INSTALL_INTERFACE:include>
)

target_link_libraries(
    revere
    r_ui_utils
    r_disco
    r_onvif
    r_storage
    r_fakey
    r_vss
    r_motion
    r_av
    r_pipeline
    r_db
    r_http
    r_utils
    imgui
    pugixml
    opencv::opencv
    gstreamer::gstreamer
    ffmpeg::ffmpeg
    SDL2::SDL2
    uuid::uuid
    platform::platform
)

# Link tray library on all platforms
target_link_libraries(revere tray)

# Xlib, for the X error handler (source/x11_errors.cpp). SDL loads Xlib by itself, so revere doesn't otherwise link
# it; without it the handler is left out and the build is as before.
if(${CMAKE_SYSTEM_NAME} MATCHES "Linux")
    find_package(X11)
    if(X11_FOUND)
        target_include_directories(revere PRIVATE ${X11_INCLUDE_DIR})
        target_link_libraries(revere ${X11_X11_LIB})
        target_compile_definitions(revere PRIVATE REVERE_HAVE_X11)
    endif()
endif()

if(${CMAKE_SYSTEM_NAME} MATCHES "Linux")
    if (CMAKE_BUILD_TYPE STREQUAL "Debug")
        target_compile_options(revere PUBLIC -rdynamic -ggdb3 -fno-omit-frame-pointer -mno-omit-leaf-frame-pointer -fasynchronous-unwind-tables -Wl,--whole-archive)
    endif()

    # XDG desktop entry + icon for plain `make install` on Linux.
    # Snap builds skip this — snap/snapcraft.yaml's desktop-integration part installs its own.
    if(NOT PACKAGED_BUILD)
        include(GNUInstallDirs)
        set(REVERE_EXEC "${CMAKE_INSTALL_PREFIX}/${REVERE_INSTALL_BINDIR}/revere")
        configure_file(${CMAKE_CURRENT_SOURCE_DIR}/revere.desktop.in
            ${CMAKE_CURRENT_BINARY_DIR}/revere.desktop @ONLY)
        install(FILES ${CMAKE_CURRENT_BINARY_DIR}/revere.desktop
            DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/applications)
        install(FILES ${CMAKE_CURRENT_SOURCE_DIR}/R.png
            DESTINATION ${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/256x256/apps
            RENAME revere.png)
    endif()
endif()

# macOS app bundle configuration
if(${CMAKE_SYSTEM_NAME} MATCHES "Darwin")
    set_target_properties(revere PROPERTIES
        MACOSX_BUNDLE_GUI_IDENTIFIER "com.revere.app"
        MACOSX_BUNDLE_BUNDLE_NAME "Revere"
        MACOSX_BUNDLE_BUNDLE_VERSION "${REVERE_VERSION_STRING}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${REVERE_VERSION_STRING}"
        MACOSX_BUNDLE_INFO_STRING "Revere Surveillance System"
    )

    # App icon, generated with tools/icons/build-icons.sh
    set_target_properties(revere PROPERTIES
        MACOSX_BUNDLE_ICON_FILE "revere.icns"
    )
    set(APP_ICON "${CMAKE_CURRENT_SOURCE_DIR}/revere.icns")
    set_source_files_properties(${APP_ICON} PROPERTIES
        MACOSX_PACKAGE_LOCATION "Resources")
    target_sources(revere PRIVATE ${APP_ICON})

    # Copy shared libraries into the app bundle so it can find them at runtime
    # r_crypto: nothing in revere links it yet, but system plugins do.
    set(REVERE_LIBS r_utils r_ui_utils r_av r_pipeline r_storage r_motion r_onvif r_http r_db r_fakey r_disco r_cameras r_vss r_crypto)
    foreach(LIB ${REVERE_LIBS})
        add_custom_command(TARGET revere POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_BUNDLE_DIR:revere>/Contents/lib
            COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:${LIB}> $<TARGET_BUNDLE_DIR:revere>/Contents/lib/
        )
    endforeach()
    # revere doesn't link r_crypto, so nothing else makes sure it's built first.
    add_dependencies(revere r_crypto)

    # Also copy SDL2 and nanots
    add_custom_command(TARGET revere POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:SDL2> $<TARGET_BUNDLE_DIR:revere>/Contents/lib/
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:nanots> $<TARGET_BUNDLE_DIR:revere>/Contents/lib/
    )

    # Copy tray icon into the app bundle
    add_custom_command(TARGET revere POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/R.png $<TARGET_BUNDLE_DIR:revere>/Contents/MacOS/R.png
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_CURRENT_SOURCE_DIR}/R-menubar.png $<TARGET_BUNDLE_DIR:revere>/Contents/MacOS/R-menubar.png
    )

    # Copy web UI bundle next to the binary (r_ws.cpp looks for ui.rbt in CWD,
    # which is set to the binary's directory at startup).
    add_dependencies(revere r_vss_webui)
    add_custom_command(TARGET revere POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_BINARY_DIR}/libs/r_vss/ui.rbt $<TARGET_BUNDLE_DIR:revere>/Contents/MacOS/ui.rbt
    )

    # Copy system plugins into the app bundle (if they were built)
    if(EXISTS "${CMAKE_BINARY_DIR}/system_plugins")
        add_custom_command(TARGET revere POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_BUNDLE_DIR:revere>/Contents/MacOS/system_plugins
            COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_BINARY_DIR}/system_plugins $<TARGET_BUNDLE_DIR:revere>/Contents/MacOS/system_plugins
        )
    endif()

    # Copy motion plugins and model files into the app bundle
    add_custom_command(TARGET revere POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_BUNDLE_DIR:revere>/Contents/MacOS/motion_plugins
        COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_BINARY_DIR}/motion_plugins $<TARGET_BUNDLE_DIR:revere>/Contents/MacOS/motion_plugins
    )
    if(NOT REVERE_BUILD_TEST_PLUGIN)
        # copy_directory only adds: drop a copy an earlier build put in the bundle.
        add_custom_command(TARGET revere POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E remove -f $<TARGET_BUNDLE_DIR:revere>/Contents/MacOS/motion_plugins/test_plugin.dylib
        )
    endif()
    # copy_directory only adds: drop a detector plugin and model an earlier
    # build put in the bundle and this one doesn't build (yolov8, removed; or
    # yolox without NCNN).
    foreach(_detector yolox yolov8)
        if(NOT (NCNN_AVAILABLE AND _detector STREQUAL "yolox"))
            if(_detector STREQUAL "yolox")
                set(_detector_models yolox)
            else()
                set(_detector_models yolov8_person)
            endif()
            add_custom_command(TARGET revere POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E remove -f $<TARGET_BUNDLE_DIR:revere>/Contents/MacOS/motion_plugins/${_detector}_motion_plugin.dylib
                COMMAND ${CMAKE_COMMAND} -E rm -rf $<TARGET_BUNDLE_DIR:revere>/Contents/MacOS/models/${_detector_models}
            )
        endif()
    endforeach()
    if(NCNN_AVAILABLE)
        add_custom_command(TARGET revere POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_BUNDLE_DIR:revere>/Contents/MacOS/models/yolox
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/libs/r_vss/motion_plugins/yolox_motion_plugin/model/yolox_s.param $<TARGET_BUNDLE_DIR:revere>/Contents/MacOS/models/yolox/
            COMMAND ${CMAKE_COMMAND} -E copy_if_different ${CMAKE_SOURCE_DIR}/libs/r_vss/motion_plugins/yolox_motion_plugin/model/yolox_s.bin $<TARGET_BUNDLE_DIR:revere>/Contents/MacOS/models/yolox/
        )
    endif()
endif()

add_subdirectory(ut)
