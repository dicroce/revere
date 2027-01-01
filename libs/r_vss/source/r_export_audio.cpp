#include "r_vss/r_export_audio.h"
#include "r_pipeline/r_stream_info.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_nullable.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_logger.h"
#include <algorithm>
#include <cstring>

extern "C"
{
#include <libavformat/avformat.h>
}

using namespace r_vss;
using namespace r_utils;
using namespace std;

// A stored packet this much later than the samples before it comes after a pause: the time in between is filled with
// silence, so that the audio stays in step with the video. AAC could leave it out, its packets have times of their own, but
// not every player waits for them: browsers play what comes next at once.
static const int64_t EXPORT_AUDIO_GAP_MS = 500;

int r_vss::export_container_holds(const string& file_name, AVCodecID codec_id)
{
    auto fmt = av_guess_format(nullptr, file_name.c_str(), nullptr);
    if(!fmt)
        return -1;
    auto r = avformat_query_codec(fmt, codec_id, FF_COMPLIANCE_NORMAL);
    return (r > 0) ? 1 : (r == 0) ? 0 : -1;
}

r_export_audio::r_export_audio(const string& codec_name, const string& codec_params, const string& file_name)
{
    try
    {
        _codec_id = r_av::encoding_to_av_codec_id(codec_name);
    }
    catch(...)
    {
        _mode = mode::drop;
        _why_dropped = "its codec (" + codec_name + ") isn't one the export knows";
        return;
    }

    r_nullable<int> rate, channels;
    for(auto& part : r_string_utils::split(codec_params, ","))
    {
        auto kv = r_string_utils::split(part, "=");
        if(kv.size() != 2)
            continue;
        try
        {
            if(r_string_utils::strip(kv[0]) == "sc_audio_rate")
                rate.set_value(r_string_utils::s_to_int(kv[1]));
            if(r_string_utils::strip(kv[0]) == "sc_audio_channels")
                channels.set_value(r_string_utils::s_to_int(kv[1]));
        }
        catch(...) {}
    }

    bool g711 = (_codec_id == AV_CODEC_ID_PCM_MULAW || _codec_id == AV_CODEC_ID_PCM_ALAW);
    if(channels.is_null() || channels.value() < 1)
        channels.set_value(1);
    if(rate.is_null() && g711)
        rate.set_value(8000);
    if(rate.is_null() || rate.value() <= 0)
    {
        _mode = mode::drop;
        _why_dropped = "its sample rate isn't stored";
        return;
    }
    if(_codec_id == AV_CODEC_ID_AAC)
        _asc = r_pipeline::get_audio_codec_extradata(codec_params);
    _rate = rate.value();
    _channels = channels.value();

    if(export_container_holds(file_name, _codec_id) != 0)
    {
        _mode = mode::copy;
        _fills_pauses = g711;
        return;
    }

    if(!g711 || export_container_holds(file_name, AV_CODEC_ID_AAC) == 0)
    {
        _mode = mode::drop;
        _why_dropped = "the file type can't hold " + codec_name + " audio";
        return;
    }

    try
    {
        _decoder = make_unique<r_av::r_audio_decoder>(_codec_id);
        _decoder->set_pcm_params(_rate, _channels);
        _encoder = _new_encoder();
        _pending.assign(_channels, {});
        _mode = mode::aac;
    }
    catch(const exception& ex)
    {
        _decoder.reset();
        _encoder.reset();
        _mode = mode::drop;
        _why_dropped = string("it couldn't be encoded as AAC: ") + ex.what();
    }
}

r_export_audio::~r_export_audio() noexcept = default;

unique_ptr<r_av::r_audio_encoder> r_export_audio::_new_encoder() const
{
    // AAC's top rate is about 6 bits a sample per channel; G.711 at 8 kHz gets 32 kb/s.
    auto bit_rate = (uint32_t)(_channels * (std::min)(64000, _rate * 4));
    return make_unique<r_av::r_audio_encoder>(AV_CODEC_ID_AAC, bit_rate, _rate, _channels, AV_SAMPLE_FMT_FLTP);
}

void r_export_audio::add_stream(r_av::r_muxer& muxer)
{
    if(_mode == mode::copy)
    {
        muxer.add_audio_stream(_codec_id, (uint8_t)_channels, (uint32_t)_rate);
        if(!_asc.empty())
            muxer.set_audio_extradata(_asc);
    }
    else if(_mode == mode::aac)
    {
        muxer.add_audio_stream(AV_CODEC_ID_AAC, (uint8_t)_channels, (uint32_t)_rate);
        muxer.set_audio_extradata(_encoder->get_extradata());
    }
}

