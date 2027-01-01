#include "test_r_transcode_session.h"
#include "r_vss/r_transcode_session.h"
#include "r_vss/r_export_convert.h"
#include "r_av/r_demuxer.h"
#include "r_av/r_hw_accel.h"
#include "r_av/r_muxer.h"
#include "r_av/r_transcoder.h"
#include "r_pipeline/r_stream_info.h"
#include "r_storage/r_storage_file.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_string_utils.h"
#include "stream_probe_clips.h"
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <thread>
#include <tuple>
#include <utility>

using namespace r_vss;
using namespace r_av;
using namespace r_storage;
using namespace r_utils;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_transcode_session);

namespace
{

const string DIR = "transcode_session";
const string REC = DIR + "/cam.nts";
const int64_t T0 = 1764400000000;
const int W = 320, H = 240;
const int AUDIO_RATE = 16000, OUT_RATE = 44100;

typedef vector<uint8_t> bytes;

struct frame { int64_t ts; bool key; bytes data; };

struct recording
{
    string video_name, video_params, audio_params;
    vector<frame> video, audio;
    string audio_name = "mpeg4-generic";
};

// Frame n of the test picture: a bright square on a grain that never changes. (With the grain a whole picture costs an
// encoder far more than the change from the one before, so it adds no key frames.) The square is somewhere else in each of
// 300 frames, and never where it nearly was in another: any two of them differ by 2.7 or more.
bytes picture(int n)
{
    static const bytes grain = []() {
        bytes g(W * H * 3 / 2, 128);
        uint32_t x = 1;
        for(int i = 0; i < W * H; ++i)
        {
            x = x * 1103515245u + 12345u;
            g[i] = (uint8_t)(70 + (x >> 16) % 24);
        }
        return g;
    }();
    auto yuv = grain;
    const int x = 8 + (n * 135) % (W - 64), y = 8 + (n * 73) % (H - 64);
    for(int j = y; j < y + 48; ++j)
        for(int i = x; i < x + 48; ++i)
            yuv[j * W + i] = 230;
    return yuv;
}

// H.264 at 15 frames a second with a key frame every gop frames. With B-frames they are in the order they're decoded in, and
// a decoder holds its last pictures back.
void add_h264(recording& r, int n_frames, int gop, int b_frames = 0)
{
    r_video_encoder enc(AV_CODEC_ID_H264, 1500000, W, H, AVRational{15, 1}, AV_PIX_FMT_YUV420P, (uint8_t)b_frames, (uint16_t)gop,
                        AV_PROFILE_H264_MAIN, 41, "veryfast", b_frames ? "" : "zerolatency");
    auto take = [&](r_codec_state s) {
        if(s != R_CODEC_STATE_HAS_OUTPUT)
            return false;
        auto pi = enc.get();
        r.video.push_back({T0 + (int64_t)r.video.size() * 1000 / 15, pi.key, bytes(pi.data, pi.data + pi.size)});
        return true;
    };
    for(int n = 0; n < n_frames; ++n)
    {
        auto p = picture(n);
        enc.attach_buffer(p.data(), p.size(), n);
        while(take(enc.encode()));
    }
    while(take(enc.flush()));
    RTF_ASSERT_EQUAL(r.video.size(), (size_t)n_frames);
    for(int n = 0; n < n_frames; ++n)
        RTF_ASSERT(r.video[n].key == (n % gop == 0));
    r.video_name = "h264";
    r.video_params = r_pipeline::build_video_codec_params("h264", enc.get_extradata(), 15.f);
}

// A clip made for the stream probe tests (no build has a software H.265 encoder to count on, or one that makes B-frames):
// 30 frames at 15 a second, a key frame every 15, an AUD before each frame.
void add_clip(recording& r, const string& name, const uint8_t* p, size_t size)
{
    const bool h265 = name == "h265";
    vector<pair<int, size_t>> nals;   // type, where its start code begins
    for(size_t i = 0; i + 4 < size; ++i)
        if(p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1)
            nals.push_back({h265 ? (p[i + 3] >> 1) & 0x3F : p[i + 3] & 0x1F, (i > 0 && p[i - 1] == 0) ? i - 1 : i});
    map<int, string> sets;
    for(size_t n = 0; n < nals.size(); ++n)
    {
        const auto type = nals[n].first;
        auto from = nals[n].second, to = (n + 1 < nals.size()) ? nals[n + 1].second : size;
        if(type == (h265 ? 35 : 9))
            r.video.push_back({T0 + (int64_t)r.video.size() * 1000 / 15, r.video.size() % 15 == 0, {}});
        r.video.back().data.insert(r.video.back().data.end(), p + from, p + to);
        auto body = from + (p[from + 2] == 1 ? 3 : 4);
        if((h265 ? (type >= 32 && type <= 34) : (type == 7 || type == 8)) && !sets.count(type))
            sets[type] = r_string_utils::to_base64(p + body, to - body);
    }
    RTF_ASSERT_EQUAL(r.video.size(), (size_t)30);
    r.video_name = name;
    r.video_params = h265 ? "sprop-vps=" + sets[32] + ", sprop-sps=" + sets[33] + ", sprop-pps=" + sets[34] + ", sc_framerate=15"
                          : "sprop-parameter-sets=" + sets[7] + "," + sets[8] + ", sc_framerate=15";
}

// AAC, 64 ms a packet: silence, and a tone 200 ms long from each of the given times.
void add_audio(recording& r, int64_t ms, const vector<int64_t>& tones)
{
    r_audio_encoder enc(AV_CODEC_ID_AAC, 64000, AUDIO_RATE, 1, AV_SAMPLE_FMT_FLTP);
    const int n = enc.get_frame_size();
    auto take = [&](r_codec_state s) {
        if(s != R_CODEC_STATE_HAS_OUTPUT)
            return false;
        auto pi = enc.get();
        if(pi.pts >= 0)
            r.audio.push_back({T0 + pi.pts * 1000 / AUDIO_RATE, true, bytes(pi.data, pi.data + pi.size)});
        return true;
    };
    for(int64_t at = 0; at * 1000 / AUDIO_RATE < ms; at += n)
    {
        vector<float> pcm(n);
        for(int i = 0; i < n; ++i)
            for(auto t : tones)
                if((at + i) * 1000 / AUDIO_RATE >= t && (at + i) * 1000 / AUDIO_RATE < t + 200)
                    pcm[i] = 0.6f * (float)sin((at + i) * 2 * 3.14159265 * 1000 / AUDIO_RATE);
        enc.attach_buffer((const uint8_t*)pcm.data(), pcm.size() * sizeof(float), at);
        take(enc.encode());
    }
    while(take(enc.flush()));
    r.audio_params = r_pipeline::build_audio_codec_params(enc.get_extradata(), AUDIO_RATE, 1);
}

// G.711, 20 ms a packet, with tones as above.
void add_g711(recording& r, int64_t ms, const vector<int64_t>& tones)
{
    auto mulaw = [](int s) {
        const int sign = s < 0 ? 0x80 : 0;
        s = (min)(abs(s), 32635) + 132;
        int exponent = 7;
        while(exponent > 0 && !(s & (0x80 << exponent)))
            --exponent;
        return (uint8_t)~(sign | exponent << 4 | ((s >> (exponent + 3)) & 15));
    };
    for(int64_t at = 0; at < ms; at += 20)
    {
        bytes packet(160, mulaw(0));
        for(int i = 0; i < 160; ++i)
            for(auto t : tones)
                if(at + i / 8 >= t && at + i / 8 < t + 200)
                    packet[i] = mulaw((int)(20000 * sin((at * 8 + i) * 2 * 3.14159265 * 1000 / 8000)));
        r.audio.push_back({T0 + at, true, packet});
    }
    r.audio_name = "pcmu";
    r.audio_params = "sc_audio_rate=8000, sc_audio_channels=1";
}

// The same, recorded so much later.
recording later(recording r, int64_t ms)
{
    for(auto list : {&r.video, &r.audio})
        for(auto& f : *list)
            f.ts += ms;
    return r;
}

void add_to(r_storage_file& sf, const recording& r);

void store(const vector<recording>& pieces)
{
    filesystem::remove_all(DIR);
    filesystem::create_directories(DIR);
    r_storage_file::allocate(REC, 1024 * 1024, 16);
    r_storage_file sf(REC);
    for(auto& r : pieces)
        add_to(sf, r);
}

void store(const recording& r) { store(vector<recording>{r}); }

void add_to(r_storage_file& sf, const recording& r)
{
    auto v = sf.create_write_context(r.video_name, r_nullable<string>(r.video_params), R_STORAGE_MEDIA_TYPE_VIDEO);
    for(auto& f : r.video)
        sf.write_frame(v, R_STORAGE_MEDIA_TYPE_VIDEO, f.data.data(), f.data.size(), f.key, f.ts, f.ts - T0);
    if(r.audio.empty())
        return;
    auto a = sf.create_write_context(r.audio_name, r_nullable<string>(r.audio_params), R_STORAGE_MEDIA_TYPE_AUDIO);
    for(auto& f : r.audio)
        sf.write_frame(a, R_STORAGE_MEDIA_TYPE_AUDIO, f.data.data(), f.data.size(), f.key, f.ts, f.ts - T0);
}

struct clip
{
    string codec;
    vector<frame> video, audio;
    string video_params, audio_params;
    bool has_audio = false;   // in any of the answers
};

// The stored recording from start to end (ms after T0), transcoded in windows as the cloud plugin asks for them: each
// starts 1 ms after the last frame of the answer before it.
clip transcode(int64_t start, int64_t end, int64_t window, const string& codec = "h264", const string& encoder_tune = "zerolatency")
{
    r_transcode_session s;
    s.encoder_tune = encoder_tune;
    s.output_width = W;
    s.output_height = H;
    s.bitrate = 2000000;
    s.framerate_num = 30;
    s.framerate_den = 1;
    s.output_codec_name = codec;
    s.target_audio_sample_rate = OUT_RATE;
    s.target_audio_channels = 2;

    clip c;
    c.codec = codec;
    r_storage_file_reader reader(REC);
    for(int64_t from = T0 + start, last = T0 + end; from < last;)
    {
        auto to = (min)(from + window, last);
        auto answer = reader.query(R_STORAGE_MEDIA_TYPE_ALL, from, to);
        uint32_t version = 0;
        auto in = r_blob_tree::deserialize(answer.data(), answer.size(), version);
        if(!in.has_key("frames"))
        {
            from = to;
            continue;
        }
        auto out = s.transcode(in, from, []() {});
        int64_t newest = 0;
        for(size_t i = 0; out.has_key("frames") && i < out["frames"].size(); ++i)
        {
            auto& f = out["frames"][i];
            RTF_ASSERT(f["ts"].get_value<int64_t>() >= newest);   // in the order of their times
            newest = f["ts"].get_value<int64_t>();
            const bool is_video = f["stream_id"].get_value<int>() == R_STORAGE_MEDIA_TYPE_VIDEO;
            // No picture from before the window, but for the rounding to 1/30 s.
            RTF_ASSERT(!is_video || newest >= from - 17);
            auto& to_list = is_video ? c.video : c.audio;
            to_list.push_back({newest, f["key"].get_string() == "true", f["data"].get_blob()});
        }
        c.video_params = out["video_codec_parameters"].get_string();
        // H.265's are written with "," between them, and read with ", ".
        if(codec == "h265")
            for(size_t at = 0; (at = c.video_params.find(",s", at)) != string::npos; at += 2)
                c.video_params.insert(at + 1, " ");
        const bool sound = out["has_audio"].get_string() == "true";
        RTF_ASSERT(out.has_key("audio_codec_name") == sound && out.has_key("audio_codec_parameters") == sound);
        c.has_audio = c.has_audio || sound;
        if(sound)
            c.audio_params = out["audio_codec_parameters"].get_string();
        from = (newest + 1 > from) ? newest + 1 : to;
    }
    return c;
}

// The pictures a player that starts at the first of these frames gets, each with its time: they are shown in order, one
// for each frame.
vector<pair<int64_t, bytes>> pictures(const string& name, const string& params, const vector<frame>& frames)
{
    r_video_decoder dec(encoding_to_av_codec_id(name));
    auto ed = r_pipeline::get_video_codec_extradata(name, params);
    if(!ed.empty())
        dec.set_extradata(ed);
    vector<pair<int64_t, bytes>> out;
    auto take = [&](r_codec_state s) {
        if(s != R_CODEC_STATE_HAS_OUTPUT && s != R_CODEC_STATE_AGAIN_HAS_OUTPUT)
            return false;
        RTF_ASSERT(out.size() < frames.size());
        out.push_back({frames[out.size()].ts, *dec.get(AV_PIX_FMT_YUV420P, W, H, 1)});
        return true;
    };
    for(auto& f : frames)
    {
        dec.attach_buffer(f.data.data(), f.data.size());
        while(take(dec.decode()));
    }
    while(take(dec.flush()));
    return out;
}

const double ALIKE = 0.1;

double difference(const bytes& a, const bytes& b)
{
    int64_t sum = 0;
    for(int i = 0; i < W * H; ++i)
        sum += abs((int)a[i] - (int)b[i]);
    return (double)sum / (W * H);
}

// Whether this picture is the one recorded at a time in [from, to]: none of the others looks more like it. Some pictures
// of the clips are the same as the one before, or nearly: OpenH264 leaves out a change as small as 0.2, and what it shows is
// then up to 0.05 closer to the one before.
bool recorded_in(const bytes& p, int64_t from, int64_t to, const vector<pair<int64_t, bytes>>& recorded)
{
    double best = 1e9, there = 1e9;
    for(auto& r : recorded)
    {
        auto d = difference(p, r.second);
        best = (min)(best, d);
        if(r.first >= from && r.first <= to)
            there = (min)(there, d);
    }
    return best < 6.0 && there <= best + ALIKE;
}

// When each tone begins, in ms after T0, for a player that starts at the first of these packets.
vector<int64_t> tones_at(const string& params, const vector<frame>& frames, int rate, int channels)
{
    r_audio_decoder dec(AV_CODEC_ID_AAC);
    dec.set_extradata(r_pipeline::get_audio_codec_extradata(params));
    vector<float> pcm;
    for(auto& f : frames)
    {
        dec.attach_buffer(f.data.data(), f.data.size());
        auto s = dec.decode();
        if(s != R_CODEC_STATE_HAS_OUTPUT && s != R_CODEC_STATE_AGAIN_HAS_OUTPUT)
            continue;
        // Its packets are played one after another, but for one that begins well after the last ended.
        auto begins = (size_t)((f.ts - frames[0].ts) * rate / 1000);
        if(begins > pcm.size() + rate / 10)
            pcm.resize(begins, 0.f);
        auto got = dec.get(AV_SAMPLE_FMT_FLTP, rate, channels);
        auto n = got->size() / sizeof(float) / channels;   // the first channel comes first
        pcm.insert(pcm.end(), (const float*)got->data(), (const float*)got->data() + n);
    }
    vector<int64_t> out;
    size_t quiet = rate;
    for(size_t i = 0; i < pcm.size(); ++i)
    {
        if(fabs(pcm[i]) < 0.2f)
        {
            ++quiet;
            continue;
        }
        if(quiet > (size_t)rate / 10)
            out.push_back(frames[0].ts - T0 + (int64_t)i * 1000 / rate);
        quiet = 0;
    }
    return out;
}

// A clip that plays from its first frame, shows what was recorded at each time, and begins at `begins`. slack: how far from
// its time a picture may be shown, besides the rounding to 1/30 s.
void check_pictures(const recording& r, const clip& c, int64_t begins, int64_t ends, int64_t slack = 0)
{
    RTF_ASSERT(!c.video.empty());
    RTF_ASSERT(c.video[0].key);
    RTF_ASSERT_EQUAL(c.video[0].ts - T0, begins);

    auto recorded = pictures(r.video_name, r.video_params, r.video);
    RTF_ASSERT_EQUAL(recorded.size(), r.video.size());
    auto shown = pictures(c.codec, c.video_params, c.video);
    RTF_ASSERT_EQUAL(shown.size(), c.video.size());
    RTF_ASSERT(recorded_in(shown[0].second, T0 + begins, T0 + begins, recorded));

    int64_t last = -1;
    for(auto& s : shown)
    {
        RTF_ASSERT(s.first > last);
        last = s.first;
        // A picture is shown until the next one, 66 or 67 ms later.
        RTF_ASSERT(recorded_in(s.second, s.first - 67 - slack, s.first + 17 + slack, recorded));
    }
    RTF_ASSERT(last - T0 <= ends && last - T0 >= ends - 134);
}

// Whether H.265 can be encoded here. FFmpeg can list an encoder for it that needs a graphics card there is none of.
bool encodes_h265()
{
    try
    {
        r_video_encoder enc(AV_CODEC_ID_HEVC, 2000000, W, H, AVRational{30, 1}, AV_PIX_FMT_YUV420P, 0, 30,
                            AV_PROFILE_HEVC_MAIN, 120, "", "", r_find_best_hw_accel_encoder(AV_CODEC_ID_HEVC));
        return true;
    }
    catch(const exception&) { return false; }
}

// A converted export of the recording's first `end` ms, asked for in pieces like the recorder's. Returns how many of them
// couldn't be converted.
size_t export_in_pieces(int64_t end, int64_t piece)
{
    size_t failed = 0;
    r_converted_export e(DIR, "clip.mp4", W, H, 2000000, 20, 1, "h264");
    r_storage_file_reader reader(REC);
    for(int64_t from = 0; from < end; from += piece)
    {
        auto answer = reader.query(R_STORAGE_MEDIA_TYPE_ALL, T0 + from, T0 + from + piece);
        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(answer.data(), answer.size(), version);
        if(!bt.has_key("frames"))
            continue;
        try { e.add(bt, T0 + from, []() {}); }
        catch(const exception&) { ++failed; }
    }
    e.finish();
    return failed;
}

// The file holds each of these pictures once, as it was recorded, at the time it was recorded at, counted from `begins`.
void check_export(const vector<pair<int64_t, bytes>>& recorded, int64_t begins, bool with_sound)
{
    r_demuxer d(DIR + "/clip.mp4");
    const auto v = d.get_video_stream_index();
    const auto tb = d.get_stream_info(v).time_base;
    vector<frame> out;
    size_t sounds = 0;
    while(d.read_frame())
    {
        auto f = d.get_frame_info();
        if(f.index == v)
            out.push_back({(int64_t)llround((double)f.pts * 1000.0 * tb.num / tb.den), f.key, bytes(f.data, f.data + f.size)});
        else
            ++sounds;
    }
    RTF_ASSERT_EQUAL(out.size(), recorded.size());
    RTF_ASSERT(out[0].key && (with_sound ? sounds > 100 : sounds == 0));
    const auto ed = d.get_extradata(v);
    r_video_decoder dec(AV_CODEC_ID_H264);
    dec.set_extradata(ed);
    size_t n = 0;
    auto take = [&](r_codec_state s) {
        if(s != R_CODEC_STATE_HAS_OUTPUT && s != R_CODEC_STATE_AGAIN_HAS_OUTPUT)
            return false;
        RTF_ASSERT(n < recorded.size());
        RTF_ASSERT(difference(*dec.get(AV_PIX_FMT_YUV420P, W, H, 1), recorded[n].second) < 6.0);
        RTF_ASSERT(llabs(out[n].ts - (recorded[n].first - begins)) <= 1);
        ++n;
        return true;
    };
    for(auto& f : out)
    {
        dec.attach_buffer(f.data.data(), f.data.size());
        while(take(dec.decode()));
    }
    while(take(dec.flush()));
    RTF_ASSERT_EQUAL(n, recorded.size());
}

struct cleanup { ~cleanup() { error_code ec; filesystem::remove_all(DIR, ec); } };

}

