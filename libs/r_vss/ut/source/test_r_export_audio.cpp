#include "test_r_export_audio.h"
#include "r_vss/r_export_audio.h"
#include "r_av/r_audio_encoder.h"
#include "r_av/r_muxer.h"
#include "r_av/r_demuxer.h"
#include "r_utils/r_file.h"
#include "r_utils/r_string_utils.h"
#include "r_av/r_audio_decoder.h"
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

using namespace r_vss;
using namespace r_utils;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_export_audio);

static const char* const TEST_DIR = "export_audio_dir";

void test_r_export_audio::setup()
{
    teardown();
    std::filesystem::create_directories(TEST_DIR);
}

void test_r_export_audio::teardown()
{
    std::filesystem::remove_all(TEST_DIR);
}

static string _path(const string& name)
{
    return string(TEST_DIR) + PATH_SLASH + name;
}

// Stored G.711 packets as a camera sends them: 8 kHz mono, 20 ms (160 bytes) each, from from_ms up to to_ms.
static void _write_g711(r_export_audio& a, r_av::r_muxer& m, int64_t from_ms, int64_t to_ms)
{
    vector<uint8_t> packet(160);
    for(int64_t ms = from_ms; ms < to_ms; ms += 20)
    {
        for(size_t i = 0; i < packet.size(); ++i)
            packet[i] = (uint8_t)((ms + (int64_t)i * 37) & 0xFF);
        a.write(m, packet.data(), packet.size(), ms);
    }
}

struct audio_read
{
    r_av::r_stream_info info {};
    size_t packets {0};
    vector<int64_t> pts_ms;
};

static audio_read _read_audio(const string& path)
{
    audio_read r;
    r_av::r_demuxer d(path, false);
    auto ai = d.get_audio_stream_index();
    RTF_ASSERT(ai >= 0);
    r.info = d.get_stream_info(ai);
    while(d.read_frame())
    {
        auto fi = d.get_frame_info();
        if(fi.index != ai)
            continue;
        ++r.packets;
        r.pts_ms.push_back(av_rescale_q(fi.pts, r.info.time_base, {1, 1000}));
    }
    return r;
}

// Muxes [from, to) of G.711 into file_name and returns what was read back.
static audio_read _export(const string& codec, const string& file_name, int64_t from_ms, int64_t to_ms)
{
    auto path = _path(file_name);
    {
        r_export_audio a(codec, "sc_audio_rate=8000, sc_audio_channels=1", file_name);
        r_av::r_muxer m(path);
        a.add_stream(m);
        m.open();
        _write_g711(a, m, from_ms, to_ms);
        a.flush(m);
        m.finalize();
    }
    return _read_audio(path);
}

void test_r_export_audio::test_container_holds()
{
    RTF_ASSERT_EQUAL(export_container_holds("clip.mp4", AV_CODEC_ID_PCM_MULAW), 0);
    RTF_ASSERT_EQUAL(export_container_holds("clip.mp4", AV_CODEC_ID_PCM_ALAW), 0);
    RTF_ASSERT_EQUAL(export_container_holds("clip.mp4", AV_CODEC_ID_AAC), 1);
    RTF_ASSERT_EQUAL(export_container_holds("clip.mov", AV_CODEC_ID_PCM_MULAW), 1);
    RTF_ASSERT_EQUAL(export_container_holds("clip.mkv", AV_CODEC_ID_AAC), 1);
    RTF_ASSERT_EQUAL(export_container_holds("clip.not-a-type", AV_CODEC_ID_AAC), -1);
}

