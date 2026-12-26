cmake_minimum_required(VERSION 3.14)
project(r_utils)

include(FetchContent)

# Fetch mbedtls 3.6.8 from official repository, pinned by commit (a tag can be moved).
# include/mbedtls/mbedtls_config.h is that release's own file, unchanged: copy it again
# when moving this. Our settings are in include/mbedtls/user_config.h.
# The version is in the name so that it gets a folder of its own under _deps. A build folder
# that has 3.6.3 can't be updated in place: its `framework` folder is a submodule from here on,
# and what a build leaves in it stops the submodule from being fetched.
FetchContent_Declare(
    mbedtls_3_6_8
    GIT_REPOSITORY https://github.com/Mbed-TLS/mbedtls.git
    GIT_TAG 82e69999f91126589a28b70dd75b69fbcabe2711 # v3.6.8
)

# Configure mbedtls to build static libraries only
set(ENABLE_PROGRAMS OFF CACHE BOOL "Disable mbedtls programs")
set(ENABLE_TESTING OFF CACHE BOOL "Disable mbedtls tests")
set(MBEDTLS_FATAL_WARNINGS OFF CACHE BOOL "Disable fatal warnings")
set(USE_STATIC_MBEDTLS_LIBRARY ON CACHE BOOL "Build static mbedtls libraries")
set(USE_SHARED_MBEDTLS_LIBRARY OFF CACHE BOOL "Disable shared mbedtls libraries")

# Point mbedtls to our custom configuration files
set(MBEDTLS_CONFIG_FILE "${CMAKE_CURRENT_SOURCE_DIR}/include/mbedtls/mbedtls_config.h" CACHE STRING "Custom mbedtls config")
set(MBEDTLS_USER_CONFIG_FILE "${CMAKE_CURRENT_SOURCE_DIR}/include/mbedtls/user_config.h" CACHE STRING "Custom user config")

# GCC 15+ no longer zero-fills the non-first members of a union initialized
# with {0}, leaving mbedtls 3.6.x PSA operation structs with garbage in
# ctx.hmac.hash.id — every TLS 1.3 handshake then fails at the Finished
# message with MBEDTLS_ERR_SSL_INTERNAL_ERROR (PSA_ERROR_BAD_STATE).
include(CheckCCompilerFlag)
check_c_compiler_flag("-fzero-init-padding-bits=unions" C_HAS_ZERO_INIT_PADDING_BITS)
if(C_HAS_ZERO_INIT_PADDING_BITS)
    add_compile_options($<$<COMPILE_LANGUAGE:C>:-fzero-init-padding-bits=unions>)
endif()

# Windows builds mbedtls with MBEDTLS_THREADING_ALT (see include/mbedtls/
# user_config.h); mbedtls/threading.h then does #include "threading_alt.h",
# which lives next to our config. Directory-scoped so the mbedtls targets
# created by FetchContent_MakeAvailable below pick it up.
if(WIN32)
    include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include/mbedtls)
endif()

FetchContent_MakeAvailable(mbedtls_3_6_8)

# Every consumer of the mbedtls headers (not just r_utils: libdatachannel in
# revere_cloud includes them too) must find threading_alt.h, so attach the
# directory to the mbedtls targets themselves and let it propagate.
if(WIN32)
    foreach(_mbed_target mbedcrypto mbedx509 mbedtls)
        target_include_directories(${_mbed_target} PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/mbedtls>)
    endforeach()
    # The Windows mutex installer lives inside mbedcrypto itself, so every DLL
    # that links a copy of mbedTLS also gets it (see threading_alt.h).
    target_sources(mbedcrypto PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/mbedtls_threading/r_mbedtls_threading.cpp)
endif()

file(GLOB R_UTILS_HEADERS
    ${CMAKE_CURRENT_SOURCE_DIR}/include/r_utils/*.h
)

file(GLOB R_UTILS_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/source/*.cpp
)

add_library(
    r_utils SHARED
    ${R_UTILS_HEADERS}
    ${R_UTILS_SOURCES}
)

target_include_directories(
    r_utils PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${mbedtls_3_6_8_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

# Consumers of r_utils headers reach mbedtls/threading.h transitively and need
# threading_alt.h too (Windows only, see above).
if(WIN32)
    target_include_directories(
        r_utils PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include/mbedtls>
        $<INSTALL_INTERFACE:include/mbedtls>
    )
endif()

target_link_libraries(
    r_utils PUBLIC
    uuid::uuid
    platform::platform
    mbedcrypto
    mbedx509
    mbedtls
)

if(WIN32)
    # Windows-specific libraries for r_secure_store (DPAPI and SHGetFolderPath)
    target_link_libraries(r_utils PUBLIC crypt32 shell32 ole32)
    # r_ssl_socket asks CertGetCertificateChain to stop waiting on the network after a while
    # (CERT_CHAIN_PARA::dwUrlRetrievalTimeout), a field wincrypt.h only declares with this defined.
    set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/source/r_ssl_socket.cpp
        PROPERTIES COMPILE_DEFINITIONS CERT_CHAIN_PARA_HAS_EXTRA_FIELDS)
elseif(APPLE)
    # macOS-specific frameworks for r_startup (Login Items)
    find_package(Threads REQUIRED)
    target_link_libraries(r_utils PUBLIC dl Threads::Threads "-framework CoreFoundation" "-framework CoreServices")
else()
    find_package(Threads REQUIRED)
    target_link_libraries(r_utils PUBLIC dl Threads::Threads)
endif()

# Keeping the computer awake (r_power_*.cpp): IOKit power assertions on macOS,
# power requests on Windows, logind and desktop inhibitors over GDBus on Linux.
if(CMAKE_SYSTEM_NAME MATCHES "Darwin")
    target_link_libraries(r_utils PRIVATE "-framework IOKit")
elseif(CMAKE_SYSTEM_NAME MATCHES "Windows")
    target_link_libraries(r_utils PRIVATE powrprof)
elseif(CMAKE_SYSTEM_NAME MATCHES "Linux")
    find_package(PkgConfig REQUIRED)
    pkg_search_module(GIO REQUIRED gio-2.0)
    pkg_search_module(GIO_UNIX REQUIRED gio-unix-2.0)
    target_include_directories(r_utils PRIVATE ${GIO_INCLUDE_DIRS} ${GIO_UNIX_INCLUDE_DIRS})
    target_link_directories(r_utils PRIVATE ${GIO_LIBRARY_DIRS})
    target_link_libraries(r_utils PRIVATE ${GIO_LIBRARIES})
endif()

# Install the shared library (skip on macOS - bundled into .app)
if(NOT ${CMAKE_SYSTEM_NAME} MATCHES "Darwin")
    install(TARGETS r_utils
        RUNTIME DESTINATION ${REVERE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${REVERE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${REVERE_INSTALL_LIBDIR}
    )
endif()

add_subdirectory(ut)
