
include(FindPkgConfig REQUIRED)

# ---- Platform target (to abstract away OS-specific system libs) ----
if(NOT TARGET platform::platform)
    add_library(platform::platform INTERFACE IMPORTED GLOBAL)

    if(WIN32)
        target_link_libraries(platform::platform INTERFACE
            ws2_32
            iphlpapi
            crypt32
            bcrypt
            rpcrt4
            DbgHelp
        )
    elseif(UNIX)
        find_package(Threads REQUIRED)
        target_link_libraries(platform::platform INTERFACE
            Threads::Threads
            ${CMAKE_DL_LIBS}
        )
    endif()
endif()

# ---- OpenCV ----
if(NOT TARGET opencv::opencv)
    # Check for explicit path first (works on all platforms)
    if(DEFINED ENV{OPENCV_TOP_DIR})
        set(OPENCV_ROOT "$ENV{OPENCV_TOP_DIR}")
        message(STATUS "Using OpenCV from OPENCV_TOP_DIR: ${OPENCV_ROOT}")

        add_library(opencv::opencv INTERFACE IMPORTED GLOBAL)
        target_compile_definitions(opencv::opencv INTERFACE OPENCV_STATIC)

        # Detect OpenCV4 include path layout (include/opencv4 vs include)
        if(EXISTS "${OPENCV_ROOT}/include/opencv4")
            set(OPENCV_INCLUDE_DIR "${OPENCV_ROOT}/include/opencv4")
        else()
            set(OPENCV_INCLUDE_DIR "${OPENCV_ROOT}/include")
        endif()
        target_include_directories(opencv::opencv INTERFACE "${OPENCV_INCLUDE_DIR}")

        if(CMAKE_SYSTEM_NAME MATCHES "Windows")
            # Windows: Check for vc17 first, fall back to vc16
            if(EXISTS "${OPENCV_ROOT}/x64/vc17/lib")
                set(OPENCV_LIB_DIR "${OPENCV_ROOT}/x64/vc17/lib")
            elseif(EXISTS "${OPENCV_ROOT}/x64/vc16/lib")
                set(OPENCV_LIB_DIR "${OPENCV_ROOT}/x64/vc16/lib")
            else()
                message(FATAL_ERROR "Could not find OpenCV lib directory at ${OPENCV_ROOT}/x64/vc17/lib or ${OPENCV_ROOT}/x64/vc16/lib")
            endif()

            target_link_directories(opencv::opencv INTERFACE
                $<$<CONFIG:Debug>:${OPENCV_LIB_DIR}>
                $<$<CONFIG:Release>:${OPENCV_LIB_DIR}>
                $<$<CONFIG:RelWithDebInfo>:${OPENCV_LIB_DIR}>
                $<$<CONFIG:MinSizeRel>:${OPENCV_LIB_DIR}>
            )

            # Check if opencv_world exists (monolithic build) or individual modules
            if(EXISTS "${OPENCV_LIB_DIR}/opencv_world4120.lib")
                message(STATUS "Using OpenCV world (monolithic) library")
                target_link_libraries(opencv::opencv INTERFACE
                    $<$<CONFIG:Debug>:opencv_world4120d.lib>
                    $<$<CONFIG:Release>:opencv_world4120.lib>
                    $<$<CONFIG:RelWithDebInfo>:opencv_world4120.lib>
                    $<$<CONFIG:MinSizeRel>:opencv_world4120.lib>
                )
            else()
                message(STATUS "Using OpenCV individual module libraries")
                # NOTE: opencv_dnn is intentionally NOT linked. We do inference
                # via NCNN, not cv::dnn. opencv_dnn drags in libprotobuf, which
                # (when a separately-built plugin pulls a 2nd protobuf) caused a
                # descriptor double-registration crash. Dropping it removes that
                # whole class of bug and shrinks the package.
                set(OPENCV_MODULES
                    opencv_calib3d opencv_core
                    opencv_features2d opencv_flann opencv_imgcodecs opencv_imgproc
                    opencv_video
                )
                foreach(module ${OPENCV_MODULES})
                    target_link_libraries(opencv::opencv INTERFACE
                        $<$<CONFIG:Debug>:${module}4120d.lib>
                        $<$<CONFIG:Release>:${module}4120.lib>
                        $<$<CONFIG:RelWithDebInfo>:${module}4120.lib>
                        $<$<CONFIG:MinSizeRel>:${module}4120.lib>
                    )
                endforeach()
            endif()

            target_link_libraries(opencv::opencv INTERFACE vfw32.lib comctl32.lib)
        else()
            # Linux/macOS with explicit path
            # Check for lib64 first (Flatpak), then lib
            if(EXISTS "${OPENCV_ROOT}/lib64")
                set(OPENCV_LIB_DIR "${OPENCV_ROOT}/lib64")
            else()
                set(OPENCV_LIB_DIR "${OPENCV_ROOT}/lib")
            endif()
            target_link_directories(opencv::opencv INTERFACE "${OPENCV_LIB_DIR}")
            # Try to find what libraries exist
            file(GLOB OPENCV_LIBS "${OPENCV_LIB_DIR}/libopencv_*.so" "${OPENCV_LIB_DIR}/libopencv_*.dylib" "${OPENCV_LIB_DIR}/libopencv_*.a")
            if(OPENCV_LIBS)
                foreach(lib ${OPENCV_LIBS})
                    get_filename_component(lib_name ${lib} NAME_WE)
                    string(REGEX REPLACE "^lib" "" lib_name ${lib_name})
                    # Skip opencv_dnn: unused (we use NCNN) and it pulls protobuf,
                    # which caused a duplicate-protobuf crash when a separately
                    # built plugin loaded a second copy.
                    if(lib_name MATCHES "opencv_dnn")
                        continue()
                    endif()
                    target_link_libraries(opencv::opencv INTERFACE ${lib_name})
                endforeach()
            else()
                # Fallback to common module names
                target_link_libraries(opencv::opencv INTERFACE
                    opencv_core opencv_imgproc opencv_imgcodecs opencv_video
                )
            endif()
        endif()

    elseif(CMAKE_SYSTEM_NAME MATCHES "Linux|Darwin")
        # Fallback to system packages via pkg-config. OpenCV 5 renamed the
        # pkg-config module (opencv4.pc -> opencv5.pc), so search both:
        # Homebrew's `opencv` is now 5.x, as is Arch's system package.
        pkg_search_module(OPENCV opencv4 opencv5)

        if(OPENCV_FOUND)
            add_library(opencv::opencv INTERFACE IMPORTED GLOBAL)
            target_include_directories(opencv::opencv INTERFACE ${OPENCV_INCLUDE_DIRS})
            target_link_directories(opencv::opencv INTERFACE ${OPENCV_LIBRARY_DIRS})
            # Drop opencv_dnn from the pkg-config link list: unused (we use NCNN)
            # and it pulls libprotobuf, whose duplicate-load (from a separately
            # built plugin) crashed the app. This is the path macOS/brew uses.
            # Also videoio, highgui and viz: unused, and videoio links the
            # system's FFmpeg (Homebrew's and the distros' are GPL builds, with
            # x264/x265), which the closed plugins mustn't share a process with.
            set(OPENCV_LINK_LIBS "")
            foreach(_l ${OPENCV_LIBRARIES})
                if(_l MATCHES "opencv_(dnn|videoio|highgui|viz)")
                    continue()
                endif()
                list(APPEND OPENCV_LINK_LIBS ${_l})
            endforeach()
            target_link_libraries(opencv::opencv INTERFACE ${OPENCV_LINK_LIBS})
            # The .pc lists every module (and OpenCV 5 renamed some), so also
            # have the linker drop any OpenCV library nothing uses, rather than
            # leave it to be loaded and bundled with its dependencies.
            if(APPLE)
                target_link_options(opencv::opencv INTERFACE "LINKER:-dead_strip_dylibs")
            else()
                target_link_options(opencv::opencv INTERFACE "LINKER:--as-needed")
            endif()
            message(STATUS "Using system OpenCV via pkg-config (dnn, videoio, highgui, viz excluded)")
        else()
            message(WARNING "OpenCV not found - motion detection features will be limited")
            add_library(opencv::opencv INTERFACE IMPORTED GLOBAL)
        endif()

    else()
        message(FATAL_ERROR "OPENCV_TOP_DIR must be set on Windows.")
    endif()