void test_r_export_audio::test_g711_in_mp4_becomes_aac()
{
    // MP4 can't hold G.711 (its header write fails: "Could not find tag for codec pcm_mulaw"), so it's encoded as
    // AAC at the camera's rate: 2 s of audio in, about 2 s of AAC out, starting at the packets' own time.
    for(auto codec : {"PCMU", "PCMA"})
    {
        RTF_ASSERT(r_export_audio(codec, "sc_audio_rate=8000", "clip.mp4").what() == r_export_audio::mode::aac);
        auto r = _export(codec, string(codec) + ".mp4", 0, 2000);
        RTF_ASSERT_EQUAL(r.info.codec_id, AV_CODEC_ID_AAC);
        RTF_ASSERT_EQUAL(r.info.sample_rate, (uint32_t)8000);
        RTF_ASSERT_EQUAL(r.info.channels, (uint8_t)1);
        // 16000 samples is 15.6 frames of 1024 (128 ms each): 16 frames, the last padded with silence, and the
        // encoder may add one for its delay.
        RTF_ASSERT(r.packets >= 16 && r.packets <= 17);
        // Each packet's time is its start, 128 ms (the encoder's delay) ahead of the audio it decodes to: the first
        // is at -128 ms (the priming the file's edit list trims), and the last ends about 2 s in, less that delay.
        RTF_ASSERT(r.pts_ms.front() <= 0 && r.pts_ms.front() >= -128);
        RTF_ASSERT(r.pts_ms.back() + 128 >= 1850 && r.pts_ms.back() + 128 <= 2200);
        for(size_t i = 1; i < r.pts_ms.size(); ++i)
            RTF_ASSERT(r.pts_ms[i] > r.pts_ms[i - 1]);
    }

    // No rate stored: G.711 is 8 kHz.
    RTF_ASSERT(r_export_audio("PCMU", "", "clip.mp4").what() == r_export_audio::mode::aac);
}

void test_r_export_audio::test_copied_where_the_container_holds_it()
{
    // .mov holds G.711: the packets go in as they are, 50 a second.
    RTF_ASSERT(r_export_audio("PCMU", "sc_audio_rate=8000", "clip.mov").what() == r_export_audio::mode::copy);
    auto r = _export("PCMU", "clip.mov", 0, 2000);
    RTF_ASSERT_EQUAL(r.info.codec_id, AV_CODEC_ID_PCM_MULAW);
    RTF_ASSERT(r.packets >= 1);

    // AAC from the camera into .mp4: copied.
    RTF_ASSERT(r_export_audio("mpeg4-generic", "sc_audio_rate=16000", "clip.mp4").what() == r_export_audio::mode::copy);

    // A file type FFmpeg can't name (export_container_holds says -1, not known): copied, as before this, rather than
    // re-encoded or dropped on a guess.
    RTF_ASSERT(r_export_audio("PCMU", "sc_audio_rate=8000", "clip.not-a-type").what() == r_export_audio::mode::copy);
}

void test_r_export_audio::test_copied_aac_says_how_to_decode_it()
{
    // A camera's AAC, stored as its packets and an AudioSpecificConfig (sc_asc). An export needs both: an .mkv can't be
    // written without the config, and not every player can do without it.
    for(string ext : {"mov", "mp4", "mkv"})
    {
        auto path = _path("aac." + ext);
        r_av::r_audio_encoder encoder(AV_CODEC_ID_AAC, 64000, 16000, 1, AV_SAMPLE_FMT_FLTP);
        const auto asc = encoder.get_extradata();
        RTF_ASSERT(!asc.empty());
        vector<vector<uint8_t>> in, out;
        {
            r_export_audio a("mpeg4-generic", "sc_audio_rate=16000, sc_audio_channels=1, sc_asc=" + r_string_utils::to_base64(asc.data(), asc.size()), "aac." + ext);
            RTF_ASSERT(a.what() == r_export_audio::mode::copy);
            r_av::r_muxer m(path);
            a.add_stream(m);
            m.open();
            vector<float> samples((size_t)encoder.get_frame_size());
            for(int64_t n = 0; n < 20; ++n)
            {
                for(size_t i = 0; i < samples.size(); ++i)
                    samples[i] = 0.4f * (float)sin((double)(n * (int64_t)samples.size() + (int64_t)i) * 0.2);
                encoder.attach_buffer(reinterpret_cast<const uint8_t*>(samples.data()), samples.size() * sizeof(float), n * (int64_t)samples.size());
                while(encoder.encode() == r_av::R_CODEC_STATE_HAS_OUTPUT)
                {
                    auto pi = encoder.get();
                    in.push_back(vector<uint8_t>(pi.data, pi.data + pi.size));
                    a.write(m, pi.data, pi.size, (int64_t)in.size() * 64);
                }
            }
            a.flush(m);
            m.finalize();
        }
        r_av::r_demuxer d(path, false);
        auto ai = d.get_audio_stream_index();
        RTF_ASSERT(ai >= 0);
        RTF_ASSERT(d.get_extradata(ai) == asc);
        while(d.read_frame())
        {
            auto fi = d.get_frame_info();
            if(fi.index == ai)
                out.push_back(vector<uint8_t>(fi.data, fi.data + fi.size));
        }
        RTF_ASSERT(in.size() >= 15);
        // The packets as they were. Without the last one in an .mov or .mp4: nothing says how long it is, so it isn't read back.
        RTF_ASSERT(out.size() + 1 >= in.size() && equal(out.begin(), out.end(), in.begin()));
    }

    // A recording that has none stored: copied without it, as before.
    RTF_ASSERT(r_export_audio("mpeg4-generic", "sc_audio_rate=16000", "clip.mov").what() == r_export_audio::mode::copy);
}