void test_r_transcode_session::test_a_start_between_key_frames_begins_with_a_key_frame()
{
    // A key frame every 4 s, and a start 2.6 s after one.
    cleanup after;
    recording r;
    add_h264(r, 120, 60);
    store(r);
    check_pictures(r, transcode(2600, 7000, 10000), 2600, 7000);
}

void test_r_transcode_session::test_h265_a_start_between_key_frames_begins_with_a_key_frame()
{
    cleanup after;
    recording r;
    add_clip(r, "h265", sp_h265_b0_h265, sp_h265_b0_h265_len);
    store(r);
    check_pictures(r, transcode(600, 1900, 10000), 600, 1900);
}

void test_r_transcode_session::test_b_frames_keep_every_picture_in_order()
{
    // Two of every three pictures come out of the decoder before one that was recorded ahead of them.
    cleanup after;
    const vector<tuple<string, const uint8_t*, size_t>> clips = {
        make_tuple(string("h264"), sp_h264_b_h264, (size_t)sp_h264_b_h264_len),
        make_tuple(string("h265"), sp_h265_b2_h265, (size_t)sp_h265_b2_h265_len)};
    for(auto& clip_data : clips)
    {
        recording r;
        add_clip(r, get<0>(clip_data), get<1>(clip_data), get<2>(clip_data));
        store(r);
        check_pictures(r, transcode(0, 1950, 10000), 0, 1950);

        // Where a window ends between a picture and the two that are shown ahead of it, those three change places.
        auto c = transcode(0, 1950, 700);
        check_pictures(r, c, 0, 1950, 134);

        // Every recorded picture is in the clip, but for those the encoder still held at the end.
        size_t kept = 0;
        auto recorded = pictures(r.video_name, r.video_params, r.video);
        auto shown = pictures("h264", c.video_params, c.video);
        for(auto& k : recorded)
            for(auto& s : shown)
                if(llabs(s.first - k.first) <= 134 && recorded_in(s.second, k.first, k.first, recorded))
                {
                    ++kept;
                    break;
                }
        RTF_ASSERT(kept >= 27);
    }
}