endif()

# ---- GStreamer ----
if(NOT TARGET gstreamer::gstreamer)
    # Check for explicit path first (works on all platforms)
    if(DEFINED ENV{GST_TOP_DIR})
        set(GST_ROOT "$ENV{GST_TOP_DIR}")
        message(STATUS "Using GStreamer from GST_TOP_DIR: ${GST_ROOT}")

        add_library(gstreamer::gstreamer INTERFACE IMPORTED GLOBAL)

        if(CMAKE_SYSTEM_NAME MATCHES "Windows")
            target_include_directories(gstreamer::gstreamer INTERFACE
                "${GST_ROOT}/include/gstreamer-1.0"
                "${GST_ROOT}/include/glib-2.0"
                "${GST_ROOT}/lib/glib-2.0/include"
            )
            target_link_directories(gstreamer::gstreamer INTERFACE "${GST_ROOT}/lib")
            target_link_libraries(gstreamer::gstreamer INTERFACE
                gstreamer-1.0.lib gstbase-1.0.lib gstapp-1.0.lib gstvideo-1.0.lib
                gstpbutils-1.0.lib gstrtsp-1.0.lib gstrtspserver-1.0.lib
                gstcodecparsers-1.0.lib gstsdp-1.0.lib glib-2.0.lib gobject-2.0.lib
            )
        else()
            # Linux/macOS with explicit path - use system glib
            pkg_search_module(GLIB REQUIRED glib-2.0)
            pkg_search_module(GOBJECT REQUIRED gobject-2.0)

            # Detect multiarch lib path (Debian/Ubuntu use lib/x86_64-linux-gnu/)
            if(EXISTS "${GST_ROOT}/lib/x86_64-linux-gnu")
                set(GST_LIB_DIR "${GST_ROOT}/lib/x86_64-linux-gnu")
            else()
                set(GST_LIB_DIR "${GST_ROOT}/lib")
            endif()

            target_include_directories(gstreamer::gstreamer INTERFACE
                "${GST_ROOT}/include/gstreamer-1.0"
                ${GLIB_INCLUDE_DIRS}
                ${GOBJECT_INCLUDE_DIRS}
            )
            target_link_directories(gstreamer::gstreamer INTERFACE
                "${GST_LIB_DIR}"
                ${GLIB_LIBRARY_DIRS}
                ${GOBJECT_LIBRARY_DIRS}
            )
            target_link_libraries(gstreamer::gstreamer INTERFACE
                gstreamer-1.0 gstbase-1.0 gstapp-1.0 gstvideo-1.0
                gstpbutils-1.0 gstrtsp-1.0 gstrtspserver-1.0
                gstcodecparsers-1.0 gstsdp-1.0
                ${GLIB_LIBRARIES} ${GOBJECT_LIBRARIES}
            )
        endif()

    elseif(CMAKE_SYSTEM_NAME MATCHES "Linux|Darwin")
        # Fallback to system packages via pkg-config
        pkg_search_module(GST         REQUIRED gstreamer-1.0)
        pkg_search_module(GST_BASE    REQUIRED gstreamer-base-1.0)
        pkg_search_module(GST_APP     REQUIRED gstreamer-app-1.0)
        pkg_search_module(GST_VIDEO   REQUIRED gstreamer-video-1.0)
        pkg_search_module(GST_PBUTILS REQUIRED gstreamer-pbutils-1.0)
        pkg_search_module(GST_RTSP    REQUIRED gstreamer-rtsp-1.0)
        pkg_search_module(GST_CODECPARSERS REQUIRED gstreamer-codecparsers-1.0)

        # gst-rtsp-server might be in /app for Flatpak builds or CRAFT_STAGE for Snap builds
        pkg_search_module(GST_RTSP_SERVER gstreamer-rtsp-server-1.0)
        if(NOT GST_RTSP_SERVER_FOUND AND DEFINED ENV{FLATPAK_ID})
            # Flatpak: manually configure gst-rtsp-server from /app
            # Check both lib64 and lib since meson may use either
            if(EXISTS "/app/lib64/libgstrtspserver-1.0.so")
                set(GST_RTSP_SERVER_FOUND TRUE)
                set(GST_RTSP_SERVER_INCLUDE_DIRS "/app/include/gstreamer-1.0")
                set(GST_RTSP_SERVER_LIBRARY_DIRS "/app/lib64")
                set(GST_RTSP_SERVER_LIBRARIES "gstrtspserver-1.0")
                message(STATUS "Found gst-rtsp-server in Flatpak /app/lib64 prefix")
            elseif(EXISTS "/app/lib/libgstrtspserver-1.0.so")
                set(GST_RTSP_SERVER_FOUND TRUE)
                set(GST_RTSP_SERVER_INCLUDE_DIRS "/app/include/gstreamer-1.0")
                set(GST_RTSP_SERVER_LIBRARY_DIRS "/app/lib")
                set(GST_RTSP_SERVER_LIBRARIES "gstrtspserver-1.0")
                message(STATUS "Found gst-rtsp-server in Flatpak /app/lib prefix")
            else()
                message(FATAL_ERROR "gstreamer-rtsp-server-1.0 not found in Flatpak /app")
            endif()
        elseif(NOT GST_RTSP_SERVER_FOUND AND DEFINED ENV{CRAFT_STAGE})
            # Snap: manually configure gst-rtsp-server from CRAFT_STAGE
            set(SNAP_STAGE "$ENV{CRAFT_STAGE}")
            if(EXISTS "${SNAP_STAGE}/usr/lib/x86_64-linux-gnu/libgstrtspserver-1.0.so")
                set(GST_RTSP_SERVER_FOUND TRUE)
                set(GST_RTSP_SERVER_INCLUDE_DIRS "${SNAP_STAGE}/usr/include/gstreamer-1.0")
                set(GST_RTSP_SERVER_LIBRARY_DIRS "${SNAP_STAGE}/usr/lib/x86_64-linux-gnu")
                set(GST_RTSP_SERVER_LIBRARIES "gstrtspserver-1.0")
                message(STATUS "Found gst-rtsp-server in Snap stage prefix")
            elseif(EXISTS "${SNAP_STAGE}/usr/lib/libgstrtspserver-1.0.so")
                set(GST_RTSP_SERVER_FOUND TRUE)
                set(GST_RTSP_SERVER_INCLUDE_DIRS "${SNAP_STAGE}/usr/include/gstreamer-1.0")
                set(GST_RTSP_SERVER_LIBRARY_DIRS "${SNAP_STAGE}/usr/lib")
                set(GST_RTSP_SERVER_LIBRARIES "gstrtspserver-1.0")
                message(STATUS "Found gst-rtsp-server in Snap stage prefix")
            else()
                message(FATAL_ERROR "gstreamer-rtsp-server-1.0 not found in Snap stage")
            endif()
        elseif(NOT GST_RTSP_SERVER_FOUND)
            message(FATAL_ERROR "gstreamer-rtsp-server-1.0 not found")
        endif()

        add_library(gstreamer::gstreamer INTERFACE IMPORTED GLOBAL)

        target_include_directories(gstreamer::gstreamer INTERFACE
            ${GST_INCLUDE_DIRS} ${GST_BASE_INCLUDE_DIRS} ${GST_APP_INCLUDE_DIRS}
            ${GST_VIDEO_INCLUDE_DIRS} ${GST_PBUTILS_INCLUDE_DIRS} ${GST_RTSP_INCLUDE_DIRS}
            ${GST_RTSP_SERVER_INCLUDE_DIRS} ${GST_CODECPARSERS_INCLUDE_DIRS}
        )

        target_link_directories(gstreamer::gstreamer INTERFACE
            ${GST_LIBRARY_DIRS} ${GST_BASE_LIBRARY_DIRS} ${GST_APP_LIBRARY_DIRS}
            ${GST_VIDEO_LIBRARY_DIRS} ${GST_PBUTILS_LIBRARY_DIRS} ${GST_RTSP_LIBRARY_DIRS}
            ${GST_RTSP_SERVER_LIBRARY_DIRS}
        )

        target_link_libraries(gstreamer::gstreamer INTERFACE
            ${GST_LIBRARIES} ${GST_BASE_LIBRARIES} ${GST_APP_LIBRARIES}
            ${GST_VIDEO_LIBRARIES} ${GST_PBUTILS_LIBRARIES} ${GST_RTSP_LIBRARIES}
            ${GST_RTSP_SERVER_LIBRARIES} ${GST_CODECPARSERS_LIBRARIES}
        )

        message(STATUS "Using system GStreamer via pkg-config")

    else()
        message(FATAL_ERROR "GST_TOP_DIR must be set on Windows.")
    endif()