void test_r_export_audio::test_dropped_with_why()
{
    // Audio the export can't carry leaves the video exported without it, instead of failing the whole export.
    r_export_audio webm("PCMU", "sc_audio_rate=8000", "clip.webm");
    RTF_ASSERT(webm.what() == r_export_audio::mode::drop);
    RTF_ASSERT_EQUAL(webm.why_dropped(), string("the file type can't hold PCMU audio"));

    r_export_audio unknown("G726-32", "sc_audio_rate=8000", "clip.mp4");
    RTF_ASSERT(unknown.what() == r_export_audio::mode::drop);
    RTF_ASSERT_EQUAL(unknown.why_dropped(), string("its codec (G726-32) isn't one the export knows"));

    r_export_audio no_rate("mpeg4-generic", "sc_audio_channels=2", "clip.mp4");
    RTF_ASSERT(no_rate.what() == r_export_audio::mode::drop);
    RTF_ASSERT_EQUAL(no_rate.why_dropped(), string("its sample rate isn't stored"));

    // A dropped stream adds nothing and writes nothing.
    r_av::r_muxer m(_path("dropped.mp4"));
    webm.add_stream(m);
    uint8_t b[160] = {};
    webm.write(m, b, sizeof(b), 0);
    webm.flush(m);
    RTF_ASSERT(!r_fs::file_exists(_path("dropped.mp4")));
}

void test_r_export_audio::test_audio_after_a_gap_keeps_its_time()
{
    // Audio for a second, a 2 s outage, audio for a second, 6.3 s without, and half a second more: each part plays when it
    // was recorded, in step with the video, and not straight after the one before. The time in between is silence, and no gap
    // in the packets, which not every player waits for.
    for(string name : {"gap.mp4", "gap.mkv"})
    {
        auto path = _path(name);
        {
            r_export_audio a("PCMU", "sc_audio_rate=8000", name);
            r_av::r_muxer m(path);
            a.add_stream(m);
            m.open();
            _write_g711(a, m, 0, 1000);
            _write_g711(a, m, 3000, 4000);
            _write_g711(a, m, 10300, 10800);
            a.flush(m);
            m.finalize();
        }
        // The same packets at the same times as without the pauses.
        RTF_ASSERT(_read_audio(path).pts_ms == _export("PCMU", "plain_" + name, 0, 10800).pts_ms);

        // What a player hears: how loud each tenth of a second is.
        vector<float> heard;
        r_av::r_demuxer d(path, false);
        auto ai = d.get_audio_stream_index();
        r_av::r_audio_decoder decoder(AV_CODEC_ID_AAC);
        decoder.set_extradata(d.get_extradata(ai));
        while(d.read_frame())
        {
            auto fi = d.get_frame_info();
            decoder.attach_buffer(fi.data, fi.size);
            auto state = decoder.decode();
            if(state != r_av::R_CODEC_STATE_HAS_OUTPUT && state != r_av::R_CODEC_STATE_AGAIN_HAS_OUTPUT)
                continue;
            auto pcm = decoder.get(AV_SAMPLE_FMT_FLTP, 8000, 1);
            auto src = reinterpret_cast<const float*>(pcm->data());
            heard.insert(heard.end(), src, src + pcm->size() / sizeof(float));
        }
        auto loud = [&](int64_t ms) {
            auto from = (size_t)((ms + 128) * 8);   // the encoder's delay comes first
            RTF_ASSERT(from + 800 <= heard.size());
            float most = 0.0f;
            for(size_t i = from; i < from + 800; ++i)
                most = (max)(most, abs(heard[i]));
            return most > 0.05f;
        };
        for(int64_t ms : {0, 500, 900, 3000, 3500, 3900, 10300, 10600})
            RTF_ASSERT(loud(ms));
        for(int64_t ms : {1200, 2000, 2700, 4200, 7000, 10000})
            RTF_ASSERT(!loud(ms));
    }
}

