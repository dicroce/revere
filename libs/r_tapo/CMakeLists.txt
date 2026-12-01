cmake_minimum_required(VERSION 3.14)
project(r_tapo)

# Talking to TP-Link Tapo cameras over their own protocol (port 8800), for those without an ONVIF backchannel. Kept to
# itself: it depends only on r_utils, and r_vss adapts it to its talk.

file(GLOB R_TAPO_HEADERS
    ${CMAKE_CURRENT_SOURCE_DIR}/include/r_tapo/*.h
)

file(GLOB R_TAPO_SOURCES
    ${CMAKE_CURRENT_SOURCE_DIR}/source/*.cpp
)

add_library(
    r_tapo SHARED
    ${R_TAPO_HEADERS}
    ${R_TAPO_SOURCES}
)

target_include_directories(
    r_tapo PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)

target_link_libraries(
    r_tapo PUBLIC
    r_utils
)

# Install the shared library (skip on macOS - bundled into .app)
if(NOT ${CMAKE_SYSTEM_NAME} MATCHES "Darwin")
    install(TARGETS r_tapo
        RUNTIME DESTINATION ${REVERE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${REVERE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${REVERE_INSTALL_LIBDIR}
    )
endif()

add_subdirectory(ut)

# The step-0 probe (log only): what a Tapo camera says, with the login revere keeps for it.
add_executable(tapo_probe tools/tapo_probe.cpp)
target_link_libraries(tapo_probe PRIVATE r_tapo r_disco r_utils)
