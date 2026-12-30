#include "r_disco/r_substream.h"
#include "r_pipeline/r_stream_info.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_string_utils.h"
#include <algorithm>
#include <exception>

using namespace r_disco;
using namespace std;

r_substream_choice r_disco::find_substream(
    const vector<r_onvif::onvif_profile_info>& profiles,
    const r_onvif::onvif_profile_info& main,
    uint16_t main_width,
    uint16_t main_height,
    const r_substream_camera& camera
)
{
    r_substream_choice choice;

    auto candidates = r_onvif::substream_candidates(profiles, main);
    if(candidates.empty())
    {
        choice.reason = "no smaller stream";
        return choice;
    }

    auto tries = min(candidates.size(), (size_t)SUBSTREAM_MAX_PROBES);
    for(size_t i = 0; i < tries; ++i)
    {
        auto& candidate = candidates[i];

        string url;
        try
        {
            url = camera.stream_uri(candidate.token);
        }
        catch(const exception& e)
        {
            R_LOG_INFO("substream: no stream address for profile %s: %s", candidate.token.c_str(), e.what());
        }

        string reason;
        if(url.empty())
            reason = "no stream address";
        else
        {
            auto probe = camera.probe(url);
            auto check = r_pipeline::check_substream(probe, main_width, main_height);
            if(check.ok)
            {
                choice.found = true;
                choice.reason.clear();
                choice.profile = candidate;
                choice.rtsp_url = url;
                choice.probe = probe;
                choice.anamorphic = check.anamorphic;
                return choice;
            }
            reason = check.reason;
        }

        // The best candidate's reason is the one shown.
        if(choice.reason.empty())
            choice.reason = reason;
    }

    return choice;
}

pair<uint16_t, uint16_t> r_disco::recorded_picture_size(const r_camera& camera)
{
    if(record_from_sub(camera) && !camera.sub_width.is_null() && !camera.sub_height.is_null() &&
       camera.sub_width.value() > 0 && camera.sub_height.value() > 0)
        return {(uint16_t)camera.sub_width.value(), (uint16_t)camera.sub_height.value()};
    if(camera.video_codec.is_null() || camera.video_codec_parameters.is_null())
        return {0, 0};
    return main_picture_size(camera.video_codec.value(), camera.video_codec_parameters.value());
}

pair<uint16_t, uint16_t> r_disco::main_picture_size(const string& codec, const string& parameters)
{
    try
    {
        // A camera's codec is stored and passed around in small letters ("h264"); ONVIF writes it in capitals.
        const auto name = r_utils::r_string_utils::to_lower(codec);
        if(name == "h264")
        {
            auto sps = r_pipeline::get_h264_sps(parameters);
            if(!sps.is_null())
            {
                auto info = r_pipeline::parse_h264_sps(sps.value());
                return {info.width, info.height};
            }
        }
        else if(name == "h265")
        {
            auto sps = r_pipeline::get_h265_sps(parameters);
            if(!sps.is_null())
            {
                auto info = r_pipeline::parse_h265_sps(sps.value());
                return {info.width, info.height};
            }
        }
    }
    catch(const exception& e)
    {
        R_LOG_INFO("substream: main's SPS didn't parse: %s", e.what());
    }
    return {0, 0};
}

void r_disco::substream_set(
    r_camera& camera,
    const r_substream_choice& choice,
    const string& codec,
    const string& parameters,
    int timebase
)
{
    camera.sub_mode.set_value("on");
    camera.sub_status.set_value("ok");
    camera.sub_onvif_profile_token.set_value(choice.profile.token);
    camera.sub_rtsp_url.set_value(choice.rtsp_url);
    camera.sub_video_codec.set_value(codec);
    camera.sub_video_codec_parameters.set_value(parameters);
    camera.sub_video_timebase.set_value(timebase);
    // The picture the stream really has (its SPS), not what ONVIF said.
    camera.sub_width.set_value(choice.probe.width);
    camera.sub_height.set_value(choice.probe.height);
    if(choice.probe.key_interval_ms >= 0)
        camera.sub_key_interval_ms.set_value((int)choice.probe.key_interval_ms);
    else
        camera.sub_key_interval_ms.clear();
}