// Copied G.711: the packets [from, to) of every piece go into file_name, each with samples of its own, and come back as one
// run of bytes. first_ms is the time the sound starts at in the file.
struct copied_sound
{
    vector<uint8_t> in;
    vector<uint8_t> out;
    int64_t first_ms {-1};
};

static copied_sound _copy(const string& codec, int channels, const string& file_name, const vector<pair<int64_t, int64_t>>& pieces)
{
    copied_sound r;
    auto path = _path(file_name);
    {
        r_export_audio a(codec, "sc_audio_rate=8000, sc_audio_channels=" + to_string(channels), file_name);
        RTF_ASSERT(a.what() == r_export_audio::mode::copy);
        r_av::r_muxer m(path);
        a.add_stream(m);
        m.open();
        for(const auto& piece : pieces)
            for(auto ms = piece.first; ms < piece.second; ms += 20)
            {
                vector<uint8_t> packet((size_t)(160 * channels));
                for(size_t i = 0; i < packet.size(); ++i)
                    packet[i] = (uint8_t)(1 + (ms / 20 * 7 + (int64_t)i * 37) % 200);   // never the silence of either codec
                a.write(m, packet.data(), packet.size(), ms);
                r.in.insert(r.in.end(), packet.begin(), packet.end());
            }
        a.flush(m);
        m.finalize();
    }
    r_av::r_demuxer d(path, false);
    auto ai = d.get_audio_stream_index();
    RTF_ASSERT(ai >= 0);
    while(d.read_frame())
    {
        auto fi = d.get_frame_info();
        if(fi.index != ai)
            continue;
        if(r.first_ms < 0)
            r.first_ms = av_rescale_q(fi.pts, d.get_stream_info(ai).time_base, {1, 1000});
        r.out.insert(r.out.end(), fi.data, fi.data + fi.size);
    }
    return r;
}

void test_r_export_audio::test_a_pause_in_a_mov_is_silence()
{
    // A .mov has no times for G.711: its samples play one after the other. Sound for a second, off for 2 s, on for a second,
    // off for 6.3 s, on for half a second: each part has to be where it was recorded, and silence in between.
    for(const auto& c : vector<pair<string, uint8_t>> {{"PCMU", (uint8_t)0xFF}, {"PCMA", (uint8_t)0xD5}})
    {
        for(int channels : {1, 2})
        {
            auto r = _copy(c.first, channels, c.first + to_string(channels) + ".mov", {{0, 1000}, {3000, 4000}, {10300, 10800}});
            auto at = [&](int64_t ms) { return (size_t)(ms * 8 * channels); };
            RTF_ASSERT_EQUAL(r.first_ms, (int64_t)0);
            RTF_ASSERT_EQUAL(r.out.size(), at(10800));
            auto same = [&](int64_t from, int64_t to, int64_t in_from) { return equal(r.out.begin() + at(from), r.out.begin() + at(to), r.in.begin() + at(in_from)); };
            auto quiet = [&](int64_t from, int64_t to) { return all_of(r.out.begin() + at(from), r.out.begin() + at(to), [&](uint8_t b) { return b == c.second; }); };
            RTF_ASSERT(same(0, 1000, 0));
            RTF_ASSERT(quiet(1000, 3000));
            RTF_ASSERT(same(3000, 4000, 1000));
            RTF_ASSERT(quiet(4000, 10300));
            RTF_ASSERT(same(10300, 10800, 2000));
        }
    }

    // Off at the start: silence from the file's start on.
    auto late = _copy("PCMU", 1, "late.mov", {{3000, 4000}});
    RTF_ASSERT_EQUAL(late.first_ms, (int64_t)0);
    RTF_ASSERT_EQUAL(late.out.size(), (size_t)(4000 * 8));
    RTF_ASSERT(all_of(late.out.begin(), late.out.begin() + 3000 * 8, [](uint8_t b) { return b == 0xFF; }));
    RTF_ASSERT(equal(late.out.begin() + 3000 * 8, late.out.end(), late.in.begin()));

    // The other two files an export can be don't hold G.711: there it is AAC, which keeps its times.
    for(auto name : {"clip.mp4", "clip.mkv"})
        RTF_ASSERT(r_export_audio("PCMU", "sc_audio_rate=8000", name).what() == r_export_audio::mode::aac);
}