void test_r_transcode_session::test_a_start_on_a_key_frame()
{
    cleanup after;
    recording r;
    add_h264(r, 120, 60);
    store(r);
    check_pictures(r, transcode(4000, 7000, 10000), 4000, 7000);
}

void test_r_transcode_session::test_a_start_before_the_first_recorded_frame()
{
    cleanup after;
    recording r;
    add_h264(r, 60, 60);
    store(r);
    check_pictures(r, transcode(-5000, 3000, 10000), 0, 3000);
}

void test_r_transcode_session::test_windows_join_up_with_sound_in_step()
{
    cleanup after;
    recording r;
    add_h264(r, 300, 60);
    add_audio(r, 20000, {4000, 11000, 18000});
    store(r);

    // Ten windows, few of them starting at a key frame.
    auto c = transcode(2600, 19500, 1700);

    auto recorded = tones_at(r.audio_params, r.audio, AUDIO_RATE, 1);
    auto heard = tones_at(c.audio_params, c.audio, OUT_RATE, 2);
    RTF_ASSERT_EQUAL(recorded.size(), (size_t)3);
    RTF_ASSERT_EQUAL(heard.size(), (size_t)3);
    for(size_t i = 0; i < 3; ++i)
        RTF_ASSERT(llabs(heard[i] - recorded[i]) <= 40);
    // It begins with the first sound recorded in it, not with the encoder's silence before that.
    auto first = find_if(r.audio.begin(), r.audio.end(), [](const frame& f) { return f.ts >= T0 + 2600; });
    RTF_ASSERT_EQUAL(c.audio[0].ts, first->ts);
    check_pictures(r, c, 2600, 19500);
}