endif()

# ---- libsrt (optional) ----
# With it, an SRT live view is sent through libsrt directly and its link statistics (retransmits, round trip time,
# send buffer, dropped packets) can be read (r_av's r_srt_output). Without it the build is as before: FFmpeg's own srt
# protocol, and no statistics. macOS and Linux: pkg-config finds the system libsrt (the one the system FFmpeg is built
# with). Windows: set SRT_TOP_DIR to a libsrt install (include/srt/srt.h, lib/srt.lib; vcpkg's `srt` port has both).
if(NOT TARGET srt::srt)
    if(DEFINED ENV{SRT_TOP_DIR})
        set(SRT_ROOT "$ENV{SRT_TOP_DIR}")
        if(CMAKE_SYSTEM_NAME MATCHES "Windows")
            set(SRT_LIBRARY "${SRT_ROOT}/lib/srt.lib")
        else()
            set(SRT_LIBRARY "${SRT_ROOT}/lib/libsrt${CMAKE_SHARED_LIBRARY_SUFFIX}")
        endif()
        if(EXISTS "${SRT_ROOT}/include/srt/srt.h" AND EXISTS "${SRT_LIBRARY}")
            add_library(srt::srt INTERFACE IMPORTED GLOBAL)
            target_include_directories(srt::srt INTERFACE "${SRT_ROOT}/include")
            target_link_libraries(srt::srt INTERFACE "${SRT_LIBRARY}")
            message(STATUS "Using libsrt from SRT_TOP_DIR: ${SRT_ROOT}")
        else()
            message(STATUS "SRT_TOP_DIR has no include/srt/srt.h and ${SRT_LIBRARY}: building without libsrt (no SRT link statistics)")
        endif()
    elseif(CMAKE_SYSTEM_NAME MATCHES "Linux|Darwin")
        pkg_search_module(SRT QUIET srt)
        if(SRT_FOUND)
            add_library(srt::srt INTERFACE IMPORTED GLOBAL)
            target_include_directories(srt::srt INTERFACE ${SRT_INCLUDE_DIRS})
            target_link_directories(srt::srt INTERFACE ${SRT_LIBRARY_DIRS})
            target_link_libraries(srt::srt INTERFACE ${SRT_LIBRARIES})
            message(STATUS "Using system libsrt via pkg-config")
        else()
            message(STATUS "libsrt not found: building without it (no SRT link statistics)")
        endif()
    else()
        message(STATUS "SRT_TOP_DIR not set: building without libsrt (no SRT link statistics)")
    endif()