void test_r_export_audio::test_a_mov_without_a_pause_is_copied_byte_for_byte()
{
    for(auto codec : {"PCMU", "PCMA"})
    {
        auto r = _copy(codec, 1, "plain.mov", {{0, 5000}});
        RTF_ASSERT_EQUAL(r.out.size(), (size_t)40000);
        RTF_ASSERT(r.out == r.in);
    }
    // A break too short to be filled changes nothing either.
    auto r = _copy("PCMU", 1, "short.mov", {{0, 1000}, {1400, 2400}});
    RTF_ASSERT(r.out == r.in);
}

void test_r_export_audio::test_many_short_breaks_in_a_mov()
{
    // A packet lost every 200 ms for 20 s: each is too short to fill, together they are 2 s. The sound may never be more than
    // half a second early, and the file is written to its end.
    vector<pair<int64_t, int64_t>> pieces;
    for(int64_t ms = 0; ms < 20000; ms += 200)
        pieces.push_back({ms, ms + 180});
    auto r = _copy("PCMU", 1, "lossy.mov", pieces);
    RTF_ASSERT(r.out.size() > r.in.size());
    RTF_ASSERT(r.out.size() <= (size_t)(19980 * 8));
    RTF_ASSERT(r.out.size() + 500 * 8 >= (size_t)(19980 * 8));

    // Short breaks and then a long one: the silence makes up for all of them, and the sound after it is in its place.
    pieces.resize(10);
    pieces.push_back({6000, 7000});
    r = _copy("PCMA", 1, "lossy-then-off.mov", pieces);
    RTF_ASSERT_EQUAL(r.out.size(), (size_t)(7000 * 8));
    RTF_ASSERT(equal(r.out.end() - 8000, r.out.end(), r.in.end() - 8000));
}

// The sound of pieces beside a picture of 10 a second up to picture_end_ms, as an export reads them:
// in the order of their times.
static void _write_beside_a_picture(r_export_audio& a, r_av::r_muxer& m, const vector<pair<int64_t, int64_t>>& pieces, int64_t picture_end_ms)
{
    size_t piece = 0;
    auto next = pieces[0].first;
    for(int64_t picture = 0; picture <= picture_end_ms; picture += 100)
    {
        for(; piece < pieces.size() && next < picture; next += 20)
        {
            _write_g711(a, m, next, next + 20);
            if(next + 20 >= pieces[piece].second && ++piece < pieces.size())
                next = pieces[piece].first - 20;
        }
        a.picture_at(m, picture);
    }
}