void test_r_transcode_session::test_the_sound_between_two_windows()
{
    // The last picture before 3 s is recorded at 2985 ms, and shown at 3000: the next window begins at 3001. The sound
    // recorded at 3000 is in the clip all the same, so what follows isn't heard too early.
    cleanup after;
    recording r;
    add_h264(r, 90, 60);
    add_audio(r, 6000, {4000});
    r.video[44].ts = T0 + 2985;
    for(auto& f : r.audio)
        f.ts += 56;   // 47 packets of 64 ms, and 56 ms: 3000
    RTF_ASSERT(count_if(r.audio.begin(), r.audio.end(), [](const frame& f) { return f.ts == T0 + 3000; }) == 1);
    store(r);
    auto c = transcode(0, 5900, 3000);
    RTF_ASSERT(count_if(c.video.begin(), c.video.end(), [](const frame& f) { return f.ts == T0 + 3000; }) == 1);
    auto heard = tones_at(c.audio_params, c.audio, OUT_RATE, 2);
    RTF_ASSERT_EQUAL(heard.size(), (size_t)1);
    RTF_ASSERT(llabs(heard[0] - 4056) <= 30);
}

void test_r_transcode_session::test_an_encoder_that_holds_pictures_back()
{
    // As graphics cards do. Without its low-delay setting libx264 holds about 40 pictures, more than a short window here
    // has, and libx265 about 20.
    cleanup after;
    recording r;
    add_h264(r, 120, 60);
    add_audio(r, 8000, {4000, 6000});
    store(r);
    for(auto& w : vector<pair<string, int64_t>>{{"h264", 1000}, {"h264", 10000}, {"h265", 1000}, {"h265", 10000}})
    {
        if(w.first == "h265" && !encodes_h265())
        {
            printf("Without H.265: no encoder for it opens here.\n");
            break;
        }
        auto c = transcode(2600, 7000, w.second, w.first, "");
        check_pictures(r, c, 2600, 7000);
        auto heard = tones_at(c.audio_params, c.audio, OUT_RATE, 2);
        RTF_ASSERT_EQUAL(heard.size(), (size_t)2);
        RTF_ASSERT(llabs(heard[0] - 4000) <= 40 && llabs(heard[1] - 6000) <= 40);
        // None missing on the way either: 30 a second.
        RTF_ASSERT(c.video.size() >= 128);
    }
}