void r_export_audio::write(r_av::r_muxer& muxer, const uint8_t* data, size_t size, int64_t ts_ms)
{
    if(_mode == mode::copy)
    {
        if(_fills_pauses)
        {
            const auto at = ts_ms * _rate / 1000;
            if(!_anchored)
                _next_sample = at;
            // Short breaks before this packet may have left the sound in the file behind the packets' times: it counts
            // from there, and the silence makes up for them too.
            else if(_in_pause || (at - _next_sample) * 1000 / _rate > EXPORT_AUDIO_GAP_MS)
                _silence_to(muxer, at);
            _anchored = true;
            _in_pause = false;
            const auto samples = (int64_t)(size / (size_t)_channels);
            _next_sample += samples;
            _packet_end = at + samples;
        }
        muxer.write_audio_frame(const_cast<uint8_t*>(data), size, ts_ms, {1, 1000});
        return;
    }
    if(_mode != mode::aac || !data || !size)
        return;

    auto at_sample = ts_ms * _rate / 1000;
    int64_t ahead = 0;   // how far the sound has got past this packet's time
    if(!_anchored)
    {
        _next_sample = at_sample;
        _anchored = true;
    }
    else
    {
        const auto pause = at_sample - _sound_end();
        if(pause > 0 && (_in_pause || pause * 1000 / _rate > EXPORT_AUDIO_GAP_MS))
            _silence_to(muxer, at_sample);
        else
            ahead = -pause;
        // Where a camera's sound clock went back, more was recorded than the time it was recorded in. What is too much is
        // left out, or all that follows would play as much too late.
        if(ahead * 1000 / _rate > EXPORT_AUDIO_GAP_MS)
            _too_much = true;
    }
    _in_pause = false;

    _decoder->attach_buffer(data, size);
    auto state = _decoder->decode();
    if(state != r_av::R_CODEC_STATE_HAS_OUTPUT && state != r_av::R_CODEC_STATE_AGAIN_HAS_OUTPUT)
        return;

    // FLTP: each channel's samples one after the other.
    auto decoded = _decoder->get(AV_SAMPLE_FMT_FLTP, _rate, _channels);
    auto n = decoded->size() / (_channels * sizeof(float));
    auto src = reinterpret_cast<const float*>(decoded->data());
    size_t skip = 0;
    if(_too_much)
    {
        skip = (size_t)(max)((int64_t)0, (min)((int64_t)n, ahead));
        _too_much = skip == n;
    }
    for(int ch = 0; ch < _channels; ++ch)
        _pending[ch].insert(_pending[ch].end(), src + ch * n + skip, src + (ch + 1) * n);

    _encode_pending(muxer, false);
}

void r_export_audio::picture_at(r_av::r_muxer& muxer, int64_t ts_ms)
{
    const auto at = ts_ms * _rate / 1000;
    if(!_anchored || (at - _sound_end()) * 1000 / _rate <= 2 * EXPORT_AUDIO_GAP_MS)
        return;
    // Not up to the picture: a packet stored a little before it may still come, and the file's times only go up. The next
    // packet fills what is left, however short.
    _silence_to(muxer, at - EXPORT_AUDIO_GAP_MS * _rate / 1000);
    _in_pause = true;
}

// Where the sound written so far ends, in samples from the export's start.
int64_t r_export_audio::_sound_end() const
{
    return (_mode == mode::aac) ? _next_sample + (int64_t)_pending[0].size() : (max)(_next_sample, _packet_end);
}

// A second at a time: a pause can be hours long.
void r_export_audio::_silence_to(r_av::r_muxer& muxer, int64_t at_sample)
{
    for(auto at = _sound_end(); at < at_sample;)
    {
        const auto end = (min)(at + _rate, at_sample);
        if(_mode == mode::aac)
        {
            for(auto& p : _pending)
                p.insert(p.end(), (size_t)(end - at), 0.0f);
            _encode_pending(muxer, false);
        }
        else
        {
            // From where the samples before it end. Its time can't be before the end of the last packet.
            vector<uint8_t> silence((size_t)((end - _next_sample) * _channels), (_codec_id == AV_CODEC_ID_PCM_MULAW) ? 0xFF : 0xD5);
            muxer.write_audio_frame(silence.data(), silence.size(), at, {1, _rate});
            _next_sample = end;
        }
        at = end;
    }
}

void r_export_audio::flush(r_av::r_muxer& muxer)
{
    if(_mode != mode::aac)
        return;
    _encode_pending(muxer, true);
    while(_encoder->flush() == r_av::R_CODEC_STATE_HAS_OUTPUT)
        _write(muxer);
}

void r_export_audio::_encode_pending(r_av::r_muxer& muxer, bool pad)
{
    auto frame_size = (size_t)_encoder->get_frame_size();
    while(_pending[0].size() >= frame_size || (pad && !_pending[0].empty()))
    {
        if(_pending[0].size() < frame_size)
            for(auto& p : _pending)
                p.resize(frame_size, 0.0f);

        vector<uint8_t> frame(_channels * frame_size * sizeof(float));
        auto dst = reinterpret_cast<float*>(frame.data());
        for(int ch = 0; ch < _channels; ++ch)
        {
            memcpy(dst + ch * frame_size, _pending[ch].data(), frame_size * sizeof(float));
            _pending[ch].erase(_pending[ch].begin(), _pending[ch].begin() + frame_size);
        }

        _encoder->attach_buffer(frame.data(), frame.size(), _next_sample);
        _next_sample += (int64_t)frame_size;
        while(_encoder->encode() == r_av::R_CODEC_STATE_HAS_OUTPUT)
            _write(muxer);
    }
}

void r_export_audio::_write(r_av::r_muxer& muxer)
{
    auto pi = _encoder->get();
    muxer.write_audio_frame(pi.data, pi.size, pi.pts, pi.time_base);
}