void test_r_export_audio::test_silence_goes_with_the_picture()
{
    // Pauses of 6.3 s, 1.2 s and 0.4 s, and one that is still going on when the export ends.
    const vector<pair<int64_t, int64_t>> pieces {{2500, 3500}, {9800, 10800}, {12000, 13000}, {13400, 14400}};
    for(string name : {"beside.mov", "beside.mp4", "beside.mkv"})
    {
        auto written = [&](const string& file, int64_t picture_end_ms) {
            r_export_audio a("PCMU", "sc_audio_rate=8000", file);
            r_av::r_muxer m(_path(file));
            a.add_stream(m);
            m.open();
            if(picture_end_ms > 0)
                _write_beside_a_picture(a, m, pieces, picture_end_ms);
            else for(const auto& piece : pieces)
                _write_g711(a, m, piece.first, piece.second);
            a.flush(m);
            m.finalize();
            vector<pair<int64_t, vector<uint8_t>>> packets;
            r_av::r_demuxer d(_path(file), false);
            auto ai = d.get_audio_stream_index();
            while(d.read_frame())
            {
                auto fi = d.get_frame_info();
                if(fi.index == ai)
                    packets.push_back({av_rescale_q(fi.pts, d.get_stream_info(ai).time_base, {1, 1000}), vector<uint8_t>(fi.data, fi.data + fi.size)});
            }
            return packets;
        };
        auto bytes = [](const vector<pair<int64_t, vector<uint8_t>>>& packets) {
            vector<uint8_t> all;
            for(const auto& p : packets)
                all.insert(all.end(), p.second.begin(), p.second.end());
            return all;
        };

        // The same sound as when all of a pause is filled where the sound comes back.
        RTF_ASSERT(bytes(written(name, 14500)) == bytes(written("at-once-" + name, 0)));

        // While the sound is away, its silence is in the file already, never more than 1.1 s behind the picture and never past it.
        for(int64_t picture : {5000, 7000, 9700, 16000, 22000})
        {
            auto packets = written(name, picture);
            auto end = packets.back().first;    // where the last packet begins: with AAC it lasts 128 ms
            if(name == "beside.mov")
                end = packets.front().first + (int64_t)bytes(packets).size() / 8;
            RTF_ASSERT(end >= picture - 1100);
            RTF_ASSERT(end <= picture);
        }

        // Before there was any sound too: silence from the file's start on.
        RTF_ASSERT(written(name, 3000).front().first <= 0);

        // The sound that comes back was stored a little before a picture that was read first: the short rest of the pause is
        // filled as well, and the sound is where it was recorded.
        auto a_little_before = [&](bool with_picture) {
            const auto file = string(with_picture ? "before-" : "before-at-once-") + name;
            {
                r_export_audio a("PCMU", "sc_audio_rate=8000", file);
                r_av::r_muxer m(_path(file));
                a.add_stream(m);
                m.open();
                _write_g711(a, m, 0, 1000);
                if(with_picture)
                    a.picture_at(m, 5000);
                _write_g711(a, m, 4800, 6000);
                a.flush(m);
                m.finalize();
            }
            vector<uint8_t> all;
            r_av::r_demuxer d(_path(file), false);
            while(d.read_frame())
            {
                auto fi = d.get_frame_info();
                all.insert(all.end(), fi.data, fi.data + fi.size);
            }
            return all;
        };
        RTF_ASSERT(a_little_before(true) == a_little_before(false));
    }
}

void test_r_export_audio::test_audio_after_the_cameras_clock_went_back()
{
    // After 2 s the clock of the camera's sound goes back by 4 s: the 200 packets until it is there again are stored 1 ms
    // apart. The export ends with its last packet all the same, not 4 s later.
    auto path = _path("back.mp4");
    {
        r_export_audio a("PCMU", "sc_audio_rate=8000", "back.mp4");
        r_av::r_muxer m(path);
        a.add_stream(m);
        m.open();
        _write_g711(a, m, 0, 2000);
        const vector<uint8_t> packet(160, 0x55);
        for(int64_t i = 0; i < 200; ++i)
            a.write(m, packet.data(), packet.size(), 1981 + i);
        _write_g711(a, m, 2200, 6000);
        a.flush(m);
        m.finalize();
    }
    auto r = _read_audio(path);
    // As long as 6 s recorded without that: 47 packets of 128 ms, and what the encoder holds back.
    auto plain = _export("PCMU", "plain.mp4", 0, 6000);
    RTF_ASSERT_EQUAL(r.packets, plain.packets);
    RTF_ASSERT(r.pts_ms == plain.pts_ms);
}