endif()

# ---- FFmpeg ----
if(NOT TARGET ffmpeg::ffmpeg)
    # Check for explicit path first (works on all platforms)
    if(DEFINED ENV{FFMPEG_TOP_DIR})
        set(FFMPEG_ROOT "$ENV{FFMPEG_TOP_DIR}")
        message(STATUS "Using FFmpeg from FFMPEG_TOP_DIR: ${FFMPEG_ROOT}")

        add_library(ffmpeg::ffmpeg INTERFACE IMPORTED GLOBAL)
        target_include_directories(ffmpeg::ffmpeg INTERFACE "${FFMPEG_ROOT}/include")
        target_link_directories(ffmpeg::ffmpeg INTERFACE "${FFMPEG_ROOT}/lib")

        # The version these headers are, which r_av/r_ffmpeg_compat.h checks against the ones the compiler found. The
        # system can have FFmpeg headers of its own, in a folder searched before this one, and code compiled with
        # another version's writes to the wrong places in FFmpeg's structures.
        set(_avcodec_version_header "${FFMPEG_ROOT}/include/libavcodec/version_major.h")
        if(NOT EXISTS "${_avcodec_version_header}")
            set(_avcodec_version_header "${FFMPEG_ROOT}/include/libavcodec/version.h")   # before FFmpeg 5.1
        endif()
        file(STRINGS "${_avcodec_version_header}" _avcodec_major REGEX "^#define[ \t]+LIBAVCODEC_VERSION_MAJOR[ \t]+[0-9]+")
        string(REGEX MATCH "[0-9]+" _avcodec_major "${_avcodec_major}")
        if(NOT _avcodec_major)
            message(FATAL_ERROR "No libavcodec version found in ${_avcodec_version_header}.")
        endif()
        # Read again when that FFmpeg is replaced by another in the same folder.
        file(TO_CMAKE_PATH "${_avcodec_version_header}" _avcodec_version_header)
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_avcodec_version_header}")
        target_compile_definitions(ffmpeg::ffmpeg INTERFACE R_FFMPEG_AVCODEC_MAJOR=${_avcodec_major})

        if(SNAP_BUILD)
            # In the Snap these headers share a folder with other libraries', and the system's FFmpeg headers are found
            # before it. So a copy goes in a folder of its own, which is searched before every library's.
            foreach(lib avcodec avformat avutil swscale swresample)
                file(COPY "${FFMPEG_ROOT}/include/lib${lib}" DESTINATION "${CMAKE_BINARY_DIR}/ffmpeg-headers")
            endforeach()
            include_directories(BEFORE "${CMAKE_BINARY_DIR}/ffmpeg-headers")
        endif()

        if(CMAKE_SYSTEM_NAME MATCHES "Windows")
            # Link by absolute path: GStreamer's lib dir also contains an
            # avutil.lib (from its bundled FFmpeg), and bare names let the
            # linker resolve against whichever -libpath comes first.
            target_link_libraries(ffmpeg::ffmpeg INTERFACE
                "${FFMPEG_ROOT}/lib/avcodec.lib"
                "${FFMPEG_ROOT}/lib/avformat.lib"
                "${FFMPEG_ROOT}/lib/avutil.lib"
                "${FFMPEG_ROOT}/lib/swscale.lib"
                "${FFMPEG_ROOT}/lib/swresample.lib"
            )
        else()
            # Linux/macOS with explicit path, also by absolute path: OpenCV's and
            # GStreamer's -L (Homebrew's lib dir on macOS) hold the system FFmpeg,
            # a GPL build, which bare names could resolve against.
            foreach(lib avcodec avformat avutil swscale swresample)
                target_link_libraries(ffmpeg::ffmpeg INTERFACE
                    "${FFMPEG_ROOT}/lib/lib${lib}${CMAKE_SHARED_LIBRARY_SUFFIX}")
            endforeach()
        endif()

    elseif(CMAKE_SYSTEM_NAME MATCHES "Linux|Darwin")
        # Fallback to system packages via pkg-config
        pkg_search_module(AVCODEC    REQUIRED libavcodec)
        pkg_search_module(AVFORMAT   REQUIRED libavformat)
        pkg_search_module(AVUTIL     REQUIRED libavutil)
        pkg_search_module(SWSCALE    REQUIRED libswscale)
        pkg_search_module(SWRESAMPLE REQUIRED libswresample)

        add_library(ffmpeg::ffmpeg INTERFACE IMPORTED GLOBAL)

        target_include_directories(ffmpeg::ffmpeg INTERFACE
            ${AVCODEC_INCLUDE_DIRS} ${AVFORMAT_INCLUDE_DIRS}
            ${AVUTIL_INCLUDE_DIRS} ${SWSCALE_INCLUDE_DIRS}
            ${SWRESAMPLE_INCLUDE_DIRS}
        )

        target_link_directories(ffmpeg::ffmpeg INTERFACE
            ${AVCODEC_LIBRARY_DIRS} ${AVFORMAT_LIBRARY_DIRS}
            ${AVUTIL_LIBRARY_DIRS} ${SWSCALE_LIBRARY_DIRS}
            ${SWRESAMPLE_LIBRARY_DIRS}
        )

        target_link_libraries(ffmpeg::ffmpeg INTERFACE
            ${AVCODEC_LIBRARIES} ${AVFORMAT_LIBRARIES}
            ${AVUTIL_LIBRARIES} ${SWSCALE_LIBRARIES}
            ${SWRESAMPLE_LIBRARIES}
        )

        message(STATUS "Using system FFmpeg via pkg-config")

    else()
        message(FATAL_ERROR "FFMPEG_TOP_DIR must be set on Windows.")
    endif()
