#ifndef r_disco_r_substream_h
#define r_disco_r_substream_h

#include "r_disco/r_camera.h"
#include "r_onvif/r_onvif_session.h"
#include "r_pipeline/r_stream_probe.h"
#include "r_utils/r_macro.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace r_disco
{

// What looking for a camera's substream (its second, smaller stream, for live view and analysis) found.
struct r_substream_choice
{
    bool found {false};
    // Why there's none, for the camera's settings ("none:<reason>"); empty when found.
    std::string reason;

    // When found: the profile, its stream's URL as the camera gave it, what the probe saw, and whether its picture
    // is squeezed against main's (consumers then use main's aspect).
    r_onvif::onvif_profile_info profile;
    std::string rtsp_url;
    r_pipeline::r_stream_probe_result probe;
    bool anamorphic {false};
};

// A camera's main profile and the profiles that could be its substream, best first.
struct r_substream_candidate_list
{
    r_onvif::onvif_profile_info main;
    std::vector<r_onvif::onvif_profile_info> candidates;
};

// How find_substream reaches the camera, so it runs against a real one (r_onvif_cam::get_stream_uri and
// r_pipeline::probe_stream with the camera's credentials) or a stand-in.
struct r_substream_camera
{
    // The RTSP URL of a profile's stream; throws, or returns "", when the camera won't give one.
    std::function<std::string(const r_onvif::onvif_profile_token&)> stream_uri;
    // Opens a URL and tallies its video (r_pipeline::probe_stream).
    std::function<r_pipeline::r_stream_probe_result(const std::string&)> probe;
};

// Up to this many candidates are probed; each probe can take up to 9 s on a camera that doesn't answer.
constexpr int SUBSTREAM_MAX_PROBES = 2;

// Finds main's substream among the camera's profiles: the candidates best first (r_onvif::substream_candidates),
// each one's stream address, a probe of it, and r_pipeline::check_substream against main's size (its SPS size, as
// recording sees it). The first that passes is the choice. When none does, the reason is the best candidate's, or
// "no smaller stream" when the camera has no candidate at all. Opens at most SUBSTREAM_MAX_PROBES streams, one at
// a time, and blocks while it probes, so run it off the UI thread.
R_API r_substream_choice find_substream(
    const std::vector<r_onvif::onvif_profile_info>& profiles,
    const r_onvif::onvif_profile_info& main,
    uint16_t main_width,
    uint16_t main_height,
    const r_substream_camera& camera
);

// Main's picture size from its stream's codec ("h264" or "h265", in small letters or capitals) and parameters (the
// SPS in them); 0 x 0 when they don't say.
R_API std::pair<uint16_t, uint16_t> main_picture_size(const std::string& codec, const std::string& parameters);

// The size of the pictures in the camera's recording: its smaller stream's when it is set to record from that (and
// the size is known), main's otherwise; 0 x 0 when not known. Not the size of the frames its motion is found in,
// which may be the smaller stream's while main is recorded.
R_API std::pair<uint16_t, uint16_t> recorded_picture_size(const r_camera& camera);

// Records a found substream on the camera: sub_mode "on", sub_status "ok", and the profile, address, codec and size
// the camera's settings show. codec, parameters and timebase are the substream's, from its SDP.
R_API void substream_set(
    r_camera& camera,
    const r_substream_choice& choice,
    const std::string& codec,
    const std::string& parameters,
    int timebase
);

// No substream: sub_mode "off", sub_status "none: <reason>", and the rest cleared. The camera uses its main stream.
R_API void substream_clear(r_camera& camera, const std::string& reason);

// Whether a stored width or height is this picture's. A substream found while Revere read a stream's coded size has
// that stored: the picture's padded up to whole coding blocks (368 for 360, 1088 for 1080). Both count as the same.
R_API bool stored_size_is(int stored, int picture);

// After the camera's address changed: the substream's stream address, codec and codec parameters as the camera gives
// them now. When it is still the same stream (the same codec, and the same picture size when the parameters say
// one: a description without the SPS can't, and isn't taken as a change), the stored address and parameters
// are updated and this returns true. When the camera changed it, the substream goes back to "none: camera changed the
// stream" (substream_clear) and this returns false; the pick doesn't rerun by itself. A camera whose substream is off
// is left alone. A stored size that is the picture's coded size (stored_size_is) is the same stream, and is replaced
// by the picture's.
R_API bool substream_follow(r_camera& camera, const std::string& url, const std::string& codec, const std::string& parameters);

// The camera's main profile among its ONVIF profiles: the one with `token`, else the largest (the first of equals),
// as interrogate_camera picks it. 0 when there are no profiles.
R_API size_t main_profile_index(const std::vector<r_onvif::onvif_profile_info>& profiles, const r_utils::r_nullable<std::string>& token);

// The profile a camera is recorded from, for one whose profile isn't stored (onvif_profile_token): its only profile, else
// the one whose stream's address is the stored rtsp_url but for the host, port and login, else, of those with the stored
// video codec, the only one with the recording's picture size. Null when none clearly is, never a guess. stream_uri gives
// a profile's address; it may throw for one that has none.
R_API r_utils::r_nullable<std::string> recorded_profile(
    const r_camera& camera,
    const std::vector<r_onvif::onvif_profile_info>& profiles,
    const std::function<std::string(const r_onvif::onvif_profile_token&)>& stream_uri
);

// A stream as the camera's settings name it, e.g. "H.264", a middle dot, then "640 x 480". The codec is the SDP's name
// ("H264", "H265"; others in capitals); a size of 0 is left out, and so is an empty codec.
R_API std::string stream_title(const std::string& codec, int width, int height);

// The camera's substream as stream_title: its codec and size; empty when it has neither.
R_API std::string substream_title(const r_camera& camera);

// Why the camera has no substream, from its sub_status ("none: <reason>", with or without the space after the
// colon): the reason; empty when the status isn't a "none".
R_API std::string substream_none_reason(const r_camera& camera);

// What to change on the camera for a substream_none_reason, in a few words ("set the camera's sub-stream I-frame
// interval to about 1 s"); empty when there is nothing for the user to change or the reason isn't known.
R_API std::string substream_reason_hint(const std::string& reason);

// Copies the substream fields (all sub_*) from one camera record to another.
R_API void substream_copy(const r_camera& from, r_camera& to);

}

#endif
