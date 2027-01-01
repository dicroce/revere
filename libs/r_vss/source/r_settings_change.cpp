#include "r_vss/r_settings_change.h"
#include <cstddef>
#include <tuple>
#include <utility>

using namespace std;
using namespace r_disco;
using namespace r_utils;

namespace
{

// The fields a recording depends on, or might. Every field of r_camera is named here, in its order: one added to the
// struct doesn't compile until it's named too, and then goes into the list below unless a recording never looks at it.
auto _that_matter(const r_camera& c)
{
    const auto& [id, camera_name, friendly_name, ipv4, xaddrs, manufacturer, model, firmware_version, onvif_port, onvif_protocol,
                 address, rtsp_url, video_codec, video_codec_parameters, video_timebase, audio_codec, audio_codec_parameters,
                 audio_timebase, onvif_profile_token, rtsp_username, rtsp_password, state, record_file_path, n_record_file_blocks,
                 record_file_block_size, do_motion_detection, motion_detection_file_path, do_motion_pruning,
                 min_continuous_recording_hours, motion_tier, motion_tier_verified, rtsp_transport, mac, sub_mode, sub_status,
                 sub_onvif_profile_token, sub_rtsp_url, sub_video_codec, sub_video_codec_parameters, sub_video_timebase,
                 sub_width, sub_height, sub_key_interval_ms, sub_analysis, record_from, stopped, stopped_by, stopped_at_ms,
                 kind, press_source, stream_config_hash] = c;

    // How long recordings are kept: the clean-up reads both afresh.
    (void)do_motion_pruning;
    (void)min_continuous_recording_hours;
    // Noted by revere itself, at any time, and nothing a recording uses.
    (void)motion_tier_verified;
    (void)mac;
    (void)firmware_version;

    // The name is here: the live address is made from it.
    return tie(id, camera_name, friendly_name, ipv4, xaddrs, manufacturer, model, onvif_port, onvif_protocol, address, rtsp_url,
               video_codec, video_codec_parameters, video_timebase, audio_codec, audio_codec_parameters, audio_timebase,
               onvif_profile_token, rtsp_username, rtsp_password, state, record_file_path, n_record_file_blocks,
               record_file_block_size, do_motion_detection, motion_detection_file_path, motion_tier, rtsp_transport, sub_mode,
               sub_status, sub_onvif_profile_token, sub_rtsp_url, sub_video_codec, sub_video_codec_parameters, sub_video_timebase,
               sub_width, sub_height, sub_key_interval_ms, sub_analysis, record_from, stopped, stopped_by, stopped_at_ms, kind,
               press_source, stream_config_hash);
}

template<typename T>
bool _same(const T& a, const T& b)
{
    return a == b;
}

// r_nullable's own == takes null and an empty value (false, 0, "") for the same; here they aren't.
template<typename T>
bool _same(const r_nullable<T>& a, const r_nullable<T>& b)
{
    return a.is_null() == b.is_null() && (a.is_null() || a.value() == b.value());
}

template<typename T, size_t... I>
bool _all_same(const T& a, const T& b, index_sequence<I...>)
{
    return (_same(get<I>(a), get<I>(b)) && ...);
}

}

bool r_vss::restart_for_settings(const r_camera& started_from, const r_camera& saved)
{
    const auto was = _that_matter(started_from);
    const auto now = _that_matter(saved);
    return !_all_same(was, now, make_index_sequence<tuple_size_v<decltype(was)>>());
}