endif()

# ---- libuuid (Linux only actual dependency) ----
if(NOT TARGET uuid::uuid)
    if(CMAKE_SYSTEM_NAME MATCHES "Linux")
        pkg_search_module(UUID REQUIRED uuid)

        add_library(uuid::uuid INTERFACE IMPORTED GLOBAL)
        target_include_directories(uuid::uuid INTERFACE ${UUID_INCLUDE_DIRS})
        target_link_directories(uuid::uuid INTERFACE ${UUID_LIBRARY_DIRS})
        target_link_libraries(uuid::uuid INTERFACE ${UUID_LIBRARIES})

    elseif(CMAKE_SYSTEM_NAME MATCHES "Darwin|Windows")
        # Create a dummy no-op target for macOS/Windows compatibility
        add_library(uuid::uuid INTERFACE IMPORTED GLOBAL)
        # No includes or libs needed on macOS/Windows — uuid used differently
    endif()
endif()

# ---- NCNN (Optional - for neural network plugins) ----
# NCNN_TOP_DIR from the environment is kept in the cache (or pass
# -DNCNN_TOP_DIR=...): CMake re-configures on its own when HEAD moves (see
# CMakeLists.txt), often in a shell without the variable, and that used to
# drop the yolox plugin from the build without a word. -U NCNN_TOP_DIR
# forgets it.
if(DEFINED ENV{NCNN_TOP_DIR})
    set(NCNN_TOP_DIR "$ENV{NCNN_TOP_DIR}" CACHE PATH "NCNN install prefix, for the AI detection plugins" FORCE)
