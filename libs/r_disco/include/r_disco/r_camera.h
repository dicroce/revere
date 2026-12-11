#ifndef r_disco_r_camera_h
#define r_disco_r_camera_h

#include "r_utils/r_nullable.h"
#include <cctype>
#include <string>

namespace r_disco
{

struct r_camera
{
    // r_stream_config sourced fields
    std::string id;
    r_utils::r_nullable<std::string> camera_name;
    r_utils::r_nullable<std::string> friendly_name;
    r_utils::r_nullable<std::string> ipv4;
    r_utils::r_nullable<std::string> xaddrs;
    // ONVIF GetDeviceInformation, for display. Populated when the camera is
    // interrogated; null until then (and on cameras that don't answer it).
    r_utils::r_nullable<std::string> manufacturer;
    r_utils::r_nullable<std::string> model;
    r_utils::r_nullable<std::string> firmware_version;
    // Where the ONVIF device service answers (xaddrs is only its path). Many
    // cameras use 80, but Reolinks use 8000. Null until discovery or setup finds it.
    r_utils::r_nullable<int> onvif_port;
    r_utils::r_nullable<std::string> onvif_protocol;
    r_utils::r_nullable<std::string> address;
    r_utils::r_nullable<std::string> rtsp_url;
    r_utils::r_nullable<std::string> video_codec;
    r_utils::r_nullable<std::string> video_codec_parameters;
    r_utils::r_nullable<int> video_timebase;
    r_utils::r_nullable<std::string> audio_codec;
    r_utils::r_nullable<std::string> audio_codec_parameters;
    r_utils::r_nullable<int> audio_timebase;

    // r_camera specific fields
    r_utils::r_nullable<std::string> onvif_profile_token;
    r_utils::r_nullable<std::string> rtsp_username;
    r_utils::r_nullable<std::string> rtsp_password;
    std::string state;
    r_utils::r_nullable<std::string> record_file_path;
    r_utils::r_nullable<int64_t> n_record_file_blocks;
    r_utils::r_nullable<int64_t> record_file_block_size;
    r_utils::r_nullable<bool> do_motion_detection;
    r_utils::r_nullable<std::string> motion_detection_file_path;
    r_utils::r_nullable<bool> do_motion_pruning;
    r_utils::r_nullable<int> min_continuous_recording_hours;
    // Where motion and object classes come from (see r_vss::r_tier_controller):
    // "auto" (or null) lets Revere choose by verifying the camera's own events;
    // "1", "2" or "3" forces a tier.
    r_utils::r_nullable<std::string> motion_tier;
    // The tier automatic verification last chose (2 or 3), kept across
    // restarts; null when not verified.
    r_utils::r_nullable<int> motion_tier_verified;
    // RTSP transport to the camera: "TCP" (or null, the default) or "UDP".
    // With TCP, a camera that answers but won't stream over it falls back to
    // UDP automatically (see r_vss::r_rtsp_transport); UDP is used as is.
    r_utils::r_nullable<std::string> rtsp_transport;
    // The camera's hardware (MAC) address, "aa:bb:cc:dd:ee:ff", from the
    // network's neighbour table while it answered at its stored address. Used
    // to tell a camera that moved from another device at its new address (see
    // r_camera_move.h). Null until first seen.
    r_utils::r_nullable<std::string> mac;

    // The camera's second, smaller stream, for live view and analysis while
    // the main stream records. sub_mode is "on" or "off" (null reads as off):
    // nothing opens a second stream unless it's "on". sub_status says whether
    // it's usable: "ok", "pending" (not checked yet) or "none:<reason>". The
    // rest describe the stream picked from the camera's ONVIF profiles (see
    // r_onvif::substream_candidates and r_pipeline::check_substream); the credentials are main's.
    r_utils::r_nullable<std::string> sub_mode;
    r_utils::r_nullable<std::string> sub_status;
    r_utils::r_nullable<std::string> sub_onvif_profile_token;
    r_utils::r_nullable<std::string> sub_rtsp_url;
    r_utils::r_nullable<std::string> sub_video_codec;
    r_utils::r_nullable<std::string> sub_video_codec_parameters;
    r_utils::r_nullable<int> sub_video_timebase;
    r_utils::r_nullable<int> sub_width;
    r_utils::r_nullable<int> sub_height;
    r_utils::r_nullable<int> sub_key_interval_ms;
    // Motion is found in the smaller stream's key frames instead of main's (1), which costs the gateway a fraction of
    // the decoding. Off (0, or null) until chosen, and off whenever the camera has no substream in use.
    r_utils::r_nullable<int> sub_analysis;

