cmake_minimum_required(VERSION 3.14)
project(r_tapo_ut)

add_executable(
    r_tapo_ut
    include/test_r_tapo.h
    source/test_r_tapo.cpp
)

target_include_directories(
    r_tapo_ut PUBLIC
    include
    ../include
)

target_link_libraries(
    r_tapo_ut PRIVATE
    experimentum
    r_tapo
    r_utils
    platform::platform
)