void test_r_transcode_session::test_a_gap_in_the_recording()
{
    // The camera was away from 5 s to 8 s: its last picture holds until it is back, and what follows still plays, with its
    // sound in step. What was heard as it went isn't heard again when it is back.
    cleanup after;
    recording r;
    add_h264(r, 180, 60);
    add_audio(r, 12000, {4000, 4900, 6000, 10000});
    r.video.erase(r.video.begin() + 75, r.video.begin() + 120);
    r.audio.erase(remove_if(r.audio.begin(), r.audio.end(), [](const frame& f) { return f.ts >= T0 + 5000 && f.ts < T0 + 8000; }), r.audio.end());
    store(r);
    auto c = transcode(2600, 11000, 3000);
    auto heard = tones_at(c.audio_params, c.audio, OUT_RATE, 2);
    RTF_ASSERT_EQUAL(heard.size(), (size_t)3);
    RTF_ASSERT(llabs(heard[0] - 4000) <= 40 && llabs(heard[1] - 4900) <= 40 && llabs(heard[2] - 10000) <= 40);
    for(auto& f : c.audio)
        RTF_ASSERT(f.ts - T0 < 5000 + 64 || f.ts - T0 >= 8000 - 64);
    RTF_ASSERT(!c.video.empty() && c.video[0].key);
    auto recorded = pictures(r.video_name, r.video_params, r.video);
    auto shown = pictures("h264", c.video_params, c.video);
    RTF_ASSERT_EQUAL(shown.size(), c.video.size());
    for(auto& s : shown)
    {
        auto t = s.first - T0;
        RTF_ASSERT(recorded_in(s.second, s.first - 67, s.first + 17, recorded) ||
                   (t > 4933 && t < 8000 && recorded_in(s.second, T0 + 4900, T0 + 4950, recorded)));
    }
}

void test_r_transcode_session::test_sound_that_cant_be_converted_costs_no_picture()
{
    // A codec there's no decoder for, AAC whose decoder can't be opened, and sound that only begins later: whether there is
    // any is settled where the pictures begin. The log says so once.
    cleanup after;
    struct listener { ~listener() { r_logger::clear_log_callback(); } } listens;
    int said = 0;
    r_logger::set_log_callback([&](r_logger::LOG_LEVEL, const string& msg) { said += msg.find("Without the recording's sound") != string::npos; });
    recording good, strange, broken, late;
    add_h264(good, 60, 15);
    add_audio(good, 4000, {1000, 3000});
    strange = broken = late = good;
    strange.audio_name = "strange";
    broken.audio_params = r_pipeline::build_audio_codec_params(bytes{0xff, 0xff}, AUDIO_RATE, 1);
    late.audio.erase(remove_if(late.audio.begin(), late.audio.end(), [](const frame& f) { return f.ts < T0 + 2000; }), late.audio.end());
    for(auto& t : vector<pair<recording, int64_t>>{{strange, 4000}, {strange, 700}, {broken, 4000}, {broken, 700}, {late, 700}})
    {
        store(t.first);
        auto c = transcode(0, 3900, t.second);
        check_pictures(t.first, c, 0, 3900);
        RTF_ASSERT(c.audio.empty() && !c.has_audio);
        RTF_ASSERT_EQUAL(exchange(said, 0), 1);
    }
}

void test_r_transcode_session::test_sound_after_the_cameras_clock_went_back()
{
    // At 6 s the clock of the camera's sound goes back by 4 s. The 200 packets it sends until it is there again are stored
    // 1 ms apart: 4 s of sound in 0.2 s. What follows is heard at its own time all the same, and what was too much isn't.
    cleanup after;
    recording r, more;
    add_h264(r, 180, 60);
    add_g711(r, 12000, {5000, 8000, 11000});
    add_g711(more, 4000, {2000});
    r.audio.erase(remove_if(r.audio.begin(), r.audio.end(), [](const frame& f) { return f.ts >= T0 + 6000 && f.ts < T0 + 6200; }), r.audio.end());
    const auto back = find_if(r.audio.begin(), r.audio.end(), [](const frame& f) { return f.ts >= T0 + 6200; });
    for(size_t i = 0; i < more.audio.size(); ++i)
        more.audio[i].ts = T0 + 5981 + (int64_t)i;
    r.audio.insert(back, more.audio.begin(), more.audio.end());
    store(r);
    // In one piece, in the cloud plugin's pieces, and with pieces that end where the clock went back.
    for(auto window : {11900, 3000, 610})
    {
        auto c = transcode(0, 11900, window);
        check_pictures(r, c, 0, 11900);
        auto heard = tones_at(c.audio_params, c.audio, OUT_RATE, 2);
        RTF_ASSERT_EQUAL(heard.size(), (size_t)3);
        RTF_ASSERT(llabs(heard[0] - 5000) <= 40 && llabs(heard[1] - 8000) <= 40 && llabs(heard[2] - 11000) <= 40);
        RTF_ASSERT(c.audio.back().ts - T0 <= 11900);
    }
}