void test_r_export_audio::test_sound_that_begins_later()
{
    // Quiet for the first 30 s: a file has silence from its start on, beside the picture, and the sound in its place.
    struct made { vector<uint8_t> bytes; vector<int64_t> pts_ms; };
    auto make = [](const string& name, const vector<pair<int64_t, int64_t>>& pieces, int64_t picture_end_ms) {
        {
            r_export_audio a("PCMU", "sc_audio_rate=8000", name);
            r_av::r_muxer m(_path(name));
            a.add_stream(m);
            m.open();
            _write_beside_a_picture(a, m, pieces, picture_end_ms);
            a.flush(m);
            m.finalize();
        }
        made r;
        r_av::r_demuxer d(_path(name), false);
        auto ai = d.get_audio_stream_index();
        RTF_ASSERT(ai >= 0);
        while(d.read_frame())
        {
            auto fi = d.get_frame_info();
            if(fi.index != ai)
                continue;
            r.pts_ms.push_back(av_rescale_q(fi.pts, d.get_stream_info(ai).time_base, {1, 1000}));
            r.bytes.insert(r.bytes.end(), fi.data, fi.data + fi.size);
        }
        return r;
    };

    // Copied: 30 s of silence, then what was recorded. So too when it begins after less than a pause that is filled.
    for(int64_t begins : {30000, 300})
    {
        auto r = make("later.mov", {{begins, begins + 2000}}, begins + 2100);
        RTF_ASSERT_EQUAL(r.pts_ms.at(0), (int64_t)0);
        RTF_ASSERT_EQUAL(r.bytes.size(), (size_t)((begins + 2000) * 8));
        RTF_ASSERT(all_of(r.bytes.begin(), r.bytes.begin() + begins * 8, [](uint8_t b) { return b == 0xFF; }));
        for(size_t i = 0; i < 160; ++i)
            RTF_ASSERT_EQUAL((int)r.bytes[begins * 8 + i], (int)((begins + (int64_t)i * 37) & 0xFF));
    }

    // As AAC: from the start on without a gap, and as long as the recording. So too when a moment of sound comes in between,
    // as when the recorder connects to the camera again.
    for(string name : {"later.mp4", "later.mkv"})
        for(const auto& pieces : {vector<pair<int64_t, int64_t>>{{30000, 32000}}, vector<pair<int64_t, int64_t>>{{18000, 18100}, {30000, 32000}}})
        {
            auto r = make(name, pieces, 32100);
            RTF_ASSERT(r.pts_ms.front() <= 0 && r.pts_ms.front() >= -128);
            for(size_t i = 1; i < r.pts_ms.size(); ++i)
                RTF_ASSERT(r.pts_ms[i] - r.pts_ms[i - 1] <= 130);
            RTF_ASSERT(r.pts_ms.back() + 128 >= 31800 && r.pts_ms.back() + 128 <= 32200);
        }

    // A camera's AAC is copied as it is, with what it takes to decode it, and plays from its own time on.
    for(string name : {"later-aac.mov", "later-aac.mp4", "later-aac.mkv"})
    {
        r_av::r_audio_encoder encoder(AV_CODEC_ID_AAC, 64000, 16000, 1, AV_SAMPLE_FMT_FLTP);
        const auto asc = encoder.get_extradata();
        {
            r_export_audio a("mpeg4-generic", "sc_audio_rate=16000, sc_audio_channels=1, sc_asc=" + r_string_utils::to_base64(asc.data(), asc.size()), name);
            RTF_ASSERT(a.what() == r_export_audio::mode::copy);
            r_av::r_muxer m(_path(name));
            a.add_stream(m);
            m.open();
            for(int64_t picture = 0; picture < 30000; picture += 100)
                a.picture_at(m, picture);
            vector<float> samples((size_t)encoder.get_frame_size(), 0.2f);
            int64_t written = 0;
            for(int64_t n = 0; n < 20; ++n)
            {
                encoder.attach_buffer(reinterpret_cast<const uint8_t*>(samples.data()), samples.size() * sizeof(float), n * (int64_t)samples.size());
                while(encoder.encode() == r_av::R_CODEC_STATE_HAS_OUTPUT)
                {
                    auto pi = encoder.get();
                    a.write(m, pi.data, pi.size, 30000 + 64 * written++);
                }
            }
            a.flush(m);
            m.finalize();
        }
        r_av::r_demuxer d(_path(name), false);
        auto ai = d.get_audio_stream_index();
        RTF_ASSERT(ai >= 0);
        RTF_ASSERT(d.get_extradata(ai) == asc);
        int64_t first_ms = -1;
        while(first_ms < 0 && d.read_frame())
            if(d.get_frame_info().index == ai)
                first_ms = av_rescale_q(d.get_frame_info().pts, d.get_stream_info(ai).time_base, {1, 1000});
        RTF_ASSERT(first_ms >= 29999 && first_ms <= 30001);
    }

    // The sound that was announced never came, or couldn't be read: silence as far as the picture goes, and the file is whole.
    for(string name : {"never.mov", "never.mp4", "never.mkv"})
    {
        auto r = make(name, {{99000, 99001}}, 12000);
        RTF_ASSERT(r.pts_ms.back() >= 10500 && r.pts_ms.back() <= 12000);
    }
}
