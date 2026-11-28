
add_subdirectory(revere)
add_subdirectory(vision)
add_subdirectory(revere_mcp)

set(CPACK_PACKAGE_VENDOR "Tony Di Croce")
set(CPACK_PACKAGE_VERSION_MAJOR 0)
set(CPACK_PACKAGE_VERSION_MINOR 0)
set(CPACK_PACKAGE_VERSION_PATCH 1)
set(CPACK_PACKAGE_NAME "Revere" CACHE STRING "Revere")
SET(CPACK_SET_DESTDIR TRUE)
SET(CPACK_DEBIAN_PACKAGE_MAINTAINER "dicroce@gmail.com")
set(CPACK_PACKAGE_CONTACT "dicroce@gmail.com")
set(CPACK_PACKAGE_VERSION_MAJOR 0)
set(CPACK_PACKAGE_VERSION_MINOR 0)
set(CPACK_PACKAGE_VERSION_PATCH 1)
set(CPACK_DEBIAN_PACKAGE_DEPENDS "")
set(CPACK_VERBATIM_VARIABLES YES)
set(CPACK_PACKAGE_INSTALL_DIRECTORY ${CPACK_PACKAGE_NAME})
SET(CPACK_OUTPUT_FILE_PREFIX ${CMAKE_BINARY_DIR})
set(CPACK_PACKAGING_INSTALL_PREFIX "/usr/local")
set(CPACK_OUTPUT_FILE_PREFIX ".")
#set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE")
#set(CPACK_RESOURCE_FILE_README "${CMAKE_CURRENT_SOURCE_DIR}/README.md")
set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
set(CPACK_COMPONENTS_GROUPING ALL_COMPONENTS_IN_ONE)#ONE_PER_GROUP)
set(CPACK_DEB_COMPONENT_INSTALL YES)
set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
include(GNUInstallDirs)
set(
    CPACK_PACKAGE_DESCRIPTION_SUMMARY "Desktop video surveillance application"
    CACHE STRING "A free, open source, onvif compatible, cross platform video surveillance system designed to run unobtrusively on standard desktop computers."
)

# ---- Windows-specific CPack Settings ----
if(${CMAKE_SYSTEM_NAME} MATCHES "Windows")
    set(CPACK_GENERATOR "NSIS")
    set(CPACK_NSIS_DISPLAY_NAME "${CMAKE_PROJECT_NAME} Dev Package")
    set(CPACK_NSIS_PACKAGE_NAME "${CMAKE_PROJECT_NAME}")
    set(CPACK_NSIS_CONTACT "dicroce@gmail.com")
    set(CPACK_PACKAGE_INSTALL_DIRECTORY "${CMAKE_PROJECT_NAME}")
    set(CPACK_PACKAGE_EXECUTABLES "your_executable" "YourApp")
    set(CPACK_NSIS_MODIFY_PATH ON) # Adds to user PATH

    include(CPack)
endif()

# ---- Linux-specific CPack Settings ----
if(${CMAKE_SYSTEM_NAME} MATCHES "Linux")
    set(CPACK_GENERATOR "DEB")
    set(CPACK_SET_DESTDIR TRUE)
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "dicroce@gmail.com")
    set(CPACK_PACKAGE_CONTACT "dicroce@gmail.com")
    set(CPACK_DEBIAN_PACKAGE_DEPENDS "")
    set(CPACK_VERBATIM_VARIABLES YES)
    set(CPACK_PACKAGE_INSTALL_DIRECTORY ${CPACK_PACKAGE_NAME})
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr/local")
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
    set(CPACK_DEB_COMPONENT_INSTALL YES)
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)

    include(CPack)
    include(GNUInstallDirs)
endif()

# ---- macOS-specific CPack Settings ----
if(${CMAKE_SYSTEM_NAME} MATCHES "Darwin")
    set(CPACK_GENERATOR "DragNDrop")
    set(CPACK_DMG_VOLUME_NAME "${CMAKE_PROJECT_NAME}")
    set(CPACK_DMG_FORMAT "UDBZ")  # Compressed DMG
    set(CPACK_DMG_BACKGROUND_IMAGE "${CMAKE_CURRENT_SOURCE_DIR}/dmg_background.png")
    # Create a nice DMG with Applications folder link
    set(CPACK_DMG_DS_STORE_SETUP_SCRIPT "${CMAKE_CURRENT_SOURCE_DIR}/DMGSetup.scpt")

    # App bundles will be installed at the root of the DMG
    set(CPACK_PACKAGE_INSTALL_DIRECTORY ".")
    set(CPACK_PACKAGING_INSTALL_PREFIX "/")

    include(CPack)