void test_r_transcode_session::test_the_codec_changes_on_the_way()
{
    // A camera that went on with its other stream, and back: H.265, H.264, H.265, with a second between them and other
    // sound in the middle.
    cleanup after;
    recording first, second;
    add_clip(first, "h265", sp_h265_b0_h265, sp_h265_b0_h265_len);
    add_audio(first, 2000, {1000});
    add_h264(second, 30, 15);
    add_g711(second, 2000, {1000});
    const vector<recording> pieces = {first, later(second, 3000), later(first, 6000)};
    store(pieces);
    vector<pair<int64_t, bytes>> recorded;
    for(auto& r : pieces)
        for(auto& p : pictures(r.video_name, r.video_params, r.video))
            recorded.push_back(p);
    RTF_ASSERT_EQUAL(recorded.size(), (size_t)90);

    // One window over all of it, many small ones, and a start in the middle piece.
    for(auto& w : vector<pair<int64_t, int64_t>>{{0, 10000}, {0, 700}, {600, 2900}, {3000, 1100}, {4200, 10000}})
    {
        auto c = transcode(w.first, 7950, w.second);
        RTF_ASSERT(!c.video.empty() && c.video[0].key);
        RTF_ASSERT_EQUAL(c.video[0].ts - T0, w.first);
        auto shown = pictures("h264", c.video_params, c.video);
        RTF_ASSERT_EQUAL(shown.size(), c.video.size());
        for(auto& s : shown)
        {
            // Between the pieces, the last picture before holds.
            const auto t = s.first - T0;
            const int64_t held = (t > 1933 && t < 3000) ? 1933 : (t > 4933 && t < 6000) ? 4933 : t;
            RTF_ASSERT(recorded_in(s.second, T0 + held - 67, T0 + held + 17, recorded));
        }
        RTF_ASSERT(shown.back().first - T0 >= 7950 - 134);
        // None missing where there's a recording: 30 a second.
        for(int64_t begins : {0, 3000, 6000})
        {
            const auto from = (max)(begins, w.first), to = begins + 1933;
            const auto n = count_if(shown.begin(), shown.end(), [&](const pair<int64_t, bytes>& p) { return p.first - T0 >= from && p.first - T0 <= to; });
            RTF_ASSERT(from >= to || n >= (to - from) * 30 / 1000 - 1);
        }

        vector<int64_t> tones;
        for(auto t : {1000, 4000, 7000})
            if(t >= w.first)
                tones.push_back(t);
        auto heard = tones_at(c.audio_params, c.audio, OUT_RATE, 2);
        RTF_ASSERT_EQUAL(heard.size(), tones.size());
        for(size_t i = 0; i < tones.size(); ++i)
            RTF_ASSERT(llabs(heard[i] - tones[i]) <= 40);
    }
}

void test_r_transcode_session::test_a_change_keeps_the_last_pictures_before_it()
{
    // With B-frames a decoder holds its last pictures back until it's told there are no more.
    cleanup after;
    recording first, second;
    add_clip(first, "h265", sp_h265_b2_h265, sp_h265_b2_h265_len);
    first.video.resize(26);   // the last picture is unlike the one before
    add_h264(second, 30, 15);
    store({first, later(second, 3000)});
    auto before = pictures(first.video_name, first.video_params, first.video);
    auto c = transcode(0, 4950, 10000);
    auto shown = pictures("h264", c.video_params, c.video);
    RTF_ASSERT_EQUAL(shown.size(), c.video.size());
    // The very last one is what holds until the recording goes on.
    const auto& last = before.back().second;
    RTF_ASSERT(difference(last, before[before.size() - 2].second) > 0.5);
    size_t held = 0;
    for(auto& s : shown)
    {
        if(s.first - T0 < 1700 || s.first - T0 >= 2990)
            continue;
        ++held;
        RTF_ASSERT(difference(s.second, last) < difference(s.second, before[before.size() - 2].second));
    }
    RTF_ASSERT(held >= 37);
}

void test_r_transcode_session::test_a_piece_that_cant_be_decoded_costs_no_other()
{
    // The middle piece is of a codec there's no decoder for.
    cleanup after;
    recording r;
    add_h264(r, 30, 15);
    auto strange = later(r, 3000);
    strange.video_name = "strange";
    const vector<recording> pieces = {r, strange, later(r, 6000)};
    store(pieces);

    r_transcode_session s;
    s.output_width = W;
    s.output_height = H;
    s.bitrate = 2000000;
    s.framerate_num = 15;
    s.framerate_den = 1;
    s.output_codec_name = "h264";
    r_storage_file_reader reader(REC);
    auto window = [&](int64_t from, int64_t to) {
        auto answer = reader.query(R_STORAGE_MEDIA_TYPE_ALL, T0 + from, T0 + to);
        uint32_t version = 0;
        auto in = r_blob_tree::deserialize(answer.data(), answer.size(), version);
        auto out = s.transcode(in, T0 + from, []() {});
        return out.has_key("frames") ? out["frames"].size() : (size_t)0;
    };
    RTF_ASSERT_EQUAL(window(0, 1950), (size_t)30);
    RTF_ASSERT_THROWS(window(2900, 4000), std::exception);
    RTF_ASSERT_THROWS(window(4000, 4950), std::exception);
    // The last picture from before holds until the recording can be decoded again.
    RTF_ASSERT(window(6000, 7950) >= 30);
}

void test_r_transcode_session::test_a_streams_input_changes_on_the_way()
{
    // The same change in a recording that is being played over SRT: one output, with every picture from either side in it.
    cleanup after;
    filesystem::create_directories(DIR);
    recording first, second;
    add_h264(first, 30, 15, 2);
    const auto before = pictures(first.video_name, first.video_params, first.video);
    RTF_ASSERT_EQUAL(before.size(), (size_t)30);
    add_clip(second, "h265", sp_h265_b0_h265, sp_h265_b0_h265_len);
    second = later(second, 3000);
    const auto path = DIR + "/out.ts";
    {
        auto input = [](const recording& r) { return r_pipeline::get_video_codec_extradata(r.video_name, r.video_params); };
        r_transcoder t(path, "mpegts", AV_CODEC_ID_H264, input(first), {1, 1000}, W, H, {15, 1}, 2000000, 2000000, 2000000, false);
        t.start();
        for(auto& f : first.video)
            t.write_frame(f.data.data(), f.data.size(), f.ts - T0);
        t.set_input(AV_CODEC_ID_HEVC, input(second));
        for(auto& f : second.video)
            t.write_frame(f.data.data(), f.data.size(), f.ts - T0);
        this_thread::sleep_for(chrono::seconds(2));   // stop() doesn't wait for what's queued
        RTF_ASSERT(!t.failed());
        t.stop();
    }

    vector<frame> out;
    r_demuxer d(path);
    const auto v = d.get_video_stream_index();
    while(d.read_frame())
    {
        auto f = d.get_frame_info();
        if(f.index == v)
            out.push_back({(int64_t)out.size(), f.key, bytes(f.data, f.data + f.size)});
    }
    auto shown = pictures("h264", "", out);

    // In order: how many of a piece's pictures are found from `at` on.
    size_t at = 0;
    auto found = [&](const recording& r) {
        size_t n = 0;
        for(auto& p : pictures(r.video_name, r.video_params, r.video))
        {
            auto i = at;
            while(i < shown.size() && difference(shown[i].second, p.second) > 2.0)
                ++i;
            if(i < shown.size())
            {
                ++n;
                at = i;
            }
        }
        return n;
    };
    RTF_ASSERT(found(first) >= before.size() - 1);
    RTF_ASSERT(any_of(shown.begin(), shown.end(), [&](const pair<int64_t, bytes>& s) { return difference(s.second, before.back().second) < 0.5; }));
    // The decoder may still hold a few at the end.
    RTF_ASSERT(found(second) >= 30 - thread::hardware_concurrency() && at > before.size());
}