endif()
set(NCNN_AVAILABLE FALSE)
if(NOT TARGET ncnn::ncnn)
    if(NCNN_TOP_DIR)
        set(NCNN_ROOT "${NCNN_TOP_DIR}")
        set(NCNN_AVAILABLE TRUE)

        add_library(ncnn::ncnn INTERFACE IMPORTED GLOBAL)

        target_include_directories(ncnn::ncnn INTERFACE
            "${NCNN_ROOT}/include/ncnn"
        )

        if(CMAKE_SYSTEM_NAME MATCHES "Linux|Darwin")
            target_link_directories(ncnn::ncnn INTERFACE "${NCNN_ROOT}/lib")
            target_link_libraries(ncnn::ncnn INTERFACE ncnn pthread)
            # Only add gomp on Linux (OpenMP)
            if(CMAKE_SYSTEM_NAME MATCHES "Linux")
                target_link_libraries(ncnn::ncnn INTERFACE gomp)
            endif()
        elseif(CMAKE_SYSTEM_NAME MATCHES "Windows" AND EXISTS "${NCNN_ROOT}/lib/cmake/ncnn/ncnnConfig.cmake")
            # ncnn's own package knows what it was built with: an ncnn built
            # with Vulkan (NCNN_VULKAN) needs glslang, SPIRV, MachineIndependent,
            # GenericCodeGen and OSDependent besides ncnn.lib, and its package
            # brings them (from lib/cmake/glslang). ncnn.lib alone leaves the
            # glslang symbols in gpu.obj unresolved. A CPU-only ncnn needs only
            # Threads, which the package also brings.
            find_package(ncnn CONFIG REQUIRED PATHS "${NCNN_ROOT}/lib/cmake/ncnn" NO_DEFAULT_PATH)
            # RelWithDebInfo and MinSizeRel use the Release libraries: otherwise
            # CMake takes the first imported configuration, Debug, whose libraries
            # are built against the debug C runtime.
            foreach(_ncnn_target ncnn glslang::glslang glslang::SPIRV glslang::MachineIndependent
                    glslang::GenericCodeGen glslang::OSDependent glslang::OGLCompiler
                    glslang::glslang-default-resource-limits)
                if(TARGET ${_ncnn_target})
                    set_target_properties(${_ncnn_target} PROPERTIES
                        MAP_IMPORTED_CONFIG_RELWITHDEBINFO "Release;Debug"
                        MAP_IMPORTED_CONFIG_MINSIZEREL "Release;Debug")
                endif()
            endforeach()
            target_link_libraries(ncnn::ncnn INTERFACE ncnn)
            message(STATUS "NCNN package: ${ncnn_DIR} (Vulkan: ${NCNN_VULKAN})")
        elseif(CMAKE_SYSTEM_NAME MATCHES "Windows")
            # An ncnn install without its CMake package: the libraries by name.
            target_link_directories(ncnn::ncnn INTERFACE
                $<$<CONFIG:Debug>:${NCNN_ROOT}/lib>
                $<$<CONFIG:Release>:${NCNN_ROOT}/lib>
                $<$<CONFIG:RelWithDebInfo>:${NCNN_ROOT}/lib>
                $<$<CONFIG:MinSizeRel>:${NCNN_ROOT}/lib>
            )
            target_link_libraries(ncnn::ncnn INTERFACE
                $<$<CONFIG:Debug>:ncnnd.lib>
                $<$<CONFIG:Release>:ncnn.lib>
                $<$<CONFIG:RelWithDebInfo>:ncnn.lib>
                $<$<CONFIG:MinSizeRel>:ncnn.lib>
            )
        endif()

        message(STATUS "NCNN found at: ${NCNN_ROOT}")

    # Flatpak build: check for NCNN at /app prefix
    elseif(DEFINED ENV{FLATPAK_ID} AND EXISTS "/app/include/ncnn/net.h")
        set(NCNN_ROOT "/app")
        set(NCNN_AVAILABLE TRUE)

        add_library(ncnn::ncnn INTERFACE IMPORTED GLOBAL)
        target_include_directories(ncnn::ncnn INTERFACE "${NCNN_ROOT}/include/ncnn")
        target_link_directories(ncnn::ncnn INTERFACE "${NCNN_ROOT}/lib")
        target_link_libraries(ncnn::ncnn INTERFACE ncnn pthread gomp)

        message(STATUS "NCNN found in Flatpak prefix: ${NCNN_ROOT}")

    # Snap build: check for NCNN at CRAFT_STAGE prefix
    elseif(DEFINED ENV{CRAFT_STAGE} AND EXISTS "$ENV{CRAFT_STAGE}/usr/include/ncnn/net.h")
        set(NCNN_ROOT "$ENV{CRAFT_STAGE}/usr")
        set(NCNN_AVAILABLE TRUE)

        add_library(ncnn::ncnn INTERFACE IMPORTED GLOBAL)
        target_include_directories(ncnn::ncnn INTERFACE "${NCNN_ROOT}/include/ncnn")
        target_link_directories(ncnn::ncnn INTERFACE "${NCNN_ROOT}/lib")
        target_link_libraries(ncnn::ncnn INTERFACE ncnn pthread gomp)

        message(STATUS "NCNN found in Snap stage prefix: ${NCNN_ROOT}")

    else()
        message(STATUS "NCNN_TOP_DIR not set - NCNN plugins will not be built")
    endif()