endif()

if(${CMAKE_SYSTEM_NAME} MATCHES "Darwin")
    # Set default install location to /Applications on macOS
    if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
        set(CMAKE_INSTALL_PREFIX "/Applications" CACHE PATH "Install path prefix" FORCE)
    endif()

    # Install as app bundles on macOS
    install(
        TARGETS revere
        BUNDLE DESTINATION .
    )

    install(
        TARGETS vision
        BUNDLE DESTINATION .
    )

    # Third-party licence texts (see licenses/README.md), in each app's Resources.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/licenses/ DESTINATION Revere.app/Contents/Resources/licenses)
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/licenses/ DESTINATION Vision.app/Contents/Resources/licenses)

    # Bundle shared libraries, plugins, and models into each app
    install(CODE "
        # Copy all project dylibs from the build directory into both app bundles
        file(GLOB_RECURSE DYLIBS
            \"${CMAKE_BINARY_DIR}/libs/*/lib*.dylib\"
            \"${CMAKE_BINARY_DIR}/_deps/*/lib*.dylib\"
        )
        foreach(DYLIB \${DYLIBS})
            get_filename_component(DYLIB_NAME \${DYLIB} NAME)
            file(INSTALL \${DYLIB} DESTINATION \"\${CMAKE_INSTALL_PREFIX}/Revere.app/Contents/MacOS\")
            file(INSTALL \${DYLIB} DESTINATION \"\${CMAKE_INSTALL_PREFIX}/Vision.app/Contents/MacOS\")
        endforeach()

        # Copy motion plugins into Revere.app only (Vision doesn't use them)
        if(EXISTS \"${CMAKE_BINARY_DIR}/motion_plugins\")
            file(GLOB PLUGINS \"${CMAKE_BINARY_DIR}/motion_plugins/*\")
            file(MAKE_DIRECTORY \"\${CMAKE_INSTALL_PREFIX}/Revere.app/Contents/MacOS/motion_plugins\")
            foreach(PLUGIN \${PLUGINS})
                file(INSTALL \${PLUGIN} DESTINATION \"\${CMAKE_INSTALL_PREFIX}/Revere.app/Contents/MacOS/motion_plugins\")
            endforeach()
        endif()

        # Copy model files into Revere.app only
        file(GLOB MODEL_DIRS \"${CMAKE_SOURCE_DIR}/libs/r_vss/motion_plugins/*/model\")
        file(MAKE_DIRECTORY \"\${CMAKE_INSTALL_PREFIX}/Revere.app/Contents/MacOS/models\")
        foreach(MODEL_DIR \${MODEL_DIRS})
            get_filename_component(PLUGIN_DIR \${MODEL_DIR} DIRECTORY)
            get_filename_component(PLUGIN_NAME \${PLUGIN_DIR} NAME)
            # Extract plugin name without _plugin suffix for model directory
            string(REPLACE \"_plugin\" \"\" MODEL_NAME \"\${PLUGIN_NAME}\")
            file(INSTALL \${MODEL_DIR}/ DESTINATION \"\${CMAKE_INSTALL_PREFIX}/Revere.app/Contents/MacOS/models/\${MODEL_NAME}\")
        endforeach()

        # Copy system plugins into Revere.app only
        if(EXISTS \"${CMAKE_BINARY_DIR}/system_plugins\")
            file(GLOB SYSTEM_PLUGINS \"${CMAKE_BINARY_DIR}/system_plugins/*\")
            file(MAKE_DIRECTORY \"\${CMAKE_INSTALL_PREFIX}/Revere.app/Contents/MacOS/system_plugins\")
            foreach(PLUGIN \${SYSTEM_PLUGINS})
                file(INSTALL \${PLUGIN} DESTINATION \"\${CMAKE_INSTALL_PREFIX}/Revere.app/Contents/MacOS/system_plugins\")
            endforeach()
        endif()
    ")
else()
    # Regular install for Windows and Linux
    install(
        TARGETS revere
        RUNTIME DESTINATION ${REVERE_INSTALL_BINDIR}
    )

    install(
        TARGETS vision
        RUNTIME DESTINATION ${REVERE_INSTALL_BINDIR}
    )

    # Third-party licence texts (see licenses/README.md), next to the binaries.
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/licenses/ DESTINATION ${REVERE_INSTALL_BINDIR}/licenses)
endif()

# NOTE: desktop-file installation is handled per-app in apps/revere/CMakeLists.txt
# and apps/vision/CMakeLists.txt, which configure_file the .desktop.in templates
# into the build tree and install those. (A previous duplicate rule here tried to
# install non-existent source-tree .desktop files and broke non-packaged installs.)

if(${CMAKE_SYSTEM_NAME} MATCHES "Darwin")
    # Install resources into app bundles on macOS
    install(
        FILES revere/R.png revere/R-menubar.png
        DESTINATION Revere.app/Contents/Resources
    )
    install(
        FILES vision/V.png
        DESTINATION Vision.app/Contents/Resources
    )
else()
    # Regular install for Windows and Linux
    install(
        FILES vision/V.png vision/V.ico revere/R.png revere/R.ico
        DESTINATION revere
    )
endif()

if(${CMAKE_SYSTEM_NAME} MATCHES "Windows")
    file(TO_CMAKE_PATH $ENV{FFMPEG_TOP_DIR} FFMPEG_TOP_DIR)
    file(TO_CMAKE_PATH $ENV{GST_TOP_DIR} GST_TOP_DIR)
    file(TO_CMAKE_PATH $ENV{OPENCV_TOP_DIR} OPENCV_TOP_DIR)
    
    # OpenCV modules that Revere LINKS against (keep in sync with the link list
    # in dependencies.cmake). Only core (non-contrib) modules are needed: motion
    # detection uses cv::BackgroundSubtractorMOG2, which lives in opencv_video,
    # not contrib. We deliberately do NOT link opencv_dnn (we infer via NCNN, and
    # dnn drags in libprotobuf). NOTE: dnn must still be SHIPPED on Windows as a
    # runtime DLL even though we don't link it -- see the opencv_dnn install
    # below for the why.
    set(OPENCV_MODULES
        opencv_calib3d
        opencv_core
        opencv_features2d
        opencv_flann
        opencv_imgcodecs
        opencv_imgproc
        opencv_video
    )
    
    # Install FFmpeg and GStreamer DLLs (these remain the same regardless of build type)
    install(
        FILES
        ${FFMPEG_TOP_DIR}/bin/avcodec-62.dll
        ${FFMPEG_TOP_DIR}/bin/avformat-62.dll
        ${FFMPEG_TOP_DIR}/bin/avutil-60.dll
        ${FFMPEG_TOP_DIR}/bin/swresample-6.dll
        ${FFMPEG_TOP_DIR}/bin/swscale-9.dll

        ${GST_TOP_DIR}/bin/gio-2.0-0.dll
        ${GST_TOP_DIR}/bin/glib-2.0-0.dll
        ${GST_TOP_DIR}/bin/gmodule-2.0-0.dll
        ${GST_TOP_DIR}/bin/gobject-2.0-0.dll
        ${GST_TOP_DIR}/bin/gstapp-1.0-0.dll
        ${GST_TOP_DIR}/bin/gstaudio-1.0-0.dll
        ${GST_TOP_DIR}/bin/gstbase-1.0-0.dll
        ${GST_TOP_DIR}/bin/gstcodecparsers-1.0-0.dll
        ${GST_TOP_DIR}/bin/gstnet-1.0-0.dll
        ${GST_TOP_DIR}/bin/gstpbutils-1.0-0.dll
        ${GST_TOP_DIR}/bin/gstreamer-1.0-0.dll
        ${GST_TOP_DIR}/bin/gstrtp-1.0-0.dll
        ${GST_TOP_DIR}/bin/gstrtsp-1.0-0.dll
        ${GST_TOP_DIR}/bin/gstrtspserver-1.0-0.dll
        ${GST_TOP_DIR}/bin/gstsdp-1.0-0.dll
        ${GST_TOP_DIR}/bin/gsttag-1.0-0.dll
        ${GST_TOP_DIR}/bin/gstvideo-1.0-0.dll
        ${GST_TOP_DIR}/bin/intl-8.dll
        ${GST_TOP_DIR}/bin/ffi-7.dll
        ${GST_TOP_DIR}/bin/z-1.dll
        ${GST_TOP_DIR}/bin/orc-0.4-0.dll
        ${GST_TOP_DIR}/bin/opus-0.dll
        DESTINATION revere
    )
    
    # libsrt (optional, dependencies.cmake): r_av links it when SRT_TOP_DIR is set, so the DLLs in that prefix's bin
    # go to the install tree with it. SRT_TOP_DIR is a prefix of its own (vcpkg: `vcpkg install srt --triplet
    # x64-windows` into a dedicated root), so its bin holds srt.dll and what it imports, nothing else. A build
    # without SRT_TOP_DIR ships none and r_av has no SRT statistics. scripts/windows/build_installers.py then fails
    # the build if a staged binary imports a DLL that isn't staged, so a missing one is caught there.
    if(TARGET srt::srt AND DEFINED ENV{SRT_TOP_DIR})
        file(TO_CMAKE_PATH $ENV{SRT_TOP_DIR} SRT_TOP_DIR)
        file(GLOB SRT_DLLS "${SRT_TOP_DIR}/bin/*.dll")
        install(FILES ${SRT_DLLS} DESTINATION revere)
    endif()

    # Install OpenCV DLLs conditionally based on build configuration
    # Use generator expressions to handle multi-config generators (like Visual Studio)
    foreach(module ${OPENCV_MODULES})
        install(
            FILES
                "$<$<CONFIG:Debug>:${OPENCV_TOP_DIR}/x64/vc17/bin/${module}4120d.dll>"
                "$<$<NOT:$<CONFIG:Debug>>:${OPENCV_TOP_DIR}/x64/vc17/bin/${module}4120.dll>"
            DESTINATION revere
            OPTIONAL
        )
    endforeach()

    # Ship opencv_dnn4120.dll even though Revere never links or calls cv::dnn.
    # The prebuilt Windows OpenCV (revere-deps contrib build) compiles the video
    # module WITH dnn enabled, so opencv_video4120.dll -- which we MUST ship for
    # MOG2 -- has a load-time import of opencv_dnn4120.dll. Without this DLL the
    # app fails to start on a clean machine with:
    #     "The code execution cannot proceed because opencv_dnn4120.dll was not
    #      found."
    # It loads on dev machines only because OPENCV_TOP_DIR\x64\vc17\bin is on PATH.
    # opencv_dnn4120.dll is self-contained here (statically links protobuf; only
    # needs opencv_core + opencv_imgproc, already shipped), so this adds exactly
    # one DLL and no new transitive deps. This is Windows-ONLY: on macOS/Linux the
    # Homebrew/system OpenCV's video module does not reference dnn, which is why
    # this lives inside the Windows block and is absent from those packages.
    install(
        FILES
            "$<$<CONFIG:Debug>:${OPENCV_TOP_DIR}/x64/vc17/bin/opencv_dnn4120d.dll>"
            "$<$<NOT:$<CONFIG:Debug>>:${OPENCV_TOP_DIR}/x64/vc17/bin/opencv_dnn4120.dll>"
        DESTINATION revere
        OPTIONAL
    )

    # Install GStreamer plugins (remains the same)
    install(
        FILES
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstalaw.dll
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstalaw.pdb
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstapp.dll
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstapp.pdb
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstaudioconvert.dll
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstaudioconvert.pdb
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstaudioparsers.dll
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstaudioparsers.pdb
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstaudioresample.dll
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstaudioresample.pdb
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstcoreelements.dll
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstcoreelements.pdb
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstmulaw.dll
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstmulaw.pdb
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstopus.dll
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstopus.pdb
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstrtp.dll
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstrtp.pdb
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstrtpmanager.dll
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstrtpmanager.pdb
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstrtsp.dll
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstrtsp.pdb
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gsttcp.dll
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gsttcp.pdb
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstudp.dll
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstudp.pdb
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstvideoparsersbad.dll
        ${GST_TOP_DIR}/lib/gstreamer-1.0/gstvideoparsersbad.pdb
        DESTINATION revere/gstreamer_plugins
    )

    # Install system plugins if they were built
    install(CODE "
        if(EXISTS \"${CMAKE_BINARY_DIR}/system_plugins\")
            file(GLOB SYSTEM_PLUGINS \"${CMAKE_BINARY_DIR}/system_plugins/*\")
            foreach(PLUGIN \${SYSTEM_PLUGINS})
                file(INSTALL \${PLUGIN} DESTINATION \"\${CMAKE_INSTALL_PREFIX}/revere/system_plugins\")
            endforeach()
        endif()
    ")
endif()

if(${CMAKE_SYSTEM_NAME} MATCHES "Linux")
    # Detect the multiarch library directory (e.g., x86_64-linux-gnu, aarch64-linux-gnu)
    execute_process(
        COMMAND dpkg-architecture -qDEB_HOST_MULTIARCH
        OUTPUT_VARIABLE MULTIARCH_TRIPLET
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
    )

    # Fallback to CMAKE_LIBRARY_ARCHITECTURE if dpkg-architecture is not available
    if(NOT MULTIARCH_TRIPLET)
        set(MULTIARCH_TRIPLET ${CMAKE_LIBRARY_ARCHITECTURE})
    endif()

    # Final fallback to x86_64-linux-gnu if neither method works
    if(NOT MULTIARCH_TRIPLET)
        set(MULTIARCH_TRIPLET "x86_64-linux-gnu")
        message(WARNING "Could not detect multiarch triplet, defaulting to ${MULTIARCH_TRIPLET}")
    else()
        message(STATUS "Detected multiarch triplet: ${MULTIARCH_TRIPLET}")
    endif()

    # Install custom-built shared libraries when using environment variable overrides
    if(DEFINED ENV{FFMPEG_TOP_DIR})
        file(GLOB FFMPEG_LIBS "$ENV{FFMPEG_TOP_DIR}/lib/libav*.so*" "$ENV{FFMPEG_TOP_DIR}/lib/libsw*.so*")
        install(FILES ${FFMPEG_LIBS} DESTINATION revere)
    endif()

    if(DEFINED ENV{GST_TOP_DIR})
        # libopus too, when that prefix has it: the Opus plugin (libgstopus.so) needs libopus.so.0, and the plugins' RUNPATH
        # finds it beside them. A prefix without one leaves it to the system's libopus package (libopus0 on Debian and
        # Ubuntu, opus on Fedora): without it GStreamer loads no opusenc and the Opus restream (HomeKit audio) is off.
        file(GLOB GST_LIBS "$ENV{GST_TOP_DIR}/lib/${MULTIARCH_TRIPLET}/libgst*.so*" "$ENV{GST_TOP_DIR}/lib/${MULTIARCH_TRIPLET}/libglib*.so*" "$ENV{GST_TOP_DIR}/lib/${MULTIARCH_TRIPLET}/libgobject*.so*" "$ENV{GST_TOP_DIR}/lib/${MULTIARCH_TRIPLET}/libopus*.so*")
        install(FILES ${GST_LIBS} DESTINATION revere)
    endif()

    if(DEFINED ENV{OPENCV_TOP_DIR})
        file(GLOB OPENCV_LIBS "$ENV{OPENCV_TOP_DIR}/lib/libopencv*.so*")
        install(FILES ${OPENCV_LIBS} DESTINATION revere)
    endif()

    # Patch RUNPATH on third-party libraries so they can find sibling libs
    # Skip for packaged builds (Flatpak/Snap) - they use standard library paths
    if(NOT PACKAGED_BUILD)
        install(CODE "
            find_program(PATCHELF patchelf)
            if(PATCHELF)
                file(GLOB INSTALLED_LIBS \"\${CMAKE_INSTALL_PREFIX}/revere/lib*.so.*\")
                foreach(LIB \${INSTALLED_LIBS})
                    # Skip symlinks, only patch actual files
                    if(NOT IS_SYMLINK \${LIB})
                        execute_process(
                            COMMAND \${PATCHELF} --set-rpath \"\\\$ORIGIN\" \${LIB}
                            RESULT_VARIABLE PATCH_RESULT
                            ERROR_QUIET
                        )
                    endif()
                endforeach()
                message(STATUS \"Patched RUNPATH on installed libraries\")
            else()
                message(WARNING \"patchelf not found - third-party libraries may not find dependencies at runtime. Install with: sudo apt install patchelf\")
            endif()
        ")
    endif()

    # Use GST_TOP_DIR if defined, otherwise fall back to system path
    if(DEFINED ENV{GST_TOP_DIR})
        # Try multiarch path first, then fall back to simple lib path
        if(EXISTS "$ENV{GST_TOP_DIR}/lib/${MULTIARCH_TRIPLET}/gstreamer-1.0")
            set(GSTREAMER_PLUGIN_DIR "$ENV{GST_TOP_DIR}/lib/${MULTIARCH_TRIPLET}/gstreamer-1.0")
        elseif(EXISTS "$ENV{GST_TOP_DIR}/lib/gstreamer-1.0")
            set(GSTREAMER_PLUGIN_DIR "$ENV{GST_TOP_DIR}/lib/gstreamer-1.0")
        else()
            message(FATAL_ERROR "Could not find GStreamer plugins in GST_TOP_DIR=$ENV{GST_TOP_DIR}. Checked: lib/${MULTIARCH_TRIPLET}/gstreamer-1.0 and lib/gstreamer-1.0")
        endif()
        message(STATUS "Using GStreamer plugins from: ${GSTREAMER_PLUGIN_DIR}")
    else()
        set(GSTREAMER_PLUGIN_DIR "/usr/lib/${MULTIARCH_TRIPLET}/gstreamer-1.0")
        message(STATUS "Using system GStreamer plugins from: ${GSTREAMER_PLUGIN_DIR}")
    endif()

    install(
        FILES
        ${GSTREAMER_PLUGIN_DIR}/libgstalaw.so
        ${GSTREAMER_PLUGIN_DIR}/libgstapp.so
        ${GSTREAMER_PLUGIN_DIR}/libgstaudioconvert.so
        ${GSTREAMER_PLUGIN_DIR}/libgstaudioparsers.so
        ${GSTREAMER_PLUGIN_DIR}/libgstaudioresample.so
        ${GSTREAMER_PLUGIN_DIR}/libgstcoreelements.so
        ${GSTREAMER_PLUGIN_DIR}/libgstmulaw.so
        ${GSTREAMER_PLUGIN_DIR}/libgstopus.so
        ${GSTREAMER_PLUGIN_DIR}/libgstrtp.so
        ${GSTREAMER_PLUGIN_DIR}/libgstrtpmanager.so
        ${GSTREAMER_PLUGIN_DIR}/libgstrtsp.so
        ${GSTREAMER_PLUGIN_DIR}/libgsttcp.so
        ${GSTREAMER_PLUGIN_DIR}/libgstudp.so
        ${GSTREAMER_PLUGIN_DIR}/libgstvideoparsersbad.so
        DESTINATION revere/gstreamer_plugins
    )

    # Patch RUNPATH on GStreamer plugins so they find libs in parent directory
    # Skip for packaged builds (Flatpak/Snap) - they use standard library paths
    if(NOT PACKAGED_BUILD)
        install(CODE "
            find_program(PATCHELF patchelf)
            if(PATCHELF)
                file(GLOB GST_PLUGINS \"\${CMAKE_INSTALL_PREFIX}/revere/gstreamer_plugins/*.so\")
                foreach(PLUGIN \${GST_PLUGINS})
                    execute_process(
                        COMMAND \${PATCHELF} --set-rpath \"\\\$ORIGIN/..\" \${PLUGIN}
                        RESULT_VARIABLE PATCH_RESULT
                        ERROR_QUIET
                    )
                endforeach()
                message(STATUS \"Patched RUNPATH on GStreamer plugins\")
            endif()
        ")
    endif()

    # Install system plugins if they were built
    install(CODE "
        if(EXISTS \"${CMAKE_BINARY_DIR}/system_plugins\")
            file(GLOB SYSTEM_PLUGINS \"${CMAKE_BINARY_DIR}/system_plugins/*\")
            foreach(PLUGIN \${SYSTEM_PLUGINS})
                file(INSTALL \${PLUGIN} DESTINATION \"\${CMAKE_INSTALL_PREFIX}/revere/system_plugins\")
            endforeach()
        endif()
    ")
endif()

# macOS: All libraries, plugins, and resources are bundled into the .app bundles
# See the install(CODE ...) section above for macOS app bundle installation