void r_disco::substream_clear(r_camera& camera, const string& reason)
{
    camera.sub_mode.set_value("off");
    camera.sub_status.set_value("none: " + reason);
    camera.sub_onvif_profile_token.clear();
    camera.sub_rtsp_url.clear();
    camera.sub_video_codec.clear();
    camera.sub_video_codec_parameters.clear();
    camera.sub_video_timebase.clear();
    camera.sub_width.clear();
    camera.sub_height.clear();
    camera.sub_key_interval_ms.clear();
    // Without a substream there is nothing to analyse on.
    camera.sub_analysis.set_value(0);
}

void r_disco::substream_copy(const r_camera& from, r_camera& to)
{
    to.sub_mode = from.sub_mode;
    to.sub_status = from.sub_status;
    to.sub_onvif_profile_token = from.sub_onvif_profile_token;
    to.sub_rtsp_url = from.sub_rtsp_url;
    to.sub_video_codec = from.sub_video_codec;
    to.sub_video_codec_parameters = from.sub_video_codec_parameters;
    to.sub_video_timebase = from.sub_video_timebase;
    to.sub_width = from.sub_width;
    to.sub_height = from.sub_height;
    to.sub_key_interval_ms = from.sub_key_interval_ms;
    to.sub_analysis = from.sub_analysis;
}

bool r_disco::stored_size_is(int stored, int picture)
{
    if(stored == picture)
        return true;
    // The coded size: the picture's, padded up to whole coding blocks of 8 or 16 pixels.
    return picture > 0 && stored > picture && stored - picture < 16 && stored % 8 == 0;
}

bool r_disco::substream_follow(r_camera& camera, const string& url, const string& codec, const string& parameters)
{
    if(!substream_on(camera))
        return true;

    // A description that doesn't carry the SPS has no size to compare (0 x 0): that isn't a change.
    auto size = main_picture_size(codec, parameters);
    const bool size_known = size.first > 0 && size.second > 0;
    const bool same =
        !camera.sub_video_codec.is_null() &&
        r_utils::r_string_utils::to_lower(camera.sub_video_codec.value()) == r_utils::r_string_utils::to_lower(codec) &&
        (!size_known || (!camera.sub_width.is_null() && stored_size_is(camera.sub_width.value(), size.first) &&
                         !camera.sub_height.is_null() && stored_size_is(camera.sub_height.value(), size.second)));
    if(!same)
    {
        substream_clear(camera, "camera changed the stream");
        return false;
    }

    // A size stored as the coded one is put right.
    if(size_known)
    {
        camera.sub_width.set_value(size.first);
        camera.sub_height.set_value(size.second);
    }
    camera.sub_rtsp_url.set_value(url);
    // Parameters without the SPS don't replace ones that have it.
    if(size_known || camera.sub_video_codec_parameters.is_null())
        camera.sub_video_codec_parameters.set_value(parameters);
    return true;
}

size_t r_disco::main_profile_index(const vector<r_onvif::onvif_profile_info>& profiles, const r_utils::r_nullable<string>& token)
{
    if(!token.is_null())
    {
        for(size_t i = 0; i < profiles.size(); ++i)
        {
            if(profiles[i].token == token.value())
                return i;
        }
    }
    size_t best_idx = 0;
    uint32_t best = 0;
    for(size_t i = 0; i < profiles.size(); ++i)
    {
        uint32_t pixels = (uint32_t)profiles[i].width * (uint32_t)profiles[i].height;
        if(pixels > best)
        {
            best = pixels;
            best_idx = i;
        }
    }
    return best_idx;
}

// What a stream's URL names on its host: everything after the login, host and port.
static string _path_on_host(const string& url)
{
    const auto scheme_end = url.find("://");
    const auto path = url.find_first_of("/?", scheme_end == string::npos ? 0 : scheme_end + 3);
    return path == string::npos ? string() : url.substr(path);
}