    // Which stream the camera records from: "main" (or null, the default) or "sub", the substream above, for a camera
    // on a link that cannot carry its main stream. "sub" only takes effect while the substream is usable; otherwise
    // the camera records from main and this stays as the person set it, so it applies again when the substream does.
    r_utils::r_nullable<std::string> record_from;
    // Stopped (POST /stop_camera): kept, with its recordings, and not recorded from until it is started again, across
    // restarts. Only r_devices::set_camera_stopped() changes these in the database: save_camera() keeps what is stored
    // while the camera stays added, so a copy read before a stop can't undo it, and clears them when it is removed.
    bool stopped {false};
    std::string stopped_by;        // who asked (r_vss caller_kind: "person", "agent" or "plugin"; "desktop": the
                                   // recorder's own window); "" when not stopped
    int64_t stopped_at_ms {0};     // when, ms since the epoch; 0 when not stopped

    // What the device is: "camera" or "doorbell", as the person chose it; null until they do (camera_kind()).
    r_utils::r_nullable<std::string> kind;

    // How a doorbell tells revere it was pressed, besides ONVIF (which always counts): "onvif" (nothing more), or
    // "reolink_email" (its email alerts, to revere's mail listener). Null until chosen: onvif (camera_press_source()).
    r_utils::r_nullable<std::string> press_source;

    std::string stream_config_hash;
};

// Whether a camera can talk (an ONVIF backchannel), as found when it was paired (r_talk_manager): kept with the camera,
// so a restart doesn't ask again. probe_key is what it was found for (its stream address, login, model and firmware):
// when that changes, it's asked again. It's made of the login, so it's kept encrypted like the login. A camera that
// didn't answer has none stored.
struct r_camera_talk
{
    int can {0};                 // 1 it has a backchannel, 0 it hasn't
    std::string probe_key;
    std::string codec;           // the backchannel's, when it has one ("PCMU")
    int rate {0};
};

// "doorbell" or "camera": the kind the person chose, or, until they choose, "doorbell" for a camera whose model
// says it is one (ONVIF's GetDeviceInformation: Reolink's is "Reolink Video Doorbell PoE"), else "camera".
inline std::string camera_kind(const r_camera& camera)
{
    if(!camera.kind.is_null() && (camera.kind.value() == "doorbell" || camera.kind.value() == "camera"))
        return camera.kind.value();
    if(!camera.model.is_null())
    {
        std::string m = camera.model.value();
        for(auto& ch : m)
            ch = (char)std::tolower((unsigned char)ch);
        if(m.find("doorbell") != std::string::npos)
            return "doorbell";
    }
    return "camera";
}

// Whether kind is one a person can choose.
inline bool valid_camera_kind(const std::string& kind)
{
    return kind == "camera" || kind == "doorbell";
}

// A doorbell's press source as it's used: the one chosen, or "onvif".
inline std::string camera_press_source(const r_camera& camera)
{
    if(!camera.press_source.is_null() && camera.press_source.value() == "reolink_email")
        return "reolink_email";
    return "onvif";
}

// Whether source is one a person can choose.
inline bool valid_press_source(const std::string& source)
{
    return source == "onvif" || source == "reolink_email";
}

// Whether a person can choose this for record_from.
inline bool valid_record_from(const std::string& value)
{
    return value == "main" || value == "sub";
}

// Whether the camera is set to record from its substream (what was chosen, not whether it can now).
inline bool record_from_sub(const r_camera& camera)
{
    return !camera.record_from.is_null() && camera.record_from.value() == "sub";
}

// Whether the camera uses its substream: only sub_mode "on" counts; null or
// anything else is off.
inline bool substream_on(const r_camera& camera)
{
    return !camera.sub_mode.is_null() && camera.sub_mode.value() == "on";
}

}

#endif
