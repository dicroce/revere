#include "r_vss/r_talk_audio.h"
#include "r_av/r_audio_decoder.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_string_utils.h"
#include <cstring>
#include <algorithm>
#include <map>

using namespace std;
using namespace r_utils;
using namespace r_vss;

uint8_t r_vss::linear_to_ulaw(int16_t sample)
{
    // G.711 mu-law (as Sun's g711.c): bias by 0x84, find the segment, keep 4 bits of mantissa, invert.
    const int BIAS = 0x84, CLIP = 32635;
    int s = sample;
    int sign = 0;
    if(s < 0)
    {
        s = -s;
        sign = 0x80;
    }
    if(s > CLIP)
        s = CLIP;
    s += BIAS;
    int exponent = 7;
    for(int mask = 0x4000; exponent > 0 && !(s & mask); mask >>= 1)
        --exponent;
    int mantissa = (s >> (exponent + 3)) & 0x0F;
    return (uint8_t)~(sign | (exponent << 4) | mantissa);
}

uint8_t r_vss::linear_to_alaw(int16_t sample)
{
    // G.711 A-law (as Sun's g711.c): 13-bit magnitude, segment, 4 bits of mantissa, even bits inverted.
    static const int SEG_END[8] = {0x1F, 0x3F, 0x7F, 0xFF, 0x1FF, 0x3FF, 0x7FF, 0xFFF};
    int v = sample >> 3;
    int mask;
    if(v >= 0)
        mask = 0xD5;
    else
    {
        mask = 0x55;
        v = -v - 1;
    }
    int seg = 0;
    while(seg < 8 && v > SEG_END[seg])
        ++seg;
    if(seg >= 8)
        return (uint8_t)(0x7F ^ mask);
    int a = seg << 4;
    a |= (seg < 2) ? ((v >> 1) & 0x0F) : ((v >> seg) & 0x0F);
    return (uint8_t)(a ^ mask);
}

namespace
{

struct sdp_media
{
    string kind;
    vector<int> payload_types;
    string direction;
    map<int, string> rtpmap;    // payload type -> "PCMU/8000"
    string control;
    int ptime {0};              // a=ptime, ms (0: none)
    int maxptime {0};           // a=maxptime, ms (0: none)
};

// The packet time to send in: the camera's ptime, no longer than its maxptime, rounded down to 10 ms, from 10 to 60;
// 20 when it names neither.
int packet_time(const sdp_media& m)
{
    int p = m.ptime > 0 ? m.ptime : 20;
    if(m.maxptime > 0)
        p = min(p, m.maxptime);
    p = (p / 10) * 10;
    return max(10, min(60, p));
}

string resolve_control(const string& control, const string& base_url)
{
    if(control.empty() || control == "*")
        return base_url;
    if(r_string_utils::starts_with(r_string_utils::to_lower(control), "rtsp://") || r_string_utils::starts_with(r_string_utils::to_lower(control), "rtsps://"))
        return control;
    if(!base_url.empty() && base_url.back() == '/')
        return base_url + control;
    return base_url + "/" + control;
}

// The codec and rate a payload type means in this section: its rtpmap, or the static types 0 (PCMU) and 8 (PCMA).
bool codec_of(const sdp_media& m, int pt, string& codec, int& rate)
{
    auto found = m.rtpmap.find(pt);
    if(found != m.rtpmap.end())
    {
        auto parts = r_string_utils::split(found->second, '/');
        if(parts.size() < 2)
            return false;
        codec = r_string_utils::to_upper(r_string_utils::strip(parts[0]));
        try { rate = stoi(parts[1]); } catch(...) { return false; }
        return rate > 0;
    }
    if(pt == 0 || pt == 8)
    {
        codec = pt == 0 ? "PCMU" : "PCMA";
        rate = 8000;
        return true;
    }
    return false;
}

}

