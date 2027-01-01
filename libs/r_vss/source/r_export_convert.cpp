#include "r_vss/r_export_convert.h"
#include "r_vss/r_query.h"
#include "r_pipeline/r_stream_info.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_string_utils.h"
#include <algorithm>
#include <cmath>

using namespace r_vss;
using namespace r_av;
using namespace r_storage;
using namespace r_utils;
using namespace std;

bool r_copied_format::format::goes_on_as(const string& next, const vector<uint8_t>& next_sets)
{
    // The stored parameters differ each time a camera connects (a measured frame rate is in them). Only what a decoder
    // needs counts.
    const bool same = name.empty() || (next == name && (next_sets.empty() || sets.empty() || next_sets == sets));
    if(next != name || !next_sets.empty())
        sets = next_sets;
    name = next;
    return same;
}

bool r_copied_format::holds(r_blob_tree& node)
{
    bool same = true;
    if(r_next_codec(node, R_STORAGE_MEDIA_TYPE_VIDEO, _video.codec))
    {
        const auto name = r_string_utils::to_lower(_video.codec.name);
        const auto& parameters = _video.codec.parameters;
        uint16_t w = 0, h = 0;
        // Without an SPS, get_video_codec_extradata() gives bare start codes.
        bool known = false;
        if(name == "h264")
        {
            auto sps = r_pipeline::get_h264_sps(parameters);
            if((known = !sps.is_null()))
            {
                auto info = r_pipeline::parse_h264_sps(sps.value());
                w = info.width;
                h = info.height;
            }
        }
        else if(name == "h265")
        {
            auto sps = r_pipeline::get_h265_sps(parameters);
            if((known = !sps.is_null()))
            {
                auto info = r_pipeline::parse_h265_sps(sps.value());
                w = info.width;
                h = info.height;
            }
        }
        if((uint32_t)w * h > (uint32_t)_width * _height)
        {
            _width = w;
            _height = h;
        }
        auto fr = r_pipeline::get_video_codec_framerate(parameters);
        if(!fr.is_null())
            _framerate = (max)(_framerate, fr.value());
        same = _video.goes_on_as(name, known ? r_pipeline::get_video_codec_extradata(name, parameters) : vector<uint8_t>());
    }
    if(r_next_codec(node, R_STORAGE_MEDIA_TYPE_AUDIO, _audio.codec))
        same = _audio.goes_on_as(r_string_utils::to_lower(_audio.codec.name), r_pipeline::get_audio_codec_extradata(_audio.codec.parameters)) && same;
    return same;
}

uint32_t r_vss::export_bitrate(uint16_t width, uint16_t height, float framerate)
{
    const double bits = 0.1 * width * height * (framerate > 0.f ? framerate : 15.f);
    return (uint32_t)(min)((max)(bits, 1000000.0), 12000000.0);
}

r_converted_export::r_converted_export(const string& exports_path, const string& file_name, uint16_t width, uint16_t height,
                                       uint32_t bitrate, uint32_t framerate_num, uint32_t framerate_den, const string& codec) :
    _output(exports_path, file_name),
    _muxer(_output.temp_path())
{
    _muxer.enable_faststart();
    _session.output_width = width;
    _session.output_height = height;
    _session.bitrate = bitrate;
    _session.framerate_num = framerate_num;
    _session.framerate_den = framerate_den;
    _session.output_codec_name = codec;
    _session.as_recorded = true;
    _session.target_audio_sample_rate = 44100;
    _session.target_audio_channels = 2;
}

void r_converted_export::_open()
{
    const auto& s = _session;
    const bool is_h265 = (s.output_codec_name == "h265" || s.output_codec_name == "hevc");
    _muxer.add_video_stream({(int)s.framerate_num, (int)s.framerate_den}, encoding_to_av_codec_id(s.output_codec_name), s.output_width,
                            s.output_height, is_h265 ? AV_PROFILE_HEVC_MAIN : AV_PROFILE_H264_MAIN, is_h265 ? 120 : 41);
    _muxer.set_video_extradata(s.encoder->get_extradata());

    // Not the answer's has_audio: sound that can't be converted here may be followed by other sound that can.
    _has_audio = s.audio_initialized;
    if(_has_audio)
    {
        _muxer.add_audio_stream(AV_CODEC_ID_AAC, (uint8_t)s.audio_channels, (uint32_t)s.audio_sample_rate);
        _muxer.set_audio_extradata(s.audio_encoder->get_extradata());
    }
    _muxer.open();
    _output.opened();
}

void r_converted_export::add(r_blob_tree& piece, int64_t start_ms, const function<void()>& check)
{
    auto converted = _session.transcode(piece, start_ms, check);
    _write(converted);
}

void r_converted_export::finish()
{
    auto rest = _session.finish();
    _write(rest);
    // Mostly not decoded: failed, rather than a file with a few pictures in it.
    if(transcode_mostly_failed(_session.video_in, _session.video_decoded))
        R_THROW(("Export failed: %zu of %zu video frames decoded.", _session.video_decoded, _session.video_in));
    _output.finish(_muxer);
}

void r_converted_export::_write(r_blob_tree& converted)
{
    if(!converted.has_key("frames"))
        return;

    const size_t n = converted["frames"].size();
    if(!_output.is_open())
    {
        // The export begins with its first picture or sound, whichever is earlier.
        _begins = converted["frames"][0]["ts"].get_value<int64_t>();
        for(size_t i = 1; i < n; ++i)
            _begins = (min)(_begins, converted["frames"][i]["ts"].get_value<int64_t>());
        _open();
    }

    for(size_t i = 0; i < n; ++i)
    {
        auto& f = converted["frames"][i];
        auto data = f["data"].get_blob();   // a copy: the muxer takes no const data
        const auto ts = f["ts"].get_value<int64_t>() - _begins;
        if(f["stream_id"].get_value<int>() == R_STORAGE_MEDIA_TYPE_VIDEO)
            _muxer.write_video_frame(data.data(), data.size(), ts, ts, {1, 1000}, f["key"].get_string() == "true");
        else if(_has_audio)
            _muxer.write_audio_frame(data.data(), data.size(), ts, {1, 1000});
    }
}
