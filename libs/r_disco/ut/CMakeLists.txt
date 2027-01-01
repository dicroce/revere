
add_executable(
    r_disco_ut
    include/test_r_disco.h
    source/test_r_disco.cpp
    include/test_r_substream.h
    source/test_r_substream.cpp
    include/test_r_discovery_health.h
    source/test_r_discovery_health.cpp
    include/test_r_sweep_backoff.h
    source/test_r_sweep_backoff.cpp
    include/test_r_url_login.h
    source/test_r_url_login.cpp
    include/test_r_moved_camera.h
    source/test_r_moved_camera.cpp
    include/test_ut_keys.h
    source/test_ut_keys.cpp
)

target_include_directories(
    r_disco_ut PUBLIC
    include
    ../include
)

target_link_libraries(
    r_disco_ut PRIVATE
    experimentum
    r_disco
    r_pipeline
    r_db
    r_onvif
    r_http
    r_utils
    gstreamer::gstreamer
    platform::platform
)