r_nullable<r_backchannel_track> r_vss::pick_backchannel_track(const string& sdp, const string& base_url)
{
    vector<sdp_media> media;
    string session_direction = "sendrecv";
    for(auto line : r_string_utils::split(sdp, '\n'))
    {
        line = r_string_utils::strip(line);
        if(r_string_utils::starts_with(line, "m="))
        {
            sdp_media m;
            auto parts = r_string_utils::split(line.substr(2), ' ');
            if(!parts.empty())
                m.kind = parts[0];
            for(size_t i = 3; i < parts.size(); ++i)
            {
                try { m.payload_types.push_back(stoi(parts[i])); } catch(...) {}
            }
            media.push_back(m);
        }
        else if(line == "a=sendonly" || line == "a=recvonly" || line == "a=sendrecv" || line == "a=inactive")
        {
            if(media.empty())
                session_direction = line.substr(2);
            else media.back().direction = line.substr(2);
        }
        else if(r_string_utils::starts_with(line, "a=rtpmap:") && !media.empty())
        {
            auto rest = line.substr(9);
            auto space = rest.find(' ');
            if(space == string::npos)
                continue;
            try { media.back().rtpmap[stoi(rest.substr(0, space))] = r_string_utils::strip(rest.substr(space + 1)); } catch(...) {}
        }
        else if(r_string_utils::starts_with(line, "a=control:") && !media.empty())
            media.back().control = line.substr(10);
        else if(r_string_utils::starts_with(line, "a=ptime:") && !media.empty())
        {
            try { media.back().ptime = stoi(line.substr(8)); } catch(...) {}
        }
        else if(r_string_utils::starts_with(line, "a=maxptime:") && !media.empty())
        {
            try { media.back().maxptime = stoi(line.substr(11)); } catch(...) {}
        }
    }

    // PCMU first, then PCMA: whichever sendonly audio track offers it.
    for(auto want : {"PCMU", "PCMA"})
    {
        for(auto& m : media)
        {
            auto direction = m.direction.empty() ? session_direction : m.direction;
            if(m.kind != "audio" || direction != "sendonly")
                continue;
            for(auto pt : m.payload_types)
            {
                string codec;
                int rate = 0;
                if(codec_of(m, pt, codec, rate) && codec == want)
                {
                    r_backchannel_track t;
                    t.control = resolve_control(m.control, base_url);
                    t.payload_type = pt;
                    t.codec = codec;
                    t.rate = rate;
                    t.ptime_ms = packet_time(m);
                    return r_nullable<r_backchannel_track>(t);
                }
            }
        }
    }
    return r_nullable<r_backchannel_track>();
}

struct r_talk_encoder::impl
{
    string codec;               // PCMU or PCMA
    int rate {8000};
    string input_codec;         // what the decoder below decodes
    int input_rate {0};
    unique_ptr<r_av::r_audio_decoder> decoder;
    vector<int16_t> pending;    // samples not yet in a whole payload
    vector<vector<uint8_t>> out;
};

bool r_talk_encoder::can_send(const string& codec)
{
    return codec == "PCMU" || codec == "PCMA";
}

r_talk_encoder::r_talk_encoder(const string& codec, int rate, int ptime_ms) :
    _impl(make_unique<impl>())
{
    if(!can_send(codec) || rate < 8000 || rate > 48000)
        R_THROW(("r_talk_encoder: can't send %s at %d", codec.c_str(), rate));
    _impl->codec = codec;
    _impl->rate = rate;
    if(ptime_ms < 10 || ptime_ms > 60)
        R_THROW(("r_talk_encoder: a %d ms packet time", ptime_ms));
    _samples_per_payload = (size_t)rate * ptime_ms / 1000;
}

r_talk_encoder::~r_talk_encoder() noexcept
{
}

bool r_talk_encoder::push(const string& input_codec, int rate, const uint8_t* data, size_t size)
{
    if(!data || size == 0)
        return false;
    if(input_codec == "opus")
        rate = 48000;
    else if(input_codec == "s16le")
    {
        if(rate < 8000 || rate > 48000 || (size % 2) != 0)
            return false;
    }
    else return false;

    auto& d = *_impl;
    try
    {
        if(!d.decoder || d.input_codec != input_codec || d.input_rate != rate)
        {
            d.decoder = make_unique<r_av::r_audio_decoder>(input_codec == "opus" ? AV_CODEC_ID_OPUS : AV_CODEC_ID_PCM_S16LE);
            // WebRTC's Opus is opus/48000/2 whatever the payload holds; the decoder downmixes as get() asks.
            d.decoder->set_pcm_params(rate, input_codec == "opus" ? 2 : 1);
            d.input_codec = input_codec;
            d.input_rate = rate;
        }
        d.decoder->attach_buffer(data, size);
        auto state = d.decoder->decode();
        if(state != r_av::R_CODEC_STATE_HAS_OUTPUT && state != r_av::R_CODEC_STATE_AGAIN_HAS_OUTPUT)
            return state == r_av::R_CODEC_STATE_HUNGRY || state == r_av::R_CODEC_STATE_AGAIN;
        auto pcm = d.decoder->get(AV_SAMPLE_FMT_S16, d.rate, 1);
        if(pcm && !pcm->empty())
        {
            size_t n = pcm->size() / 2;
            size_t at = d.pending.size();
            d.pending.resize(at + n);
            memcpy(d.pending.data() + at, pcm->data(), n * 2);
        }
    }
    catch(const std::exception&)
    {
        // A packet the decoder refuses: start again with the next, with a fresh decoder.
        d.decoder.reset();
        return false;
    }

    size_t whole = d.pending.size() / _samples_per_payload;
    for(size_t i = 0; i < whole; ++i)
    {
        vector<uint8_t> payload(_samples_per_payload);
        const int16_t* s = d.pending.data() + i * _samples_per_payload;
        for(size_t k = 0; k < _samples_per_payload; ++k)
            payload[k] = d.codec == "PCMU" ? linear_to_ulaw(s[k]) : linear_to_alaw(s[k]);
        d.out.push_back(std::move(payload));
    }
    d.pending.erase(d.pending.begin(), d.pending.begin() + whole * _samples_per_payload);
    return true;
}

vector<vector<uint8_t>> r_talk_encoder::take()
{
    vector<vector<uint8_t>> out;
    out.swap(_impl->out);
    return out;
}