endif()

# ---- SDL2 ----
if(NOT TARGET SDL2::SDL2)
    # Use FetchContent to build SDL2 as shared library
    # This ensures a single SDL2 instance is shared between exe and DLLs
    include(FetchContent)

    message(STATUS "Using SDL2 via FetchContent (shared library)")

    # Configure SDL2 build options - build as SHARED to avoid duplicate instances
    set(SDL_SHARED ON CACHE BOOL "Build SDL2 as a shared library" FORCE)
    set(SDL_STATIC OFF CACHE BOOL "Build SDL2 as a static library" FORCE)
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "Build SDL2 test library" FORCE)
    set(SDL_TESTS OFF CACHE BOOL "Build SDL2 tests" FORCE)

    FetchContent_Declare(
        SDL2
        GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
        GIT_TAG        release-2.32.2
        GIT_SHALLOW    TRUE
    )

    FetchContent_MakeAvailable(SDL2)

    # Patch SDL2: its Fcitx and IBus input-method code reads the window's display
    # without checking there is one. When the last monitor goes away (unplugged,
    # powered off, a KVM switched) SDL_GetDisplayForWindow returns NULL and the
    # app segfaults in SDL_Fcitx_UpdateTextRect. Not fixed upstream as of 2.32.10.
    # With no display the window position is used as it is.
    foreach(_sdl_ime_file SDL_fcitx.c SDL_ibus.c)
        set(_sdl_ime_path ${sdl2_SOURCE_DIR}/src/core/linux/${_sdl_ime_file})
        if(EXISTS ${_sdl_ime_path})
            file(READ ${_sdl_ime_path} _sdl_ime_content)
            string(REPLACE
                "if (info.subsystem == SDL_SYSWM_X11) {"
                "if (info.subsystem == SDL_SYSWM_X11 && SDL_GetDisplayForWindow(focused_win)) {"
                _sdl_ime_patched "${_sdl_ime_content}")
            if(NOT _sdl_ime_patched STREQUAL _sdl_ime_content)
                file(WRITE ${_sdl_ime_path} "${_sdl_ime_patched}")
            endif()
            string(FIND "${_sdl_ime_patched}" "SDL_SYSWM_X11 && SDL_GetDisplayForWindow(focused_win)" _sdl_ime_found)
            if(_sdl_ime_found EQUAL -1)
                message(WARNING "SDL2 ${_sdl_ime_file}: the no-display patch did not apply; check it against this SDL2 version")
            endif()
        else()
            message(WARNING "SDL2 ${_sdl_ime_file} not found at ${_sdl_ime_path}; the no-display patch was not applied, check it against this SDL2 version")
        endif()
    endforeach()

    # SDL2 creates SDL2::SDL2 target when built as shared
    if(TARGET SDL2 AND NOT TARGET SDL2::SDL2)
        add_library(SDL2::SDL2 ALIAS SDL2)
    endif()

    # Install SDL2 shared library (skip on macOS - bundled into .app)
    if(NOT ${CMAKE_SYSTEM_NAME} MATCHES "Darwin")
        install(TARGETS SDL2
            RUNTIME DESTINATION ${REVERE_INSTALL_LIBDIR}
            LIBRARY DESTINATION ${REVERE_INSTALL_LIBDIR}
            ARCHIVE DESTINATION ${REVERE_INSTALL_LIBDIR}
        )
    endif()
endif()