void test_r_transcode_session::test_what_a_copied_export_holds()
{
    cleanup after;
    recording small, other;
    add_h264(small, 30, 15);
    add_clip(other, "h264", sp_h264_b_h264, sp_h264_b_h264_len);   // another encoder's: other parameter sets

    auto asked = [](const vector<recording>& pieces) {   // how many answers and frames a copy takes before one it can't hold
        store(pieces);
        r_storage_file_reader reader(REC);
        r_copied_format f;
        int n = 0;
        for(int64_t from = 0; from < 9000; from += 3000)
        {
            auto answer = reader.query(R_STORAGE_MEDIA_TYPE_ALL, T0 + from, T0 + from + 3000);
            uint32_t version = 0;
            auto bt = r_blob_tree::deserialize(answer.data(), answer.size(), version);
            if(!bt.has_key("frames"))
                continue;
            if(!f.holds(bt))
                return n;
            ++n;
            for(size_t i = 0; i < bt["frames"].size(); ++i, ++n)
                if(!f.holds(bt["frames"][i]))
                    return n;
        }
        return -1;   // all of it
    };

    // The camera connected again: another measured frame rate, and nothing a decoder would notice.
    auto again = later(small, 3000);
    again.video_params = small.video_params.substr(0, small.video_params.find("sc_framerate")) + "sc_framerate=14.71";
    RTF_ASSERT_EQUAL(asked({small, again}), -1);
    // Parameters that aren't in the recording.
    auto unknown = later(small, 3000);
    unknown.video_params = "sc_framerate=15";
    RTF_ASSERT_EQUAL(asked({small, unknown, later(small, 6000)}), -1);
    // Another stream of the same codec, another codec, other sound.
    RTF_ASSERT_EQUAL(asked({small, later(other, 3000)}), 31);
    recording h265;
    add_clip(h265, "h265", sp_h265_b0_h265, sp_h265_b0_h265_len);
    RTF_ASSERT_EQUAL(asked({small, later(h265, 3000)}), 31);
    auto with_aac = small, with_g711 = later(small, 3000);
    add_audio(with_aac, 2000, {1000});
    recording sound;
    add_g711(sound, 2000, {1000});
    with_g711.audio = later(sound, 3000).audio;
    with_g711.audio_name = sound.audio_name;
    with_g711.audio_params = sound.audio_params;
    RTF_ASSERT(asked({with_aac, with_g711}) > 31);

    // What to convert to: the largest picture and the highest rate, from either side of the change.
    r_copied_format f;
    store(vector<recording>{small, later(h265, 3000)});
    r_storage_file_reader reader(REC);
    auto answer = reader.query(R_STORAGE_MEDIA_TYPE_ALL, T0, T0 + 6000);
    uint32_t version = 0;
    auto bt = r_blob_tree::deserialize(answer.data(), answer.size(), version);
    f.holds(bt);
    for(size_t i = 0; i < bt["frames"].size(); ++i)
        f.holds(bt["frames"][i]);
    RTF_ASSERT_EQUAL((int)f.width(), W);
    RTF_ASSERT_EQUAL((int)f.height(), H);
    RTF_ASSERT(f.framerate() > 14.9f && f.framerate() < 15.1f);

    RTF_ASSERT_EQUAL(export_bitrate(640, 360, 15.f), 1000000u);
    RTF_ASSERT_EQUAL(export_bitrate(2560, 1440, 20.f), 7372800u);
    RTF_ASSERT_EQUAL(export_bitrate(3840, 2160, 30.f), 12000000u);
}

void test_r_transcode_session::test_a_converted_export_keeps_every_picture_at_its_time()
{
    // Two formats with a second between them, at 15 pictures a second where 20 are asked for, in pieces that begin
    // anywhere, one of them exactly at the change: a file with each picture once, at the time it was recorded at.
    cleanup after;
    recording first, second;
    add_clip(first, "h265", sp_h265_b0_h265, sp_h265_b0_h265_len);
    add_audio(first, 2000, {1000});
    add_h264(second, 30, 15, 2);
    add_g711(second, 2000, {1000});
    for(bool b_frames_first : {false, true})
    for(int64_t piece : {10000, 3000, 1300, 700})
    {
        const auto pieces = b_frames_first ? vector<recording>{second, later(first, 3000)} : vector<recording>{first, later(second, 3000)};
        store(pieces);
        vector<pair<int64_t, bytes>> recorded;
        for(auto& r : pieces)
            for(auto& p : pictures(r.video_name, r.video_params, r.video))
                recorded.push_back(p);
        RTF_ASSERT_EQUAL(export_in_pieces(6000, piece), (size_t)0);
        check_export(recorded, T0, true);
    }

    // Nothing recorded: no file, and it says so.
    bool threw = false;
    try
    {
        r_converted_export e(DIR, "none.mp4", W, H, 2000000, 20, 1, "h264");
        e.finish();
    }
    catch(const exception&) { threw = true; }
    RTF_ASSERT(threw && !filesystem::exists(DIR + "/none.mp4"));
}