r_utils::r_nullable<string> r_disco::recorded_profile(
    const r_camera& camera,
    const vector<r_onvif::onvif_profile_info>& profiles,
    const function<string(const r_onvif::onvif_profile_token&)>& stream_uri
)
{
    r_utils::r_nullable<string> token;
    if(profiles.size() == 1)
        token.set_value(profiles[0].token);
    if(profiles.size() <= 1)
        return token;

    // Several profiles may give one address (the camera tells them apart some other way): those are compared further.
    vector<r_onvif::onvif_profile_info> at_address;
    if(!camera.rtsp_url.is_null())
    {
        const auto path = _path_on_host(camera.rtsp_url.value());
        for(auto& p : profiles)
        {
            try
            {
                if(_path_on_host(stream_uri(p.token)) == path)
                    at_address.push_back(p);
            }
            catch(const exception& e)
            {
                R_LOG_INFO("Camera %s gives no address for its profile %s: %s", camera.id.c_str(), p.token.c_str(), e.what());
            }
        }
    }
    if(at_address.size() == 1)
    {
        token.set_value(at_address[0].token);
        return token;
    }

    if(camera.video_codec.is_null() || camera.video_codec_parameters.is_null())
        return token;
    const auto codec = r_utils::r_string_utils::to_lower(camera.video_codec.value());
    const auto size = main_picture_size(codec, camera.video_codec_parameters.value());
    if(size.first == 0 || size.second == 0)
        return token;
    vector<string> same;
    for(auto& p : (at_address.empty() ? profiles : at_address))
        if(r_utils::r_string_utils::to_lower(p.encoding) == codec && stored_size_is(p.width, size.first) && stored_size_is(p.height, size.second))
            same.push_back(p.token);
    if(same.size() == 1)
        token.set_value(same[0]);
    return token;
}

string r_disco::stream_title(const string& codec, int width, int height)
{
    string name;
    if(codec == "H264")
        name = "H.264";
    else if(codec == "H265")
        name = "H.265";
    else
    {
        name = codec;
        for(auto& ch : name)
            ch = (char)toupper((unsigned char)ch);
    }
    string size;
    if(width > 0 && height > 0)
        size = to_string(width) + " \xC3\x97 " + to_string(height);
    if(name.empty())
        return size;
    return size.empty() ? name : name + "  \xC2\xB7  " + size;
}

string r_disco::substream_title(const r_camera& camera)
{
    return stream_title(
        camera.sub_video_codec.is_null() ? string() : camera.sub_video_codec.value(),
        camera.sub_width.is_null() ? 0 : camera.sub_width.value(),
        camera.sub_height.is_null() ? 0 : camera.sub_height.value()
    );
}

string r_disco::substream_reason_hint(const string& reason)
{
    if(reason == "keyframes too far apart")
        return "set the camera's sub-stream I-frame interval to about 1 s";
    if(reason == "uses B-frames")
        return "set the camera's sub-stream to H.264 Baseline or Main profile, or turn off B-frames";
    if(reason == "frame rate too low")
        return "set the camera's sub-stream frame rate to 5 fps or more";
    if(reason == "too large")
        return "set the camera's sub-stream to a smaller resolution";
    if(reason == "not H.264 or H.265")
        return "set the camera's sub-stream video encoding to H.264 or H.265";
    if(reason == "no video" || reason == "camera didn't answer")
        return "check that the camera's sub-stream is switched on";
    if(reason == "no smaller stream")
        return "turn on a second stream (sub-stream) in the camera's settings";
    return string();
}

string r_disco::substream_none_reason(const r_camera& camera)
{
    if(camera.sub_status.is_null())
        return string();
    const auto& status = camera.sub_status.value();
    if(status.rfind("none:", 0) != 0)
        return string();
    auto reason = status.substr(5);
    reason.erase(0, reason.find_first_not_of(' '));
    return reason;
}