void test_r_transcode_session::test_sound_that_begins_in_a_later_piece()
{
    // 2 s of pictures without sound, and from 3 s on pictures with sound and a tone at 4 s.
    cleanup after;
    for(bool g711 : {false, true})
    {
        recording quiet, loud;
        add_h264(quiet, 30, 15);
        add_h264(loud, 30, 15);
        if(g711)
            add_g711(loud, 2000, {1000});
        else
            add_audio(loud, 2000, {1000});
        store({quiet, later(loud, 3000)});

        // The export in pieces of 1.3 s up to `end`, told of the sound up to `until` (0: not asked).
        struct made { size_t pictures {0}; bool track {false}; vector<int64_t> tones; int64_t first_sound {-1}; };
        auto make = [&](int64_t end, int64_t until) {
            {
                r_converted_export e(DIR, "clip.mp4", W, H, 2000000, 20, 1, "h264");
                r_storage_file_reader reader(REC);
                for(int64_t from = 0; from < end; from += 1300)
                {
                    RTF_ASSERT_EQUAL(e.begun(), from > 0);
                    auto answer = reader.query(R_STORAGE_MEDIA_TYPE_ALL, T0 + from, T0 + (min)(from + 1300, end), false, 0, 0, {},
                                               (until > 0 && !e.begun()) ? T0 + until : 0);
                    uint32_t version = 0;
                    auto bt = r_blob_tree::deserialize(answer.data(), answer.size(), version);
                    if(bt.has_key("frames"))
                        e.add(bt, T0 + from, []() {});
                }
                e.finish();
            }
            made r;
            r_demuxer d(DIR + "/clip.mp4");
            // Without a sound track, there is nothing but the picture's (and asking for the sound's would throw).
            const auto v = d.get_video_stream_index(), a = d.get_stream_count() > 1 ? d.get_audio_stream_index() : -1;
            r.track = a >= 0;
            vector<frame> sound;
            while(d.read_frame())
            {
                auto f = d.get_frame_info();
                if(f.index == v)
                    ++r.pictures;
                else if(f.index == a)
                    sound.push_back({T0 + av_rescale_q(f.pts, d.get_stream_info(a).time_base, {1, 1000}), true, bytes(f.data, f.data + f.size)});
            }
            if(!sound.empty())
            {
                r.first_sound = sound[0].ts - T0;
                r.tones = tones_at(r_pipeline::build_audio_codec_params(d.get_extradata(a), OUT_RATE, 2), sound, OUT_RATE, 2);
            }
            return r;
        };

        auto r = make(6000, 6000);
        RTF_ASSERT_EQUAL(r.pictures, (size_t)60);
        RTF_ASSERT(r.track && r.first_sound >= 2900 && r.first_sound <= 3100);
        RTF_ASSERT(r.tones.size() == 1 && llabs(r.tones[0] - 4000) <= 60);

        // Sound that begins at the export's end isn't in it, and neither is a track.
        r = make(3000, 3000);
        RTF_ASSERT(!r.track && r.pictures == 30);
        // Not asked: as before this.
        r = make(6000, 0);
        RTF_ASSERT(!r.track && r.pictures == 60);
        // Told of, but never there: the pictures are all in the file.
        r = make(2600, 6000);
        RTF_ASSERT_EQUAL(r.pictures, (size_t)30);
    }
}

void test_r_transcode_session::test_an_export_keeps_what_was_converted_around_a_piece_that_failed()
{
    cleanup after;
    recording good;
    add_h264(good, 30, 15);
    auto strange = [&](int64_t ms) { auto r = later(good, ms); r.video_name = "strange"; return r; };   // no decoder for it
    auto check = [&](const vector<recording>& pieces, int64_t end, int64_t piece, size_t failed) {
        store(pieces);
        vector<pair<int64_t, bytes>> recorded;
        for(auto& r : pieces)
            if(r.video_name != "strange")
                for(auto& p : pictures(r.video_name, r.video_params, r.video))
                    recorded.push_back(p);
        RTF_ASSERT_EQUAL(export_in_pieces(end, piece), failed);
        check_export(recorded, T0, false);
    };
    check({good, strange(3000)}, 6000, 3000, 1);                       // the last piece
    check({good, strange(3000), later(good, 6000)}, 9000, 3000, 1);    // one in the middle
    // Partway: the change is inside a piece, and the next begins in what can't be decoded.
    check({good, later(good, 2500), strange(4500), later(good, 7000)}, 10000, 2500, 2);
    check({good, strange(2000), later(good, 4500)}, 7500, 2500, 2);    // the first piece
}

void test_r_transcode_session::test_an_export_begins_with_its_first_picture()
{
    // The recording begins just before a piece ends, and its sound a little later: the pictures are still waiting for
    // others when the first sound is ready.
    cleanup after;
    recording r;
    add_h264(r, 60, 15);
    add_audio(r, 4000, {1000});
    for(auto& f : r.audio)
        f.ts += 80;
    for(int64_t begins : {2750, 2800, 2850})
    {
        const auto shifted = later(r, begins);
        store(shifted);
        RTF_ASSERT_EQUAL(export_in_pieces(9000, 3000), (size_t)0);
        check_export(pictures(shifted.video_name, shifted.video_params, shifted.video), T0 + begins, true);
    }
}

void test_r_transcode_session::test_an_export_goes_on_where_a_piece_failed_in_a_group_of_pictures()
{
    // The second piece fails once, and the third begins at the same key frame: what was waiting for its turn is decoded
    // again there.
    cleanup after;
    recording r;
    add_h264(r, 60, 60);
    store(r);
    const auto recorded = pictures(r.video_name, r.video_params, r.video);
    for(int fails_at : {5, 18, 24, 30})
    {
        {
            r_converted_export e(DIR, "clip.mp4", W, H, 2000000, 20, 1, "h264");
            r_storage_file_reader reader(REC);
            for(int64_t from = 0; from < 4000; from += 1000)
            {
                auto answer = reader.query(R_STORAGE_MEDIA_TYPE_ALL, T0 + from, T0 + from + 1000);
                uint32_t version = 0;
                auto bt = r_blob_tree::deserialize(answer.data(), answer.size(), version);
                int seen = 0;
                bool failed = false;
                try { e.add(bt, T0 + from, [&]() { if(from == 1000 && ++seen == fails_at) throw runtime_error("once"); }); }
                catch(const exception&) { failed = true; }
                RTF_ASSERT(failed == (from == 1000));
            }
            e.finish();
        }
        check_export(recorded, T0, false);
    }
}
