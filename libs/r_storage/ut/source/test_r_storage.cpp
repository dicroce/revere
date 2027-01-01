//#include "utils.h"
#include "r_storage/r_storage_file.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_storage/r_ring.h"
#include "nanots.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_algorithms.h"
#include "r_utils/r_file.h"
#include "r_utils/r_time_utils.h"
#include "r_utils/r_blob_tree.h"
#include "r_db/r_sqlite_conn.h"
//#include "r_pipeline/r_gst_source.h"
//#include "r_pipeline/r_arg.h"
//#include "r_pipeline/r_stream_info.h"
//#include "r_av/r_muxer.h"
#include "test_r_storage.h"

#include <vector>
#include <numeric>
#include <thread>
#include <vector>
#include <functional>
#include <filesystem>
#include <algorithm>
#include <iterator>
#include <chrono>
#include <iostream>
#include <filesystem>
#include <set>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <random>
#include <sys/types.h>

using namespace std;
using namespace std::chrono;
using namespace r_storage;
using namespace r_utils;
//using namespace r_pipeline;
//using namespace r_fakey;
//using namespace r_av;

REGISTER_TEST_FIXTURE(test_r_storage);

static void _whack_files()
{
    if(r_fs::file_exists("nanots_test_16mb.nts"))
        r_fs::remove_file("nanots_test_16mb.nts");
    if(r_fs::file_exists("nanots_test_4mb.nts"))
        r_fs::remove_file("nanots_test_4mb.nts");

    for(auto& f : {"ts_test.nts", "ts_test.db", "ts_test.db-wal", "ts_test.db-shm",
                   "first_ts_av.nts", "first_ts_av.db", "first_ts_av.db-wal", "first_ts_av.db-shm",
                   "first_ts_audio.nts", "first_ts_audio.db", "first_ts_audio.db-wal", "first_ts_audio.db-shm",
                   "first_ts_empty.nts", "first_ts_empty.db", "first_ts_empty.db-wal", "first_ts_empty.db-shm",
                   "av_query_test.nts", "av_query_test.db", "av_query_test.db-wal", "av_query_test.db-shm",
                   "codec_change_test.nts", "codec_change_test.db", "codec_change_test.db-wal", "codec_change_test.db-shm",
                   "bad_magic_test.nts", "bad_magic_test.db",
                   "gop_past_end_test.nts", "gop_past_end_test.db", "gop_past_end_test.db-wal", "gop_past_end_test.db-shm",
                   "gop_blocks_test.nts", "gop_blocks_test.db", "gop_blocks_test.db-wal", "gop_blocks_test.db-shm",
                   "gop_empty_test.nts", "gop_empty_test.db", "gop_empty_test.db-wal", "gop_empty_test.db-shm",
                   "no_first_key_test.nts", "no_first_key_test.db", "no_first_key_test.db-wal", "no_first_key_test.db-shm",
                   "reused_block_test.nts", "reused_block_test.db", "reused_block_test.db-wal", "reused_block_test.db-shm",
                   "late_first_key_test.nts", "late_first_key_test.db", "late_first_key_test.db-wal", "late_first_key_test.db-shm"})
        if(r_fs::file_exists(f))
            r_fs::remove_file(f);

//    if(r_fs::file_exists("test_file.rvd"))
//        r_fs::remove_file("test_file.rvd");
//    if(r_fs::file_exists("ten_mb_file.rvd"))
//        r_fs::remove_file("ten_mb_file.rvd");
//    if(r_fs::file_exists("output.mp4"))
//        r_fs::remove_file("output.mp4");
//    if(r_fs::file_exists("ring_buffer"))
//        r_fs::remove_file("ring_buffer");
//    if(r_fs::file_exists("ten_mb_file.sdb"))
//        r_fs::remove_file("ten_mb_file.sdb");
//    if(r_fs::file_exists("test_file.sdb"))
//        r_fs::remove_file("test_file.sdb");

//    if(r_fs::file_exists("nanots_test.nts"))
//        r_fs::remove_file("nanots_test.nts");
//    if(r_fs::file_exists("nanots_test.db"))
//        r_fs::remove_file("nanots_test.db");
}

void test_r_storage::setup()
{
    _whack_files();
}

void test_r_storage::teardown()
{
    _whack_files();
}

static int64_t _wall_now_ms()
{
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

// Making a recording file empties one that is there, and its real name isn't always the one it was asked for by: "front" is
// "front.nts" too.
void test_r_storage::test_making_a_recording_never_empties_one()
{
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() / ("r_storage_ut_" + to_string(steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const auto in = [&](const char* name) { return (dir / name).string(); };
    const auto newest = [&]() { auto ts = r_storage_file_reader(in("front.nts")).last_ts(); return ts.is_null() ? int64_t(0) : ts.value(); };
    const auto refused = [&](const string& path) {
        try { r_storage_file::allocate(path, 65536, 10); }
        catch(const exception&) { return true; }
        return false;
    };

    const auto now = _wall_now_ms();
    r_storage_file::allocate(in("front.nts"), 65536, 10);
    {
        r_storage_file sf(in("front.nts"));
        r_nullable<string> vp;
        vp.set_value(string("vparams"));
        auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);
        const vector<uint8_t> frame(256, 0xAA);
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), true, now, 0);
    }
    RTF_ASSERT_EQUAL(newest(), now);
    RTF_ASSERT(refused(in("front.nts")) && refused(in("front.mp4")));
    // nanots would keep its index in front.db.
    RTF_ASSERT(refused(in("front.nts.nts")) && refused(in("front.nts2.nts")));
    RTF_ASSERT_EQUAL(newest(), now);
    RTF_ASSERT(!fs::exists(dir / "front.nts.nts") && !fs::exists(dir / "front.nts2.nts"));

    // An index without its recording is another's still.
    fs::copy_file(dir / "front.db", dir / "gate.db");
    const auto size = fs::file_size(dir / "gate.db");
    RTF_ASSERT(refused(in("gate.nts")));
    RTF_ASSERT(!fs::exists(dir / "gate.nts") && fs::file_size(dir / "gate.db") == size);
    RTF_ASSERT(refused((dir / "no such folder" / "yard.nts").string()));

#ifndef IS_WINDOWS
    // A file no question shows, a link to a recording on a disk that isn't there: making the file is what fails.
    fs::create_symlink(dir / "elsewhere.nts", dir / "yard.nts");
    RTF_ASSERT(!r_fs::file_exists(in("yard.nts")) && refused(in("yard.nts")));
    RTF_ASSERT(!fs::exists(dir / "elsewhere.nts") && fs::is_symlink(dir / "yard.nts") && !fs::exists(dir / "yard.db"));
#endif

    // A person asked for this camera's recording to be deleted.
    r_storage_file::allocate(in("front.nts"), 65536, 10, true);
    RTF_ASSERT_EQUAL(newest(), int64_t(0));

    std::error_code ec;
    fs::remove_all(dir, ec);
}

// A small backward wobble in source timestamps (jitter/reordering) is clamped
// to last + 1 for that frame only; subsequent in-order frames keep their own
// timestamps.
void test_r_storage::test_r_storage_file_ts_wobble_clamp()
{
    r_storage_file::allocate("ts_test.nts", 65536, 10);
    r_storage_file sf("ts_test.nts");

    r_nullable<string> vp;
    vp.set_value(string("vparams"));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);

    vector<uint8_t> frame(256, 0xAA);

    int64_t base = _wall_now_ms() - 10000;

    sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), true, base, 0);
    sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), false, base + 33, 33);
    RTF_ASSERT(sf.last_video_ts() == base + 33);

    // 50ms backward wobble: clamped to last + 1
    sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), false, base - 17, 66);
    RTF_ASSERT(sf.last_video_ts() == base + 34);

    // in-order frame resumes its own timestamp
    sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), false, base + 99, 99);
    RTF_ASSERT(sf.last_video_ts() == base + 99);
}

// A large backward jump (camera reboot / NTP step / RTP base reset) must not
// be clamped frame-by-frame — that wedges the readable timeline into a +1ms
// flatline advancing at ~frame-rate ms per real second. It re-anchors at the
// wall clock and carries the offset forward, so the timeline keeps advancing
// at the source's cadence and time-based queries keep finding recent video.
void test_r_storage::test_r_storage_file_ts_discontinuity_reanchor()
{
    r_storage_file::allocate("ts_test.nts", 65536, 10);
    r_storage_file sf("ts_test.nts");

    r_nullable<string> vp;
    vp.set_value(string("vparams"));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);

    vector<uint8_t> frame(256, 0xAA);

    int64_t base = _wall_now_ms() - 10000;

    for(int i = 0; i < 10; ++i)
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), (i % 5) == 0, base + i * 33, i * 33);

    // source jumps back 24 hours mid-stream
    int64_t jumped_base = base - (24LL * 60 * 60 * 1000);
    int64_t before_jump = sf.last_video_ts();

    sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), true, jumped_base, 330);

    // re-anchored at the wall clock: monotonic and within seconds of now
    auto anchored = sf.last_video_ts();
    RTF_ASSERT(anchored > before_jump);
    RTF_ASSERT((_wall_now_ms() - anchored) < 10000);

    // subsequent frames advance at the source's cadence from the anchor,
    // NOT at +1ms per frame
    for(int i = 1; i <= 10; ++i)
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), (i % 5) == 0, jumped_base + i * 33, 330 + i * 33);

    RTF_ASSERT(sf.last_video_ts() == anchored + 330);

    // the symptom that motivated this: a key-frame query near "now" (the
    // thumbnail path) must find a frame after the discontinuity
    r_storage_file_reader sfr("ts_test.nts");
    RTF_ASSERT(!sfr.last_ts().is_null());
    RTF_ASSERT((_wall_now_ms() - sfr.last_ts().value()) < 10000);
}

// query_key returns the key frame at or before ts. Past the newest frame it
// returns the newest key frame (within 5 minutes), found by seeking to the end
// rather than walking forward over the last 5 minutes of frames.
void test_r_storage::test_r_storage_file_query_key()
{
    r_storage_file::allocate("key_test.nts", 65536, 10);
    r_storage_file sf("key_test.nts");

    r_nullable<string> vp;
    vp.set_value(string("vparams"));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);

    // 100 frames 33ms apart, a key every 30th; each frame's first byte is its index.
    int64_t base = _wall_now_ms() - 20000;
    for(int i = 0; i < 100; ++i)
    {
        vector<uint8_t> frame(64, (uint8_t)i);
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), (i % 30) == 0, base + i * 33, i * 33);
    }
    const int64_t newest = base + 99 * 33;

    r_storage_file_reader sfr("key_test.nts");
    auto key_at = [&](int64_t ts) {
        auto buf = sfr.query_key(R_STORAGE_MEDIA_TYPE_VIDEO, ts);
        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
        if(bt["frames"].size() != 1)
            return -1;
        return (int)bt["frames"][0]["data"].get_blob()[0];
    };

    // Within the recording: the key frame that starts ts's GOP.
    RTF_ASSERT(key_at(base + 45 * 33 + 10) == 30);
    RTF_ASSERT(key_at(base + 60 * 33) == 60);
    // Between the last delta frame of a GOP and the next key frame: still the
    // GOP showing at ts, not the next key frame.
    RTF_ASSERT(key_at(base + 59 * 33 + 10) == 30);
    RTF_ASSERT(key_at(base + 60 * 33 - 1) == 30);
    // Before the first frame: the first key frame.
    RTF_ASSERT(key_at(base - 1000) == 0);
    // At the newest frame, and past it by a minute: the newest key frame.
    RTF_ASSERT(key_at(newest) == 90);
    RTF_ASSERT(key_at(newest + 60000) == 90);
    // More than 5 minutes past the newest frame: nothing, as before.
    RTF_ASSERT(key_at(newest + 6 * 60000) == -1);
}

// A playback's read (query with ALL): the camera's audio comes back beside the video, from the video's key frame on,
// and the reply says it has audio.
void test_r_storage::test_r_storage_file_first_ts_is_videos()
{
    const int64_t base = _wall_now_ms() - 60000;
    r_nullable<string> params;
    params.set_value(string("params"));
    vector<uint8_t> frame(64, 0x11);

    // Audio from 30 s before the oldest video, as a full recording keeps it: the first time is the video's.
    r_storage_file::allocate("first_ts_av.nts", 65536, 10);
    {
        r_storage_file sf("first_ts_av.nts");
        auto awc = sf.create_write_context("pcma", params, R_STORAGE_MEDIA_TYPE_AUDIO);
        sf.write_frame(awc, R_STORAGE_MEDIA_TYPE_AUDIO, frame.data(), frame.size(), true, base, 0);
        auto vwc = sf.create_write_context("h264", params, R_STORAGE_MEDIA_TYPE_VIDEO);
        sf.write_frame(vwc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), true, base + 30000, 0);
    }
    r_storage_file_reader av("first_ts_av.nts");
    RTF_ASSERT(!av.first_ts().is_null());
    RTF_ASSERT(av.first_ts().value() == base + 30000);

    // No video: the audio's.
    r_storage_file::allocate("first_ts_audio.nts", 65536, 10);
    {
        r_storage_file sf("first_ts_audio.nts");
        auto awc = sf.create_write_context("pcma", params, R_STORAGE_MEDIA_TYPE_AUDIO);
        sf.write_frame(awc, R_STORAGE_MEDIA_TYPE_AUDIO, frame.data(), frame.size(), true, base, 0);
    }
    r_storage_file_reader audio("first_ts_audio.nts");
    RTF_ASSERT(!audio.first_ts().is_null());
    RTF_ASSERT(audio.first_ts().value() == base);

    // Nothing recorded.
    r_storage_file::allocate("first_ts_empty.nts", 65536, 10);
    r_storage_file_reader empty("first_ts_empty.nts");
    RTF_ASSERT(empty.first_ts().is_null());
}

void test_r_storage::test_r_storage_file_query_all_has_audio()
{
    r_storage_file::allocate("av_query_test.nts", 65536, 10);
    int64_t base = _wall_now_ms() - 60000;
    {
        r_storage_file sf("av_query_test.nts");
        r_nullable<string> vp, ap;
        vp.set_value(string("vparams"));
        ap.set_value(string("aparams"));
        auto vwc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);
        auto awc = sf.create_write_context("pcma", ap, R_STORAGE_MEDIA_TYPE_AUDIO);
        // 10 s: video every 33 ms with a key frame every 30th, audio every 20 ms, written in time order.
        int vi = 0, ai = 0;
        while(vi < 300 || ai < 500)
        {
            int64_t vts = base + vi * 33, ats = base + ai * 20 + 5;
            if(vi < 300 && (ai >= 500 || vts <= ats))
            {
                vector<uint8_t> frame(64, (uint8_t)vi);
                sf.write_frame(vwc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), (vi % 30) == 0, vts, vi * 33);
                ++vi;
            }
            else
            {
                vector<uint8_t> frame(16, 0xd5);
                sf.write_frame(awc, R_STORAGE_MEDIA_TYPE_AUDIO, frame.data(), frame.size(), true, ats, ai * 20);
                ++ai;
            }
        }
    }

    r_storage_file_reader sfr("av_query_test.nts");
    // From mid-GOP: the read starts at the key frame before (frame 60), audio with it.
    auto buf = sfr.query(R_STORAGE_MEDIA_TYPE_ALL, base + 70 * 33, base + 150 * 33);
    uint32_t version = 0;
    auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
    RTF_ASSERT(bt["has_audio"].get_string() == "true");
    RTF_ASSERT(bt["audio_codec_name"].get_string() == "pcma");
    RTF_ASSERT(bt["video_codec_name"].get_string() == "h264");

    int64_t first_video = -1, first_audio = -1, last_ts = -1;
    int n_video = 0, n_audio = 0;
    bool in_order = true;
    for(size_t fi = 0; fi < bt["frames"].size(); ++fi)
    {
        auto ts = r_string_utils::s_to_int64(bt["frames"][fi]["ts"].get_string());
        if(ts < last_ts)
            in_order = false;
        last_ts = ts;
        if(bt["frames"][fi]["stream_id"].get_value<int>() == R_STORAGE_MEDIA_TYPE_VIDEO)
        {
            if(first_video < 0)
                first_video = ts;
            ++n_video;
        }
        else
        {
            if(first_audio < 0)
                first_audio = ts;
            ++n_audio;
        }
    }
    RTF_ASSERT(first_video == base + 60 * 33);
    RTF_ASSERT(n_video == 90);
    // Audio from the key frame (not from start_ts) to the window's end: 20 ms apart over 90 * 33 ms.
    RTF_ASSERT(first_audio >= first_video && first_audio < first_video + 20);
    RTF_ASSERT(n_audio >= 148 && n_audio <= 150);
    RTF_ASSERT(in_order);
}

// A recording whose codec changes on the way: the answer names the first frame's, and each frame a change begins at its
// own. A piece that goes on with the same codec isn't marked.
void test_r_storage::test_r_storage_file_query_codec_changes()
{
    r_storage_file::allocate("codec_change_test.nts", 65536, 20);
    const int64_t base = _wall_now_ms() - 60000;
    struct piece { const char* video; const char* video_params; const char* audio; const char* audio_params; };
    const vector<piece> pieces = {
        {"h265", "main", "pcma", "8000"}, {"h264", "small", "", ""}, {"h264", "small", "", ""},
        {"h264", "large", "aac", "asc"}, {"h265", "main", "aac", "asc"}};
    {
        r_storage_file sf("codec_change_test.nts");
        for(size_t pi = 0; pi < pieces.size(); ++pi)
        {
            // Two seconds each: a picture every 100 ms, a key frame every 10th, sound in between.
            auto params = [](const char* s) { r_nullable<string> n; n.set_value(string(s)); return n; };
            auto vwc = sf.create_write_context(pieces[pi].video, params(pieces[pi].video_params), R_STORAGE_MEDIA_TYPE_VIDEO);
            const bool sound = pieces[pi].audio[0] != 0;
            r_storage_write_context awc;
            if(sound)
                awc = sf.create_write_context(pieces[pi].audio, params(pieces[pi].audio_params), R_STORAGE_MEDIA_TYPE_AUDIO);
            for(int i = 0; i < 20; ++i)
            {
                const int64_t ts = base + (int64_t)pi * 2000 + i * 100;
                vector<uint8_t> frame(64, (uint8_t)pi);
                sf.write_frame(vwc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), (i % 10) == 0, ts, i * 100);
                if(sound)
                    sf.write_frame(awc, R_STORAGE_MEDIA_TYPE_AUDIO, frame.data(), 16, true, ts + 50, i * 100 + 50);
            }
        }
    }

    r_storage_file_reader sfr("codec_change_test.nts");
    auto answer = [&](int64_t from, int64_t to) {
        auto buf = sfr.query(R_STORAGE_MEDIA_TYPE_ALL, base + from, base + to);
        uint32_t version = 0;
        return r_blob_tree::deserialize(buf.data(), buf.size(), version);
    };
    // Every codec of a stream, at the time it begins, as r_next_codec() follows it.
    auto followed = [&](r_blob_tree& bt, r_storage_media_type type) {
        vector<pair<int64_t, string>> all;
        r_recorded_codec now;
        if(r_next_codec(bt, type, now))
            all.push_back({-1, now.name + "/" + now.parameters});
        for(size_t fi = 0; fi < bt["frames"].size(); ++fi)
            if(r_next_codec(bt["frames"][fi], type, now))
                all.push_back({r_string_utils::s_to_int64(bt["frames"][fi]["ts"].get_string()) - base, now.name + "/" + now.parameters});
        return all;
    };

    auto all = answer(0, 10000);
    RTF_ASSERT(all["frames"].size() == 160);
    RTF_ASSERT(all["video_codec_name"].get_string() == "h265" && all["video_codec_parameters"].get_string() == "main");
    RTF_ASSERT((followed(all, R_STORAGE_MEDIA_TYPE_VIDEO) == vector<pair<int64_t, string>>{
        {-1, "h265/main"}, {2000, "h264/small"}, {6000, "h264/large"}, {8000, "h265/main"}}));
    RTF_ASSERT((followed(all, R_STORAGE_MEDIA_TYPE_AUDIO) == vector<pair<int64_t, string>>{{-1, "pcma/8000"}, {6050, "aac/asc"}}));

    // Within one piece, the last one too: its own codec, and no change.
    auto within = answer(2300, 3500);
    RTF_ASSERT((followed(within, R_STORAGE_MEDIA_TYPE_VIDEO) == vector<pair<int64_t, string>>{{-1, "h264/small"}}));
    RTF_ASSERT(within["has_audio"].get_string() == "false");

    // Asked what sound comes later in the clip: the first that begins after the answer and before the clip's end. The next is
    // at 6050.
    auto asked = [&](int64_t from, int64_t to, int64_t until, r_storage_media_type type = R_STORAGE_MEDIA_TYPE_ALL) {
        auto buf = sfr.query(type, base + from, base + to, false, 0, 0, {}, base + until);
        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
        auto sound = r_sound_of_clip(bt);
        const bool later = bt.has_key("later_audio_codec_name");
        RTF_ASSERT(!later || bt["has_audio"].get_string() == "false");
        return sound.name.empty() ? string("none") : (later ? "later " : "now ") + sound.name + "/" + sound.parameters;
    };
    RTF_ASSERT(asked(2300, 3500, 10000) == "later aac/asc");
    RTF_ASSERT(asked(2300, 3500, 6051) == "later aac/asc");
    RTF_ASSERT(asked(2300, 3500, 6050) == "none");
    RTF_ASSERT(asked(2300, 3500, 3500) == "none");
    RTF_ASSERT(asked(2300, 3500, 10000, R_STORAGE_MEDIA_TYPE_VIDEO) == "none");
    RTF_ASSERT(asked(500, 3500, 10000) == "now pcma/8000");     // its own comes first
    RTF_ASSERT(asked(20000, 21000, 30000) == "none");
    auto unasked = answer(2300, 3500);
    RTF_ASSERT(!unasked.has_key("later_audio_codec_name") && r_sound_of_clip(unasked).name.empty());

    auto last = answer(8000, 9900);
    RTF_ASSERT((followed(last, R_STORAGE_MEDIA_TYPE_VIDEO) == vector<pair<int64_t, string>>{{-1, "h265/main"}}));

    // From the middle of a group of pictures just before a change, the answer begins with the older codec.
    auto edge = answer(1850, 2050);
    RTF_ASSERT((followed(edge, R_STORAGE_MEDIA_TYPE_VIDEO) == vector<pair<int64_t, string>>{{-1, "h265/main"}, {2000, "h264/small"}}));
    // From after the older piece's last picture, with the newer.
    auto after = answer(1950, 2050);
    RTF_ASSERT((followed(after, R_STORAGE_MEDIA_TYPE_VIDEO) == vector<pair<int64_t, string>>{{-1, "h264/small"}}));

    // Answer after answer, the change is seen once, wherever they join.
    r_recorded_codec now;
    int changes = 0;
    for(int64_t from = 0; from < 10000; from += 700)
    {
        auto bt = answer(from, from + 700);
        if(r_next_codec(bt, R_STORAGE_MEDIA_TYPE_VIDEO, now))
            ++changes;
        for(size_t fi = 0; fi < bt["frames"].size(); ++fi)
            if(r_next_codec(bt["frames"][fi], R_STORAGE_MEDIA_TYPE_VIDEO, now))
                ++changes;
    }
    RTF_ASSERT(changes == 4);   // the first codec, and three changes
    RTF_ASSERT(now.name == "h265" && now.parameters == "main");

    // An answer without frames is no change, nor is the same codec after it.
    auto none = answer(20000, 20500);
    RTF_ASSERT(!none.has_key("frames") || none["frames"].size() == 0);
    RTF_ASSERT(!r_next_codec(none, R_STORAGE_MEDIA_TYPE_VIDEO, now) && !r_next_codec(none, R_STORAGE_MEDIA_TYPE_AUDIO, now));
    RTF_ASSERT(!r_next_codec(last, R_STORAGE_MEDIA_TYPE_VIDEO, now) && now.name == "h265");
}

// A clip or a view reads a recording in windows, one after the other, and each begins at a key frame, with its sound. The
// sound between the last picture before a key frame and that key frame has to be in one of them, wherever they join.
void test_r_storage::test_r_storage_file_query_loses_no_sound()
{
    r_storage_file::allocate("no_sound_lost_test.nts", 65536, 20);
    const int64_t base = _wall_now_ms() - 60000;
    r_nullable<string> none;
    {
        // A picture every 67 ms, a key frame every 15th, sound every 20 ms. No pictures from 12 to 20 s.
        r_storage_file sf("no_sound_lost_test.nts");
        auto vwc = sf.create_write_context("h264", none, R_STORAGE_MEDIA_TYPE_VIDEO);
        auto awc = sf.create_write_context("pcmu", none, R_STORAGE_MEDIA_TYPE_AUDIO);
        vector<uint8_t> data(64, 1);
        for(int i = 0; i < 30 * 15; ++i)
            if(i < 12 * 15 || i >= 20 * 15)
                sf.write_frame(vwc, R_STORAGE_MEDIA_TYPE_VIDEO, data.data(), data.size(), (i % 15) == 0, base + i * 1000 / 15, i * 1000 / 15);
        for(int64_t t = 0; t < 30000; t += 20)
            sf.write_frame(awc, R_STORAGE_MEDIA_TYPE_AUDIO, data.data(), 16, true, base + t, t);
    }

    r_storage_file_reader sfr("no_sound_lost_test.nts");
    // The times of one answer's pictures and sound.
    auto read = [&](int64_t from, int64_t to) {
        auto buf = sfr.query(R_STORAGE_MEDIA_TYPE_ALL, base + from, base + to);
        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
        pair<vector<int64_t>, vector<int64_t>> got;
        for(size_t fi = 0; bt.has_key("frames") && fi < bt["frames"].size(); ++fi)
        {
            const bool video = bt["frames"][fi]["stream_id"].get_value<int>() == R_STORAGE_MEDIA_TYPE_VIDEO;
            RTF_ASSERT(video || fi > 0);   // a picture first
            (video ? got.first : got.second).push_back(r_string_utils::s_to_int64(bt["frames"][fi]["ts"].get_string()) - base);
        }
        return got;
    };

    for(int64_t piece : {1000, 3000, 3333})
        for(int64_t start = 0; start < 1000; start += 10)
        {
            int64_t last = -1;
            for(int64_t from = start; from + piece <= 11900; from += piece)
                for(auto t : read(from, from + piece).second)
                    if(t > last)
                    {
                        RTF_ASSERT(last < 0 || t == last + 20);
                        last = t;
                    }
            RTF_ASSERT(last > 7000);
        }

    // Up to the key frame at 5 s and not further, when the window ends between it and the picture before.
    RTF_ASSERT(read(3000, 4950).second.back() == 4980);
    RTF_ASSERT(read(3000, 5000).second.back() == 4980);
    // The windows that go on from there repeat none of it.
    RTF_ASSERT(read(4950, 8000).second.front() == 5000);
    RTF_ASSERT(read(5000, 8000).second.front() == 5000);
    // The next picture isn't a key frame: a window from there on begins earlier, so the sound ends as asked.
    RTF_ASSERT(read(3000, 4850).second.back() == 4840);
    // The next key frame comes after a gap in the video.
    RTF_ASSERT(read(10000, 11950).second.back() == 11940);
}

// One stream's read: a nanots error stops that stream only (false, logged, not thrown); anything else passes through.
void test_r_storage::test_r_storage_read_stream_or_warn()
{
    bool ran = false;
    RTF_ASSERT(read_stream_or_warn("audio", 0, 1000, [&]() { ran = true; }));
    RTF_ASSERT(ran);

    // A real nanots error: a file of zeros has no nanots header, so opening an iterator on it throws.
    {
        vector<uint8_t> zeros(1024 * 1024, 0);
        FILE* f = fopen("bad_magic_test.nts", "wb");
        RTF_ASSERT(f != nullptr);
        fwrite(zeros.data(), 1, zeros.size(), f);
        fclose(f);
    }
    int read_before = 0;
    bool returned = false;
    try
    {
        returned = read_stream_or_warn("video", 0, 1000, [&]() {
            ++read_before;
            nanots_iterator it("bad_magic_test.nts", "video");
            ++read_before;
        });
    }
    catch(...)
    {
        RTF_ASSERT(false);
    }
    RTF_ASSERT(!returned);
    RTF_ASSERT(read_before == 1);

    bool passed_through = false;
    try
    {
        read_stream_or_warn("audio", 0, 1000, []() { throw std::runtime_error("not nanots"); });
    }
    catch(const std::runtime_error&)
    {
        passed_through = true;
    }
    RTF_ASSERT(passed_through);
}

// write_frame returns the ts the frame was stored at, which is what anything
// referring to the frame by time (motion events, detections) must use: after
// a re-anchor the source ts points at video recorded before the jump.
void test_r_storage::test_r_storage_file_write_returns_stored_ts()
{
    r_storage_file::allocate("stored_ts_test.nts", 65536, 10);
    r_storage_file sf("stored_ts_test.nts");

    r_nullable<string> vp;
    vp.set_value(string("vparams"));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);

    // Each frame's first byte is its index; a key every 5th.
    auto write = [&](int i, int64_t ts) {
        vector<uint8_t> frame(64, (uint8_t)i);
        return sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), (i % 5) == 0, ts, i * 33);
    };

    int64_t base = _wall_now_ms() - 120000;

    // In order: stored as given.
    for(int i = 0; i < 10; ++i)
        RTF_ASSERT(write(i, base + i * 33) == base + i * 33);

    // Backward jitter: clamped to last + 1, and that is what's returned.
    RTF_ASSERT(write(10, base + 8 * 33) == base + 9 * 33 + 1);

    // A 60 s backward jump: re-anchored at the wall clock, and every later
    // frame carries the same correction.
    int64_t jumped = base - 60000;
    auto anchored = write(11, jumped);
    RTF_ASSERT(anchored > base + 9 * 33 + 1);
    RTF_ASSERT((_wall_now_ms() - anchored) < 10000);
    for(int i = 12; i < 20; ++i)
        RTF_ASSERT(write(i, jumped + (i - 11) * 33) == anchored + (i - 11) * 33);
    auto key15_stored = anchored + 4 * 33;

    r_storage_file_reader sfr("stored_ts_test.nts");
    auto key_at = [&](int64_t ts) {
        auto buf = sfr.query_key(R_STORAGE_MEDIA_TYPE_VIDEO, ts);
        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
        if(bt["frames"].size() != 1)
            return -1;
        return (int)bt["frames"][0]["data"].get_blob()[0];
    };

    // Key frame 15 by the ts write_frame returned: that very frame.
    RTF_ASSERT(key_at(key15_stored) == 15);
    // By its source ts it is lost: that points before the recording began, at
    // frame 0's GOP, 60 s and a discontinuity away.
    RTF_ASSERT(key_at(jumped + 4 * 33) == 0);
}

// A recording gap (the camera was off for hours): a ts just after the gap
// began gets the key frame before it, as anywhere else, but a ts more than 5
// minutes into the gap gets the first key frame after it, not one from hours
// earlier.
void test_r_storage::test_r_storage_file_query_key_gap()
{
    r_storage_file::allocate("key_gap_test.nts", 65536, 10);
    r_storage_file sf("key_gap_test.nts");

    r_nullable<string> vp;
    vp.set_value(string("vparams"));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);

    // Frames 0..29 three hours ago, then 30..59 a minute ago; a key every
    // 10th; each frame's first byte is its index.
    int64_t now = _wall_now_ms();
    int64_t before = now - 3LL * 60 * 60 * 1000, after = now - 60000;
    for(int i = 0; i < 60; ++i)
    {
        vector<uint8_t> frame(64, (uint8_t)i);
        int64_t ts = (i < 30) ? before + i * 33 : after + (i - 30) * 33;
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), (i % 10) == 0, ts, i * 33);
    }
    const int64_t last_before = before + 29 * 33;

    r_storage_file_reader sfr("key_gap_test.nts");
    auto key_at = [&](int64_t ts) {
        auto buf = sfr.query_key(R_STORAGE_MEDIA_TYPE_VIDEO, ts);
        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
        if(bt["frames"].size() != 1)
            return -1;
        return (int)bt["frames"][0]["data"].get_blob()[0];
    };

    // Within 5 minutes of the gap's start: the last key frame before it.
    RTF_ASSERT(key_at(last_before + 2 * 60000) == 20);
    RTF_ASSERT(key_at(last_before + 5 * 60000) == 20);
    // Further into the gap: the first key frame after it.
    RTF_ASSERT(key_at(last_before + 5 * 60000 + 1) == 30);
    RTF_ASSERT(key_at(before + 90 * 60000) == 30);
    RTF_ASSERT(key_at(after - 1) == 30);
    // After the gap, as usual.
    RTF_ASSERT(key_at(after + 15 * 33) == 40);
}

// Frames big enough that a block holds at most 8: backing up from the newest
// frame (99) to its key frame (90) has to step into an earlier block.
void test_r_storage::test_r_storage_file_query_key_across_blocks()
{
    r_storage_file::allocate("key_blocks_test.nts", 65536, 40);
    r_storage_file sf("key_blocks_test.nts");

    r_nullable<string> vp;
    vp.set_value(string("vparams"));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);

    int64_t base = _wall_now_ms() - 20000;
    for(int i = 0; i < 100; ++i)
    {
        vector<uint8_t> frame(8000, (uint8_t)i);
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), (i % 30) == 0, base + i * 33, i * 33);
    }
    const int64_t newest = base + 99 * 33;

    r_storage_file_reader sfr("key_blocks_test.nts");
    auto key_at = [&](int64_t ts) {
        auto buf = sfr.query_key(R_STORAGE_MEDIA_TYPE_VIDEO, ts);
        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
        if(bt["frames"].size() != 1)
            return -1;
        return (int)bt["frames"][0]["data"].get_blob()[0];
    };

    // The setup does what it says: key frame 90 is in an earlier block than the newest frame.
    {
        nanots_iterator it("key_blocks_test.nts", "video");
        RTF_ASSERT(it.seek_end());
        auto newest_block = it.current_block_sequence();
        RTF_ASSERT(it.find(base + 90 * 33) && it->flags > 0);
        RTF_ASSERT(it.current_block_sequence() != newest_block);
    }

    RTF_ASSERT(key_at(newest + 60000) == 90);
    RTF_ASSERT(key_at(base + 89 * 33) == 60);
}

// Nothing recorded yet: no frame, and no exception.
void test_r_storage::test_r_storage_file_query_key_empty()
{
    r_storage_file::allocate("key_empty_test.nts", 65536, 10);

    r_storage_file_reader sfr("key_empty_test.nts");
    vector<uint8_t> buf;
    RTF_ASSERT_NO_THROW(buf = sfr.query_key(R_STORAGE_MEDIA_TYPE_VIDEO, _wall_now_ms()));
    uint32_t version = 0;
    auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
    RTF_ASSERT(bt["frames"].size() == 0);
}

// The video frames of a query's answer, as the byte each frame's data starts with (its index).
static vector<int> _answer_indexes(const vector<uint8_t>& buf)
{
    uint32_t version = 0;
    auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
    vector<int> out;
    if(!bt.has_key("frames"))
        return out;
    for(size_t i = 0; i < bt["frames"].size(); ++i)
        out.push_back((int)bt["frames"][i]["data"].get_blob()[0]);
    return out;
}

// A live view's first read, newest_gop_past_end: a start past the newest frame answers with the newest GOP (its key
// frame to the end) instead of nothing, but only when the newest frame is at most NEWEST_GOP_REACH_MS before the start,
// and a start the recording reaches is as it was.
void test_r_storage::test_r_storage_file_query_newest_gop_past_end()
{
    r_storage_file::allocate("gop_past_end_test.nts", 65536, 10);
    r_storage_file sf("gop_past_end_test.nts");

    r_nullable<string> vp;
    vp.set_value(string("vparams"));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);

    // Frames 0..59, a key frame every 10th, 33 ms apart; each frame's first byte is its index.
    int64_t base = _wall_now_ms() - 20000;
    for(int i = 0; i < 60; ++i)
    {
        vector<uint8_t> frame(64, (uint8_t)i);
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), (i % 10) == 0, base + i * 33, i * 33);
    }
    const int64_t newest = base + 59 * 33;
    const int64_t end = newest + 30000;
    const vector<int> last_gop = {50, 51, 52, 53, 54, 55, 56, 57, 58, 59};

    r_storage_file_reader sfr("gop_past_end_test.nts");

    // Past the newest frame: nothing as before, the newest GOP with the flag.
    RTF_ASSERT(_answer_indexes(sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, newest + 5000, end)).empty());
    RTF_ASSERT(_answer_indexes(sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, newest + 5000, end, false)).empty());
    RTF_ASSERT(_answer_indexes(sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, newest + 5000, end, true)) == last_gop);
    RTF_ASSERT(_answer_indexes(sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, newest + 1, end, true)) == last_gop);

    // The reach: at it the newest GOP answers, a millisecond past it nothing does.
    RTF_ASSERT(_answer_indexes(sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, newest + r_storage_file_reader::NEWEST_GOP_REACH_MS, end, true)) == last_gop);
    RTF_ASSERT(_answer_indexes(sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, newest + r_storage_file_reader::NEWEST_GOP_REACH_MS + 1, end + 1000, true)).empty());

    // A start the recording reaches is unchanged by the flag: from the key frame before it.
    auto from_55 = _answer_indexes(sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, base + 55 * 33, end, false));
    RTF_ASSERT(from_55 == last_gop);
    RTF_ASSERT(_answer_indexes(sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, base + 55 * 33, end, true)) == from_55);
    auto from_5 = _answer_indexes(sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, base + 5 * 33, end, true));
    RTF_ASSERT(from_5.size() == 60 && from_5.front() == 0 && from_5.back() == 59);

    // The end bounds the answer as it does anywhere: a window that ends before the newest GOP's later frames.
    RTF_ASSERT((_answer_indexes(sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, newest + 5000, base + 53 * 33 + 1, true)) ==
                vector<int>{50, 51, 52, 53}));
}

// Backing up from the newest frame to its key frame crosses blocks: frames big enough that a block holds at most 8.
void test_r_storage::test_r_storage_file_query_newest_gop_across_blocks()
{
    r_storage_file::allocate("gop_blocks_test.nts", 65536, 40);
    r_storage_file sf("gop_blocks_test.nts");

    r_nullable<string> vp;
    vp.set_value(string("vparams"));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);

    int64_t base = _wall_now_ms() - 20000;
    for(int i = 0; i < 100; ++i)
    {
        vector<uint8_t> frame(8000, (uint8_t)i);
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), (i % 30) == 0, base + i * 33, i * 33);
    }
    const int64_t newest = base + 99 * 33;

    r_storage_file_reader sfr("gop_blocks_test.nts");
    auto got = _answer_indexes(sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, newest + 3000, newest + 30000, true));
    RTF_ASSERT(got.size() == 10);   // 90..99: the newest key frame is 90
    RTF_ASSERT(got.front() == 90 && got.back() == 99);
}

// A recording with no frames answers empty with the flag, and doesn't throw.
void test_r_storage::test_r_storage_file_query_newest_gop_empty()
{
    r_storage_file::allocate("gop_empty_test.nts", 65536, 10);

    r_storage_file_reader sfr("gop_empty_test.nts");
    vector<uint8_t> buf;
    RTF_ASSERT_NO_THROW(buf = sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, _wall_now_ms(), _wall_now_ms() + 30000, true));
    RTF_ASSERT(_answer_indexes(buf).empty());
}

// Async writes: frame n carries n in its first two bytes, so a readback shows
// whether every frame reached storage, once, in order.
static vector<uint8_t> _indexed_frame(int n, size_t size)
{
    vector<uint8_t> f(size, 0x5A);
    f[0] = (uint8_t)(n & 0xFF);
    f[1] = (uint8_t)((n >> 8) & 0xFF);
    return f;
}

static vector<int> _stored_indexes(const string& file_name, r_storage_media_type media_type, int64_t start_ts, int64_t end_ts)
{
    r_storage_file_reader sfr(file_name);
    auto buf = sfr.query(media_type, start_ts, end_ts);
    uint32_t version = 0;
    auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
    vector<int> out;
    for(size_t i = 0; i < bt["frames"].size(); ++i)
    {
        auto d = bt["frames"][i]["data"].get_blob();
        out.push_back((int)d[0] | ((int)d[1] << 8));
    }
    return out;
}

static vector<int> _zero_to(int n)
{
    vector<int> v(n);
    iota(v.begin(), v.end(), 0);
    return v;
}

// Every queued frame reaches storage, in order, across several blocks; the
// returned ts is the stored one; the written edge catches up by stop.
void test_r_storage::test_r_storage_file_async_writes_reach_storage()
{
    r_storage_file::allocate("ts_test.nts", 65536, 20);
    r_storage_file sf("ts_test.nts");

    r_nullable<string> vp;
    vp.set_value(string("vparams"));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);

    RTF_ASSERT(sf.written_video_ts() == -1);

    sf.start_async_writes(1024 * 1024);

    const int N = 200;
    int64_t base = _wall_now_ms() - 20000;
    for(int i = 0; i < N; ++i)
    {
        auto f = _indexed_frame(i, 2000);
        auto stored = sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, f.data(), f.size(), (i % 30) == 0, base + i * 33, i * 33);
        RTF_ASSERT(stored == base + i * 33);
    }
    RTF_ASSERT(sf.last_video_ts() == base + (N - 1) * 33);

    sf.stop_async_writes();

    RTF_ASSERT(sf.written_video_ts() == base + (N - 1) * 33);
    RTF_ASSERT(sf.written_video_arrival_time().time_since_epoch().count() > 0);
    RTF_ASSERT(_stored_indexes("ts_test.nts", R_STORAGE_MEDIA_TYPE_VIDEO, base - 1, base + N * 33) == _zero_to(N));
}

// A queue too small for one frame: write_frame() waits for the writer each
// time instead of dropping anything, or letting the queue grow.
void test_r_storage::test_r_storage_file_async_full_queue_waits()
{
    r_storage_file::allocate("ts_test.nts", 65536, 20);
    r_storage_file sf("ts_test.nts");

    r_nullable<string> vp;
    vp.set_value(string("vparams"));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);

    sf.start_async_writes(1);

    const int N = 150;
    int64_t base = _wall_now_ms() - 20000;
    for(int i = 0; i < N; ++i)
    {
        auto f = _indexed_frame(i, 3000);
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, f.data(), f.size(), (i % 30) == 0, base + i * 33, i * 33);
        // The bound holds: write_frame(i) returns only once frame i-1 left the
        // queue, and the writer takes a frame only after writing the one
        // before, so frame i-2 is written.
        if(i >= 2)
            RTF_ASSERT(sf.written_video_ts() >= base + (i - 2) * 33);
    }

    sf.stop_async_writes();

    RTF_ASSERT(_stored_indexes("ts_test.nts", R_STORAGE_MEDIA_TYPE_VIDEO, base - 1, base + N * 33) == _zero_to(N));
}

// Audio and video written from two threads at once (as a camera's pipeline
// does) share the one writer thread; each stream stays complete and in order.
void test_r_storage::test_r_storage_file_async_audio_and_video()
{
    r_storage_file::allocate("ts_test.nts", 65536, 30);
    r_storage_file sf("ts_test.nts");

    r_nullable<string> vp;
    vp.set_value(string("vparams"));
    auto vwc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);
    r_nullable<string> ap;
    ap.set_value(string("aparams"));
    auto awc = sf.create_write_context("aac", ap, R_STORAGE_MEDIA_TYPE_AUDIO);

    sf.start_async_writes(64 * 1024);

    const int N = 300;
    int64_t base = _wall_now_ms() - 20000;
    thread vt([&]() {
        for(int i = 0; i < N; ++i)
        {
            auto f = _indexed_frame(i, 1500);
            sf.write_frame(vwc, R_STORAGE_MEDIA_TYPE_VIDEO, f.data(), f.size(), (i % 30) == 0, base + i * 33, i * 33);
        }
    });
    thread at([&]() {
        for(int i = 0; i < N; ++i)
        {
            auto f = _indexed_frame(i, 400);
            sf.write_frame(awc, R_STORAGE_MEDIA_TYPE_AUDIO, f.data(), f.size(), true, base + i * 20, i * 20);
        }
    });
    vt.join();
    at.join();

    sf.stop_async_writes();

    RTF_ASSERT(_stored_indexes("ts_test.nts", R_STORAGE_MEDIA_TYPE_VIDEO, base - 1, base + N * 33) == _zero_to(N));
    RTF_ASSERT(_stored_indexes("ts_test.nts", R_STORAGE_MEDIA_TYPE_AUDIO, base - 1, base + N * 20) == _zero_to(N));
}

// Writes racing stop_async_writes(): while the queue drains they wait for it,
// so a synchronous write never lands ahead of older queued frames (nanots
// would reject the queued ones as out of order, losing them).
void test_r_storage::test_r_storage_file_async_write_during_stop()
{
    r_storage_file::allocate("ts_test.nts", 65536, 40);
    r_storage_file sf("ts_test.nts");

    r_nullable<string> vp;
    vp.set_value(string("vparams"));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);

    int64_t base = _wall_now_ms() - 30000;
    auto write = [&](int i) {
        auto f = _indexed_frame(i, 2000);
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, f.data(), f.size(), (i % 30) == 0, base + i * 33, i * 33);
    };

    // A backlog for the stop to drain.
    sf.start_async_writes(4 * 1024 * 1024);
    const int N = 600;
    for(int i = 0; i < N / 2; ++i)
        write(i);

    thread stopper([&]() { sf.stop_async_writes(); });
    for(int i = N / 2; i < N; ++i)
        RTF_ASSERT_NO_THROW(write(i));
    stopper.join();

    RTF_ASSERT(_stored_indexes("ts_test.nts", R_STORAGE_MEDIA_TYPE_VIDEO, base - 1, base + N * 33) == _zero_to(N));
}

// After a stop, writes are synchronous again and continue the same stream;
// async can be started again on the same file.
void test_r_storage::test_r_storage_file_sync_after_async_stop()
{
    r_storage_file::allocate("ts_test.nts", 65536, 20);
    r_storage_file sf("ts_test.nts");

    r_nullable<string> vp;
    vp.set_value(string("vparams"));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);

    int64_t base = _wall_now_ms() - 20000;
    auto write = [&](int i) {
        auto f = _indexed_frame(i, 2000);
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, f.data(), f.size(), (i % 30) == 0, base + i * 33, i * 33);
    };

    sf.start_async_writes(256 * 1024);
    for(int i = 0; i < 50; ++i)
        write(i);
    sf.stop_async_writes();
    sf.stop_async_writes();  // idempotent

    for(int i = 50; i < 100; ++i)
        RTF_ASSERT_NO_THROW(write(i));
    RTF_ASSERT(sf.written_video_ts() == base + 99 * 33);  // synchronous: written at once

    sf.start_async_writes(256 * 1024);
    for(int i = 100; i < 150; ++i)
        write(i);
    sf.stop_async_writes();

    RTF_ASSERT(_stored_indexes("ts_test.nts", R_STORAGE_MEDIA_TYPE_VIDEO, base - 1, base + 150 * 33) == _zero_to(150));
}

#if 0

static int _random()
{
    static std::mt19937 gen{std::random_device{}()};
    return (int)(gen() & 0x7fffffff);
}

void test_r_storage::test_r_dumbdex_writing()
{

    vector<uint8_t> buffer(1024*1024);

    r_dumbdex d("foo", &buffer[0], 1000);

    for(int i = 0; i < 1000; ++i)
        d._push_free_block(i);

    for(int i = 0; i < 10000; ++i)
        d.insert(_random() % 65535);

}

template<typename T1, typename T2>
pair<T1, T2> mp(T1 a, T2 b)
{
    return make_pair(a, b);
}

void test_r_storage::test_r_dumbdex_consistency()
{

    const size_t MAX_INDEXES = 8;
    vector<uint8_t> buffer(sizeof(uint32_t) + (MAX_INDEXES * INDEX_ELEMENT_SIZE) + sizeof(uint32_t) + (MAX_INDEXES * FREEDEX_ELEMENT_SIZE));

    r_dumbdex::allocate("bar", &buffer[0], buffer.size(), MAX_INDEXES);

    r_dumbdex d("bar", &buffer[0], 8);

    auto blk = d.insert(10);
    RTF_ASSERT(blk == 1);
    blk = d.insert(20);
    RTF_ASSERT(blk == 2);
    blk = d.insert(30);
    RTF_ASSERT(blk == 3);
    blk = d.insert(40);
    RTF_ASSERT(blk == 4);
    blk = d.insert(50);
    RTF_ASSERT(blk == 5);
    blk = d.insert(60);
    RTF_ASSERT(blk == 6);

    RTF_ASSERT(
        d._verify_index_state(
            {mp(10, 1),mp(20, 2),mp(30, 3),mp(40, 4),mp(50, 5),mp(60, 6)}
        ) == true
    );

    d.remove(10);

    RTF_ASSERT(
        d._verify_index_state(
            {mp(20, 2),mp(30, 3),mp(40, 4),mp(50, 5),mp(60, 6)}
        ) == true
    );

    d.insert(35);

    RTF_ASSERT(
        d._verify_index_state(
            {mp(20, 2),mp(30, 3),mp(35, 1),mp(40, 4),mp(50, 5),mp(60, 6)}
        ) == true
    );

    d.insert(70);

    RTF_ASSERT(
        d._verify_index_state(
            {mp(20, 2),mp(30, 3),mp(35, 1),mp(40, 4),mp(50, 5),mp(60, 6),mp(70, 7)}
        ) == true
    );

    d.insert(80);

    RTF_ASSERT(
        d._verify_index_state(
            {mp(20, 2),mp(30, 3),mp(35, 1),mp(40, 4),mp(50, 5),mp(60, 6),mp(70, 7),mp(80, 8)}
        ) == true
    );

    d.insert(75);

    RTF_ASSERT(
        d._verify_index_state(
            {mp(30, 3),mp(35, 1),mp(40, 4),mp(50, 5),mp(60, 6),mp(70, 7),mp(75,2),mp(80, 8)}
        ) == true
    );

    d.insert(10);

    RTF_ASSERT(
        d._verify_index_state(
            {mp(10, 3),mp(35, 1),mp(40, 4),mp(50, 5),mp(60, 6),mp(70, 7),mp(75,2),mp(80, 8)}
        ) == true
    );

    d.insert(90);

    RTF_ASSERT(
        d._verify_index_state(
            {mp(35, 1),mp(40, 4),mp(50, 5),mp(60, 6),mp(70, 7),mp(75, 2),mp(80, 8),mp(90, 3)}
        ) == true
    );

    d.remove(90);

    RTF_ASSERT(
        d._verify_index_state(
            {mp(35, 1),mp(40, 4),mp(50, 5),mp(60, 6),mp(70, 7),mp(75, 2),mp(80, 8)}
        ) == true
    );

    d.insert(72);

    RTF_ASSERT(
        d._verify_index_state(
            {mp(35, 1),mp(40, 4),mp(50, 5),mp(60, 6),mp(70, 7),mp(72, 3),mp(75, 2),mp(80, 8)}
        ) == true
    );

    {
        auto i = d.find_lower_bound(51);

        auto p = *i;
        RTF_ASSERT(p.first == 60);

        i.next();
        i.next();

        p = *i;
        RTF_ASSERT(p.first == 72);
        RTF_ASSERT(p.second == 3);
    }

    {
        auto i = d.begin();

        auto p = *i;
        RTF_ASSERT(p.first == 35);
        RTF_ASSERT(p.second == 1);

        RTF_ASSERT(d.find_lower_bound(81) == d.end());
    }

    d.remove(80);
    d.remove(75);
    d.remove(72);
    d.remove(70);
    d.remove(60);
    d.remove(50);
    d.remove(40);
    d.remove(35);

    // freedex should look like: 7, 2, 3, 8, 6, 5, 4, 1

    d.insert(1);

    RTF_ASSERT(
        d._verify_index_state(
            {mp(1, 1)}
        ) == true
    );

}

void test_r_storage::test_r_dumbdex_size_methods()
{

    RTF_ASSERT(r_dumbdex::_index_entry_size() == r_dumbdex::_freedex_entry_size());
    RTF_ASSERT(r_dumbdex::_index_entry_size() == 10);
    RTF_ASSERT(r_dumbdex::max_indexes_within(1024) == 84);
    RTF_ASSERT(r_dumbdex::max_indexes_within(1048576) == 87380);

}

void test_r_storage::test_r_ind_block_private_getters()
{

    std::vector<uint8_t> buffer(8192);

    r_ind_block::initialize_block(&buffer[0], buffer.size(), 16, 123456789, "flv", "your mom", "voc", "your grandmom");

    r_ind_block blk(&buffer[0], buffer.size());

    RTF_ASSERT(blk._read_n_valid_entries() == 0);
    RTF_ASSERT(blk._read_n_entries() == 16);
    RTF_ASSERT(blk._read_base_time() == 123456789);
    RTF_ASSERT(blk._read_video_codec_name() == "flv");
    RTF_ASSERT(blk._read_video_codec_parameters() == "your mom");
    RTF_ASSERT(blk._read_audio_codec_name() == "voc");
    RTF_ASSERT(blk._read_audio_codec_parameters() == "your grandmom");

}

void test_r_storage::test_r_dumbdex_full()
{

    const size_t MAX_INDEXES = 8;
    vector<uint8_t> buffer(sizeof(uint32_t) + (MAX_INDEXES * INDEX_ELEMENT_SIZE) + sizeof(uint32_t) + (MAX_INDEXES * FREEDEX_ELEMENT_SIZE));

    r_dumbdex::allocate("baz", &buffer[0], buffer.size(), MAX_INDEXES);

    r_dumbdex d("baz", &buffer[0], 8);

    auto blk = d.insert(1000);
    RTF_ASSERT(blk == 1);

    blk = d.insert(1010);
    RTF_ASSERT(blk == 2);

    blk = d.insert(1020);
    RTF_ASSERT(blk == 3);

    blk = d.insert(1030);
    RTF_ASSERT(blk == 4);

    blk = d.insert(1040);
    RTF_ASSERT(blk == 5);

    blk = d.insert(1050);
    RTF_ASSERT(blk == 6);

    blk = d.insert(1060);
    RTF_ASSERT(blk == 7);

    blk = d.insert(1070);
    RTF_ASSERT(blk == 8);

    // full, so get from beginning
    blk = d.insert(1090);
    RTF_ASSERT(blk == 1);

    blk = d.insert(1100);
    RTF_ASSERT(blk == 2);

    blk = d.insert(1110);
    RTF_ASSERT(blk == 3);

    blk = d.insert(1120);
    RTF_ASSERT(blk == 4);

    blk = d.insert(1130);
    RTF_ASSERT(blk == 5);

    blk = d.insert(1140);
    RTF_ASSERT(blk == 6);

    blk = d.insert(1150);
    RTF_ASSERT(blk == 7);

    blk = d.insert(1160);
    RTF_ASSERT(blk == 8);

    blk = d.insert(1170);
    RTF_ASSERT(blk == 1);

}

void test_r_storage::test_r_dumbdex_query_first_element()
{

    const size_t MAX_INDEXES = 17;
    vector<uint8_t> buffer(sizeof(uint32_t) + (MAX_INDEXES * INDEX_ELEMENT_SIZE) + sizeof(uint32_t) + (MAX_INDEXES * FREEDEX_ELEMENT_SIZE));

    r_dumbdex::allocate("baz", &buffer[0], buffer.size(), MAX_INDEXES);

    r_dumbdex d("baz", &buffer[0], 17);

    d.insert(1000);
    d.insert(1010);
    d.insert(1020);
    d.insert(1030);
    d.insert(1040);
    d.insert(1050);
    d.insert(1060);
    d.insert(1070);
    d.insert(1090);
    d.insert(1100);
    d.insert(1110);
    d.insert(1120);
    d.insert(1130);
    d.insert(1140);
    d.insert(1150);
    d.insert(1160);
    d.insert(1170);

    auto i = d.find_lower_bound(1000);

    RTF_ASSERT((*i).first == 1000);

}

void test_r_storage::test_r_ind_block_basic_iteration()
{
    vector<uint8_t> buffer(1024*1024);

    r_ind_block::initialize_block(&buffer[0], buffer.size(), 8, 0, "flv", "your mom", "voc", "your grandmom");

    r_ind_block blk(&buffer[0], buffer.size());

    vector<uint8_t> input_frame_1(1024);
    iota(begin(input_frame_1), end(input_frame_1), 0);

    vector<uint8_t> input_frame_2(1024);
    iota(rbegin(input_frame_2), rend(input_frame_2), 0);

    blk.append(&input_frame_1[0], input_frame_1.size(), 0, 1);
    blk.append(&input_frame_2[0], input_frame_2.size(), 0, 2);
    blk.append(&input_frame_1[0], input_frame_1.size(), 0, 3);
    blk.append(&input_frame_2[0], input_frame_2.size(), 0, 4);
    blk.append(&input_frame_1[0], input_frame_1.size(), 0, 5);
    blk.append(&input_frame_2[0], input_frame_2.size(), 0, 6);
    blk.append(&input_frame_1[0], input_frame_1.size(), 0, 7);
    blk.append(&input_frame_2[0], input_frame_2.size(), 0, 8);

//    RTF_ASSERT_THROWS(blk.append(&input_frame_1[0], input_frame_1.size(), 0, 9), r_exception);

    auto i = blk.begin();

    auto f1 = *i;

    RTF_ASSERT(f1.stream_id == 0);
    RTF_ASSERT(f1.ts == 1);
    RTF_ASSERT(f1.block_size == 1024);
    RTF_ASSERT(memcmp(f1.block, &input_frame_1[0], 1024) == 0);
    RTF_ASSERT(f1.video_codec_name == "flv");
    RTF_ASSERT(f1.video_codec_parameters == "your mom");
    RTF_ASSERT(f1.audio_codec_name == "voc");
    RTF_ASSERT(f1.audio_codec_parameters == "your grandmom");

    i.next();

    auto f2 = *i;

    RTF_ASSERT(f2.stream_id == 0);
    RTF_ASSERT(f2.ts == 2);
    RTF_ASSERT(f2.block_size == 1024);
    RTF_ASSERT(memcmp(f2.block, &input_frame_2[0], 1024) == 0);
    RTF_ASSERT(f2.video_codec_name == "flv");
    RTF_ASSERT(f2.video_codec_parameters == "your mom");
    RTF_ASSERT(f2.audio_codec_name == "voc");
    RTF_ASSERT(f2.audio_codec_parameters == "your grandmom");

    i.next();

    auto f3 = *i;

    RTF_ASSERT(f3.stream_id == 0);
    RTF_ASSERT(f3.ts == 3);
    RTF_ASSERT(f3.block_size == 1024);
    RTF_ASSERT(memcmp(f3.block, &input_frame_1[0], 1024) == 0);
    RTF_ASSERT(f3.video_codec_name == "flv");
    RTF_ASSERT(f3.video_codec_parameters == "your mom");
    RTF_ASSERT(f3.audio_codec_name == "voc");
    RTF_ASSERT(f3.audio_codec_parameters == "your grandmom");

    i.next();
    i.next();
    i.next();
    i.next();
    i.prev();

    auto f4 = *i;

    RTF_ASSERT(f4.stream_id == 0);
    RTF_ASSERT(f4.ts == 6);
    RTF_ASSERT(f4.block_size == 1024);
    RTF_ASSERT(memcmp(f4.block, &input_frame_2[0], 1024) == 0);
    RTF_ASSERT(f4.video_codec_name == "flv");
    RTF_ASSERT(f4.video_codec_parameters == "your mom");
    RTF_ASSERT(f4.audio_codec_name == "voc");
    RTF_ASSERT(f4.audio_codec_parameters == "your grandmom");

    i.next();
    i.next();
    RTF_ASSERT(i.valid());
    // Note: It is valid to move to the end sentinel, but once there you are in an invalid position.
    RTF_ASSERT(i.next());
    RTF_ASSERT(i.valid()==false);
    RTF_ASSERT(i.prev());
    RTF_ASSERT(i.valid()==true);

    i = blk.begin();

    RTF_ASSERT(i.valid());
    // Note: It is invalid to invalid to move before begin().
    RTF_ASSERT(i.prev()==false);

}

void test_r_storage::test_r_ind_block_find_lower_bound()
{

    vector<uint8_t> buffer(1024*1024);

    r_ind_block::initialize_block(&buffer[0], buffer.size(), 8, 0, "flv", "your mom", "voc", "your grandmom");

    r_ind_block blk(&buffer[0], buffer.size());

    vector<uint8_t> input_frame_1(1024);
    iota(begin(input_frame_1), end(input_frame_1), 0);

    vector<uint8_t> input_frame_2(1024);
    iota(rbegin(input_frame_2), rend(input_frame_2), 0);

    blk.append(&input_frame_1[0], input_frame_1.size(), 0, 10);
    blk.append(&input_frame_2[0], input_frame_2.size(), 0, 20);
    blk.append(&input_frame_1[0], input_frame_1.size(), 0, 30);
    blk.append(&input_frame_2[0], input_frame_2.size(), 0, 40);
    blk.append(&input_frame_1[0], input_frame_1.size(), 0, 50);
    blk.append(&input_frame_2[0], input_frame_2.size(), 0, 60);
    blk.append(&input_frame_1[0], input_frame_1.size(), 0, 70);
    blk.append(&input_frame_2[0], input_frame_2.size(), 0, 80);

    // find the first element that exists...
    auto i = blk.find_lower_bound(10);

    auto f1 = *i;

    RTF_ASSERT(f1.stream_id == 0);
    RTF_ASSERT(f1.ts == 10);
    RTF_ASSERT(f1.block_size == 1024);
    RTF_ASSERT(memcmp(f1.block, &input_frame_1[0], 1024) == 0);
    RTF_ASSERT(f1.video_codec_name == "flv");
    RTF_ASSERT(f1.video_codec_parameters == "your mom");
    RTF_ASSERT(f1.audio_codec_name == "voc");
    RTF_ASSERT(f1.audio_codec_parameters == "your grandmom");

    // find the last element that exists...
    i = blk.find_lower_bound(80);

    f1 = *i;

    RTF_ASSERT(f1.stream_id == 0);
    RTF_ASSERT(f1.ts == 80);
    RTF_ASSERT(f1.block_size == 1024);
    RTF_ASSERT(memcmp(f1.block, &input_frame_2[0], 1024) == 0);
    RTF_ASSERT(f1.video_codec_name == "flv");
    RTF_ASSERT(f1.video_codec_parameters == "your mom");
    RTF_ASSERT(f1.audio_codec_name == "voc");
    RTF_ASSERT(f1.audio_codec_parameters == "your grandmom");

    // find a middle element that exists...
    i = blk.find_lower_bound(50);

    f1 = *i;

    RTF_ASSERT(f1.stream_id == 0);
    RTF_ASSERT(f1.ts == 50);
    RTF_ASSERT(f1.block_size == 1024);
    RTF_ASSERT(memcmp(f1.block, &input_frame_1[0], 1024) == 0);
    RTF_ASSERT(f1.video_codec_name == "flv");
    RTF_ASSERT(f1.video_codec_parameters == "your mom");
    RTF_ASSERT(f1.audio_codec_name == "voc");
    RTF_ASSERT(f1.audio_codec_parameters == "your grandmom");

    // find a middle element that doesnt exist...
    i = blk.find_lower_bound(45);

    f1 = *i;

    RTF_ASSERT(f1.stream_id == 0);
    RTF_ASSERT(f1.ts == 50);
    RTF_ASSERT(f1.block_size == 1024);
    RTF_ASSERT(memcmp(f1.block, &input_frame_1[0], 1024) == 0);
    RTF_ASSERT(f1.video_codec_name == "flv");
    RTF_ASSERT(f1.video_codec_parameters == "your mom");
    RTF_ASSERT(f1.audio_codec_name == "voc");
    RTF_ASSERT(f1.audio_codec_parameters == "your grandmom");

    // find an element before the first...
    i = blk.find_lower_bound(9);

    f1 = *i;

    RTF_ASSERT(f1.stream_id == 0);
    RTF_ASSERT(f1.ts == 10);
    RTF_ASSERT(f1.block_size == 1024);
    RTF_ASSERT(memcmp(f1.block, &input_frame_1[0], 1024) == 0);
    RTF_ASSERT(f1.video_codec_name == "flv");
    RTF_ASSERT(f1.video_codec_parameters == "your mom");
    RTF_ASSERT(f1.audio_codec_name == "voc");
    RTF_ASSERT(f1.audio_codec_parameters == "your grandmom");

    // find an element after the last...
    i = blk.find_lower_bound(81);
    RTF_ASSERT(i.valid() == false);

}

void test_r_storage::test_r_rel_block_append()
{

    vector<uint8_t> src(1024);
    std::iota(begin(src), end(src), 0);

    vector<uint8_t> buffer(1024*1024);

    auto dst = buffer.data();

    auto after = r_rel_block::append(dst, src.data(), src.size(), 10, 1);

    RTF_ASSERT(after - dst == (int)(src.size() + 13));

    RTF_ASSERT(*(uint64_t*)dst == 10);

    RTF_ASSERT(*(dst + 8) == 1);

    dst = after;

    after = r_rel_block::append(dst, src.data(), src.size(), 20, 0);

    RTF_ASSERT(after - dst == (int)(src.size() + 13));

    RTF_ASSERT(*(uint64_t*)dst == 20);

    RTF_ASSERT(*(dst + 8) == 0);

}

void test_r_storage::test_r_rel_block_basic_iteration()
{

    vector<uint8_t> src(1024);
    std::iota(begin(src), end(src), 0);

    vector<uint8_t> buffer(1024*1024);

    auto dst = buffer.data();

    auto after = r_rel_block::append(dst, src.data(), src.size(), 10, 1);
    dst = after;
    after = r_rel_block::append(dst, src.data(), src.size(), 20, 0);
    dst = after;
    after = r_rel_block::append(dst, src.data(), src.size(), 30, 0);
    dst = after;
    after = r_rel_block::append(dst, src.data(), src.size(), 40, 0);
    dst = after;
    after = r_rel_block::append(dst, src.data(), src.size(), 50, 1);
    dst = after;
    after = r_rel_block::append(dst, src.data(), src.size(), 60, 0);
    dst = after;
    after = r_rel_block::append(dst, src.data(), src.size(), 70, 0);
    dst = after;
    after = r_rel_block::append(dst, src.data(), src.size(), 80, 0);

    // Note: the user of this class must keep track of the new top after appends and thus is
    // maintaining all knowledge of the size.
    r_rel_block blk(buffer.data(), after - buffer.data());

    auto i = blk.begin();
    RTF_ASSERT(i.valid());

    auto f1 = *i;
    RTF_ASSERT(f1.flags == 1);
    RTF_ASSERT(f1.ts == 10);
    RTF_ASSERT(f1.size = 1024);
    RTF_ASSERT(f1.data != nullptr);

    i.next();

    f1 = *i;
    RTF_ASSERT(f1.flags == 0);
    RTF_ASSERT(f1.ts == 20);
    RTF_ASSERT(f1.size = 1024);
    RTF_ASSERT(f1.data != nullptr);

    i.next();

    f1 = *i;
    RTF_ASSERT(f1.flags == 0);
    RTF_ASSERT(f1.ts == 30);
    RTF_ASSERT(f1.size = 1024);
    RTF_ASSERT(f1.data != nullptr);

    i.next();

    f1 = *i;
    RTF_ASSERT(f1.flags == 0);
    RTF_ASSERT(f1.ts == 40);
    RTF_ASSERT(f1.size = 1024);
    RTF_ASSERT(f1.data != nullptr);

    i.next();

    f1 = *i;
    RTF_ASSERT(f1.flags == 1);
    RTF_ASSERT(f1.ts == 50);
    RTF_ASSERT(f1.size = 1024);
    RTF_ASSERT(f1.data != nullptr);

    i.next();

    f1 = *i;
    RTF_ASSERT(f1.flags == 0);
    RTF_ASSERT(f1.ts == 60);
    RTF_ASSERT(f1.size = 1024);
    RTF_ASSERT(f1.data != nullptr);

    i.next();

    f1 = *i;
    RTF_ASSERT(f1.flags == 0);
    RTF_ASSERT(f1.ts == 70);
    RTF_ASSERT(f1.size = 1024);
    RTF_ASSERT(f1.data != nullptr);

    i.next();

    f1 = *i;
    RTF_ASSERT(f1.flags == 0);
    RTF_ASSERT(f1.ts == 80);
    RTF_ASSERT(f1.size = 1024);
    RTF_ASSERT(f1.data != nullptr);

    i.prev();

    f1 = *i;
    RTF_ASSERT(f1.flags == 0);
    RTF_ASSERT(f1.ts == 70);
    RTF_ASSERT(f1.size = 1024);
    RTF_ASSERT(f1.data != nullptr);

    i.prev();

    f1 = *i;
    RTF_ASSERT(f1.flags == 0);
    RTF_ASSERT(f1.ts == 60);
    RTF_ASSERT(f1.size = 1024);
    RTF_ASSERT(f1.data != nullptr);

    i.next();
    i.next();
    i.next();

    RTF_ASSERT(i.valid() == false);

}

void test_r_storage::test_r_storage_file_basic()
{

    {
        r_storage_file::allocate("test_file.rvd", 65536, 10);

        r_storage_file sf("test_file.rvd");

        vector<uint8_t> frame(256);
        std::iota(begin(frame), end(frame), 0);

        r_nullable<string> vp = string("vparam"), ap = string("aparam");
        r_nullable<string> acn = string("aname");
        auto wc = sf.create_write_context("vname", vp, acn, ap);

        int64_t ts = 100, pts = 100;
        for(int i = 0; i < 10000; ++i)
        {
            sf.write_frame(
                wc,
                R_STORAGE_MEDIA_TYPE_VIDEO,
                frame.data(),
                frame.size() - (_random() % 32),
                (pts % 100) == 0,
                ts,
                pts
            );

            ts += 33;
            pts += 10;
        }
    }

    r_storage_file_reader sfr("test_file.rvd");

    auto gop_starts = sfr.key_frame_start_times(R_STORAGE_MEDIA_TYPE_VIDEO);

    auto first_ts = gop_starts.front();
    auto last_ts = gop_starts.back();

    auto result = sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, first_ts + 50, last_ts - 50);

    RTF_ASSERT(result.size() > 0);

}

static vector<pair<int64_t, int64_t>> _query_segments(const string& file_name)
{
    r_storage_file_reader sfr(file_name);
    return sfr.query_segments(R_STORAGE_MEDIA_TYPE_VIDEO);
}


static bool _validate_segments(const string& file_name, const vector<pair<int64_t, int64_t>>& segments)
{
    auto actual = _query_segments(file_name);
    if(actual != segments)
    {
        cout << "Expected: {";
        for(auto& s : segments)
            cout << "{" << s.first << "," << s.second << "},";
        cout << "}" << endl;

        cout << "Actual: {";
        for(auto& s : actual)
            cout << "{" << s.first << "," << s.second << "},";
        cout << "}" << endl;
    }
    return actual == segments;
}

static bool _validate_n_segments(const string& file_name, int n)
{
    auto actual = _query_segments(file_name);
    return (int)actual.size() == n;
}

void test_r_storage::test_r_storage_file_remove_single_block_from_middle()
{

    {
        r_storage_file::allocate("test_file.rvd", 65536, 15);

        r_storage_file sf("test_file.rvd");

        vector<uint8_t> frame(45000);
        std::iota(begin(frame), end(frame), 0);

        r_nullable<string> vp = string("vparam"), ap = string("aparam");
        r_nullable<string> acn = string("aname");
        auto wc = sf.create_write_context("vname", vp, acn, ap);

        int64_t ts = 10, pts = 100;
        for(int i = 0; i < 14; ++i)
        {
            sf.write_frame(
                wc,
                R_STORAGE_MEDIA_TYPE_VIDEO,
                frame.data(),
                frame.size() - (_random() % 32),
                true,
                ts,
                pts
            );

            ts += 10;
            pts += 10;
        }

        sf.finalize(wc);

        RTF_ASSERT(_validate_segments("test_file.rvd", {{10, 140}}));

        sf.remove_blocks(60, 70);

        RTF_ASSERT(_validate_segments("test_file.rvd", {{10, 60}, {70, 140}}));
    }

}

void test_r_storage::test_r_storage_file_remove_multiple_block_from_middle()
{

    {
        r_storage_file::allocate("test_file.rvd", 65536, 15);

        r_storage_file sf("test_file.rvd");

        vector<uint8_t> frame(45000);
        std::iota(begin(frame), end(frame), 0);

        r_nullable<string> vp = string("vparam"), ap = string("aparam");
        r_nullable<string> acn = string("aname");
        auto wc = sf.create_write_context("vname", vp, acn, ap);

        int64_t ts = 10, pts = 100;
        for(int i = 0; i < 14; ++i)
        {
            sf.write_frame(
                wc,
                R_STORAGE_MEDIA_TYPE_VIDEO,
                frame.data(),
                frame.size() - (_random() % 32),
                true,
                ts,
                pts
            );

            ts += 10;
            pts += 10;
        }

        sf.finalize(wc);

        RTF_ASSERT(_validate_segments("test_file.rvd", {{10, 140}}));

        sf.remove_blocks(60, 90);

        RTF_ASSERT(_validate_segments("test_file.rvd", {{10, 60}, {90, 140}}));
    }

}

void test_r_storage::test_r_storage_file_remove_single_block_from_front()
{

    {
        r_storage_file::allocate("test_file.rvd", 65536, 15);

        r_storage_file sf("test_file.rvd");

        vector<uint8_t> frame(45000);
        std::iota(begin(frame), end(frame), 0);

        r_nullable<string> vp = string("vparam"), ap = string("aparam");
        r_nullable<string> acn = string("aname");
        auto wc = sf.create_write_context("vname", vp, acn, ap);

        int64_t ts = 10, pts = 100;
        for(int i = 0; i < 14; ++i)
        {
            sf.write_frame(
                wc,
                R_STORAGE_MEDIA_TYPE_VIDEO,
                frame.data(),
                frame.size() - (_random() % 32),
                true,
                ts,
                pts
            );

            ts += 10;
            pts += 10;
        }

        sf.finalize(wc);

        RTF_ASSERT(_validate_segments("test_file.rvd", {{10, 140}}));

        sf.remove_blocks(10, 20);

        RTF_ASSERT(_validate_segments("test_file.rvd", {{20, 140}}));
    }

}

void test_r_storage::test_r_storage_file_remove_multiple_block_from_front()
{

    {
        r_storage_file::allocate("test_file.rvd", 65536, 15);

        r_storage_file sf("test_file.rvd");

        vector<uint8_t> frame(45000);
        std::iota(begin(frame), end(frame), 0);

        r_nullable<string> vp = string("vparam"), ap = string("aparam");
        r_nullable<string> acn = string("aname");
        auto wc = sf.create_write_context("vname", vp, acn, ap);

        int64_t ts = 10, pts = 100;
        for(int i = 0; i < 14; ++i)
        {
            sf.write_frame(
                wc,
                R_STORAGE_MEDIA_TYPE_VIDEO,
                frame.data(),
                frame.size() - (_random() % 32),
                true,
                ts,
                pts
            );

            ts += 10;
            pts += 10;
        }

        sf.finalize(wc);

        RTF_ASSERT(_validate_segments("test_file.rvd", {{10, 140}}));

        sf.remove_blocks(10, 40);

        RTF_ASSERT(_validate_segments("test_file.rvd", {{40, 140}}));
    }

}

void test_r_storage::test_r_storage_file_fail_remove_single_block_from_end()
{

    {
        r_storage_file::allocate("test_file.rvd", 65536, 15);

        r_storage_file sf("test_file.rvd");

        vector<uint8_t> frame(45000);
        std::iota(begin(frame), end(frame), 0);

        r_nullable<string> vp = string("vparam"), ap = string("aparam");
        r_nullable<string> acn = string("aname");
        auto wc = sf.create_write_context("vname", vp, acn, ap);

        int64_t ts = 10, pts = 100;
        for(int i = 0; i < 14; ++i)
        {
            sf.write_frame(
                wc,
                R_STORAGE_MEDIA_TYPE_VIDEO,
                frame.data(),
                frame.size() - (_random() % 32),
                true,
                ts,
                pts
            );

            ts += 10;
            pts += 10;
        }

        sf.finalize(wc);

        RTF_ASSERT(_validate_segments("test_file.rvd", {{10, 140}}));

        RTF_ASSERT(sf.remove_blocks(140, 150) == 0);
    }

}

void test_r_storage::test_r_storage_file_remove_whole_segment()
{

    {
        r_storage_file::allocate("test_file.rvd", 65536, 15);

        vector<uint8_t> frame(45000);
        std::iota(begin(frame), end(frame), 0);
        r_nullable<string> vp = string("vparam"), ap = string("aparam");
        r_nullable<string> acn = string("aname");
        int64_t ts = 10, pts = 100;

        {
            r_storage_file sf("test_file.rvd");
            auto wc = sf.create_write_context("vname", vp, acn, ap);

            for(int i = 0; i < 3; ++i)
            {
                sf.write_frame(
                    wc,
                    R_STORAGE_MEDIA_TYPE_VIDEO,
                    frame.data(),
                    frame.size() - (_random() % 32),
                    true,
                    ts,
                    pts
                );

                ts += 10;
                pts += 10;
            }

            sf.finalize(wc);
        }

        {
            r_storage_file sf("test_file.rvd");
            auto wc = sf.create_write_context("vname", vp, acn, ap);
            for(int i = 0; i < 8; ++i)
            {
                sf.write_frame(
                    wc,
                    R_STORAGE_MEDIA_TYPE_VIDEO,
                    frame.data(),
                    frame.size() - (_random() % 32),
                    true,
                    ts,
                    pts
                );

                ts += 10;
                pts += 10;
            }

            sf.finalize(wc);
        }

        {
            r_storage_file sf("test_file.rvd");
            auto wc = sf.create_write_context("vname", vp, acn, ap);
            for(int i = 0; i < 3; ++i)
            {
                sf.write_frame(
                    wc,
                    R_STORAGE_MEDIA_TYPE_VIDEO,
                    frame.data(),
                    frame.size() - (_random() % 32),
                    true,
                    ts,
                    pts
                );

                ts += 10;
                pts += 10;
            }

            sf.finalize(wc);
        }

        {
            r_storage_file sf("test_file.rvd");

            RTF_ASSERT(_validate_segments("test_file.rvd", {{10, 30}, {40, 110}, {120, 140}}));

            sf.remove_blocks(35, 125);

            RTF_ASSERT(_validate_segments("test_file.rvd", {{10, 30}, {130, 140}}));
        }
    }

}

void test_r_storage::test_r_storage_file_remove_whole_segment_realistic()
{

    {
        r_storage_file::allocate("test_file.rvd", 8192, 15);

        vector<uint8_t> frame(256);
        std::iota(begin(frame), end(frame), 0);
        r_nullable<string> vp = string("vparam"), ap = string("aparam");
        r_nullable<string> acn = string("aname");
        int64_t ts = 10, pts = 100;

        {
            r_storage_file sf("test_file.rvd");
            auto wc = sf.create_write_context("vname", vp, acn, ap);

            for(int i = 0; i < 24; ++i)
            {
                sf.write_frame(
                    wc,
                    R_STORAGE_MEDIA_TYPE_VIDEO,
                    frame.data(),
                    frame.size() - (_random() % 32),
                    true,
                    ts,
                    pts
                );

                ts += 1;
                pts += 10;
            }

            sf.finalize(wc);
        }

        {
            r_storage_file sf("test_file.rvd");
            auto wc = sf.create_write_context("vname", vp, acn, ap);
            for(int i = 0; i < 64; ++i)
            {
                sf.write_frame(
                    wc,
                    R_STORAGE_MEDIA_TYPE_VIDEO,
                    frame.data(),
                    frame.size() - (_random() % 32),
                    true,
                    ts,
                    pts
                );

                ts += 1;
                pts += 10;
            }

            sf.finalize(wc);
        }

        {
            r_storage_file sf("test_file.rvd");
            auto wc = sf.create_write_context("vname", vp, acn, ap);
            for(int i = 0; i < 24; ++i)
            {
                sf.write_frame(
                    wc,
                    R_STORAGE_MEDIA_TYPE_VIDEO,
                    frame.data(),
                    frame.size() - (_random() % 32),
                    true,
                    ts,
                    pts
                );

                ts += 1;
                pts += 10;
            }

            sf.finalize(wc);
        }

        {
            r_storage_file sf("test_file.rvd");

            RTF_ASSERT(_validate_segments("test_file.rvd", {{10, 33}, {34, 97}, {98, 121}}));

            sf.remove_blocks(20, 110);

            RTF_ASSERT(_validate_n_segments("test_file.rvd", 2));
        }
    }

}

void test_r_storage::test_r_storage_file_remove_random()
{

    {
        r_storage_file::allocate("test_file.rvd", 131072, 100);

        vector<uint8_t> frame(16384);
        std::iota(begin(frame), end(frame), 0);
        r_nullable<string> vp = string("vparam"), ap = string("aparam");
        r_nullable<string> acn = string("aname");
        int64_t ts = 10, pts = 100;

        {
            r_storage_file sf("test_file.rvd");
            auto wc = sf.create_write_context("vname", vp, acn, ap);

            for(int i = 0; i < 500; ++i)
            {
                sf.write_frame(
                    wc,
                    R_STORAGE_MEDIA_TYPE_VIDEO,
                    frame.data(),
                    frame.size() - (_random() % 2048),
                    true,
                    ts,
                    pts
                );

                ts += 1;
                pts += 10;
            }

            sf.finalize(wc);
        }

        {
            r_storage_file sf("test_file.rvd");

            for(int i = 0; i < 25; ++i)
            {
                auto bs = _random() % 500;
                sf.remove_blocks(bs, bs + 20);
            }
        }

        {
            r_storage_file_reader sfr("test_file.rvd");

            auto segments = sfr.query_segments();

            RTF_ASSERT(segments.size() > 1);
        }
    }

}

void test_r_storage::test_r_storage_file_remove_random_then_write()
{

    {
        r_storage_file::allocate("test_file.rvd", 131072, 100);

        vector<uint8_t> frame(16384);
        std::iota(begin(frame), end(frame), 0);
        r_nullable<string> vp = string("vparam"), ap = string("aparam");
        r_nullable<string> acn = string("aname");
        int64_t ts = 10, pts = 100;

        {
            r_storage_file sf("test_file.rvd");
            auto wc = sf.create_write_context("vname", vp, acn, ap);

            for(int i = 0; i < 500; ++i)
            {
                sf.write_frame(
                    wc,
                    R_STORAGE_MEDIA_TYPE_VIDEO,
                    frame.data(),
                    frame.size() - (_random() % 2048),
                    true,
                    ts,
                    pts
                );

                ts += 1;
                pts += 10;
            }

            sf.finalize(wc);
        }

        {
            r_storage_file sf("test_file.rvd");

            for(int i = 0; i < 25; ++i)
            {
                auto bs = _random() % 500;
                sf.remove_blocks(bs, bs + 20);
            }
        }

        {
            r_storage_file_reader sfr("test_file.rvd");

            auto segments = sfr.query_segments();

            RTF_ASSERT(segments.size() > 1);
        }

        {
            r_storage_file sf("test_file.rvd");
            auto wc = sf.create_write_context("vname", vp, acn, ap);

            for(int i = 0; i < 25000; ++i)
            {
                sf.write_frame(
                    wc,
                    R_STORAGE_MEDIA_TYPE_VIDEO,
                    frame.data(),
                    frame.size() - (_random() % 2048),
                    true,
                    ts,
                    pts
                );

                ts += 1;
                pts += 10;
            }

            sf.finalize(wc);
        }

        {
            r_storage_file_reader sfr("test_file.rvd");

            auto segments = sfr.query_segments();

            RTF_ASSERT(segments.size() == 1);
        }
    }

}

void test_r_storage::test_r_storage_file_fake_camera()
{

    r_storage_file::allocate("ten_mb_file.rvd", 65536, 160);

    int port = RTF_NEXT_PORT();

    auto fc = _create_fc(port);

    auto fct = thread([&](){
        fc->start();
    });
    fct.detach();

    vector<r_arg> arguments;
    add_argument(arguments, "url", r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h264_aac.mp4", port));

    r_gst_source src;
    src.set_args(arguments);

    string video_codec_name, audio_codec_name;
    string video_codec_parameters, audio_codec_parameters;

    shared_ptr<r_storage_file> sf;
    r_storage_write_context ctx;

    src.set_sdp_media_cb([&](const map<string, r_sdp_media>& sdp_media){
        int video_timebase;
        tie(video_codec_name, video_codec_parameters, video_timebase) = sdp_media_map_to_s(VIDEO_MEDIA, sdp_media);

        int audio_timebase;
        tie(audio_codec_name, audio_codec_parameters, audio_timebase) = sdp_media_map_to_s(AUDIO_MEDIA, sdp_media);

        sf = make_shared<r_storage_file>("ten_mb_file.rvd");
        ctx = sf->create_write_context(video_codec_name, video_codec_parameters, audio_codec_name, audio_codec_parameters);
    });

    double framerate = 0.0;
    src.set_pad_added_cb([&](r_media type, const r_pad_info& pad_info){
        if(type == VIDEO_MEDIA)
            framerate = pad_info.framerate.value();
    });

    src.set_video_sample_cb(
        [&](const sample_context& sc, const r_gst_buffer& buffer, bool key, int64_t pts){
            auto mi = buffer.map(r_gst_buffer::MT_READ);
            sf->write_frame(
                ctx,
                R_STORAGE_MEDIA_TYPE_VIDEO,
                mi.data(),
                mi.size(),
                key,
                sc.stream_start_ts() + pts,
                pts
            );
        }
    );

    src.play();

    std::this_thread::sleep_for(std::chrono::seconds(10));

    src.stop();

    fc->quit();

    sf->finalize(ctx);

    shared_ptr<r_storage_file_reader> sfr = make_shared<r_storage_file_reader>("ten_mb_file.rvd");

    auto kfst = sfr->key_frame_start_times(R_STORAGE_MEDIA_TYPE_VIDEO);
    auto result = sfr->query(R_STORAGE_MEDIA_TYPE_VIDEO, kfst.front(), kfst.back());

    uint32_t version = 0;
    auto bt = r_blob_tree::deserialize(&result[0], result.size(), version);

    auto sps = get_h264_sps(video_codec_parameters);
    auto pps = get_h264_pps(video_codec_parameters);

    auto sps_info = parse_h264_sps(sps.value());

    r_muxer muxer("output.mp4");

    muxer.add_video_stream(
        av_d2q(framerate, 10000),
        r_av::encoding_to_av_codec_id(video_codec_name),
        sps_info.width,
        sps_info.height,
        sps_info.profile_idc,
        sps_info.level_idc
    );

    //muxer.add_audio_stream(r_mux::encoding_to_av_codec_id(audio_codec_name), 

    muxer.set_video_extradata(make_h264_extradata(sps, pps));

    muxer.open();
    
    auto n_frames = bt["frames"].size();

    int64_t dts = 0;
    for(size_t fi = 0; fi < n_frames; ++fi)
    {
        auto key = (bt["frames"][fi]["key"].get_string() == "true");
        auto frame = bt["frames"][fi]["data"].get();
        auto pts = bt["frames"][fi]["ts"].get_value<int64_t>();
        
        muxer.write_video_frame(frame.data(), frame.size(), pts, dts, {1, 1000}, key);
        ++dts;
    }

    muxer.finalize();
    
}

int64_t bits_to_bytes_per_second(int64_t bits_per_second)
{
    return bits_per_second / 8;
}

int64_t days_to_hours(int64_t days)
{
    return days * 24;
}

void test_r_storage::test_r_storage_file_file_size_calculation()
{

    auto info = required_file_size_for_retention_hours(days_to_hours(3), bits_to_bytes_per_second(524288));
    RTF_ASSERT((info.first * info.second) > 16588800000);

}

void test_r_storage::test_r_storage_file_human_readable_file_size()
{

    auto sz = human_readable_file_size(1610612736);
    RTF_ASSERT(sz == "1.50 GB");

    sz = human_readable_file_size(21474836480);
    RTF_ASSERT(sz == "20.00 GB");

    sz = human_readable_file_size(1023);
    RTF_ASSERT(sz == "1023.00 bytes");

}

void test_r_storage::test_r_ring_basic()
{

    r_ring::allocate("ring_buffer", 1, 10);

    r_ring r("ring_buffer", 1);

    for(uint8_t i = 0; i < 10; ++i)
    {
        r.write(system_clock::now(), &i);
        rtf_usleep(1000000);
    }

    auto now = system_clock::now();

    uint64_t sum = 0;
    r.query(now-seconds(10), now, [&sum](const uint8_t* p){sum += *p;});

    RTF_ASSERT(sum > 30);

    // At this point, the r_ring is full. Further writes will wrap.

    for(uint8_t i = 10; i < 15; ++i)
    {
        r.write(system_clock::now(), &i);
        rtf_usleep(1000000);
    }

    now = system_clock::now();

    sum = 0;
    r.query(now-seconds(10), now, [&sum](const uint8_t* p){sum += *p;});

    RTF_ASSERT(sum > 40);

    // Now, sleeping for 10 seconds and then writing 42 should result in a zero fill for all of the
    // remaining slots.
    rtf_usleep(10000000);

    uint8_t val = 42;
    r.write(system_clock::now(), &val);

    now = system_clock::now();

    sum = 0;
    r.query(now-seconds(10), now, [&sum](const uint8_t* p){sum += *p;});

    RTF_ASSERT(sum == 42);

}
#endif

void test_r_storage::test_r_ring_empty_and_backwards_ranges()
{
    // A range that starts and ends at the same moment is empty, not an error, for
    // both query and query_raw. One that ends before it starts throws, and says
    // which times it was given.
    r_ring::allocate("ring_buffer_ranges", 1, 60);
    {
        r_ring r("ring_buffer_ranges", 1);
        auto now = system_clock::now();

        int calls = 0;
        r.query(now, now, [&calls](const uint8_t*){ ++calls; });
        RTF_ASSERT_EQUAL(calls, 0);
        RTF_ASSERT(r.query_raw(now, now).empty());

        auto earlier = now - seconds(5);
        RTF_ASSERT_THROWS(r.query(now, earlier, [](const uint8_t*){}), r_exception);
        string what;
        try
        {
            r.query_raw(now, earlier);
        }
        catch(const r_exception& e)
        {
            what = e.what();
        }
        RTF_ASSERT(what.find("invalid query: ") != string::npos);
        RTF_ASSERT(what.find(r_time_utils::tp_to_iso_8601(earlier, false)) != string::npos);
    }
    r_fs::remove_file("ring_buffer_ranges");
}

void test_r_storage::test_r_ring_query_from_before_it_was_created()
{
    // A window that starts before the ring was created (the start of recording, for /motion_events) reads the seconds
    // before it as nothing and finds what was written after, at the right offset. The earlier second count was
    // unsigned there, and the read started at an unrelated slot that was all zeros.
    r_ring::allocate("ring_buffer_before", 1, 60);
    {
        r_ring r("ring_buffer_before", 1);
        auto written = system_clock::now();
        uint8_t one = 1;
        r.write(written, &one);
        rtf_usleep(1100000);

        auto qs = written - seconds(30);
        auto raw = r.query_raw(qs, system_clock::now());
        RTF_ASSERT(raw.size() >= 31);
        RTF_ASSERT_EQUAL((int)raw[30], 1);
        int others = 0;
        for(size_t i = 0; i < raw.size(); ++i)
            if(i != 30)
                others += raw[i];
        RTF_ASSERT_EQUAL(others, 0);

        // The callback form reads the same slots.
        int ones = 0, at = -1, i = 0;
        r.query(qs, system_clock::now(), [&](const uint8_t* p){ if(*p) { ++ones; at = i; } ++i; });
        RTF_ASSERT_EQUAL(ones, 1);
        RTF_ASSERT_EQUAL(at, 30);
    }
    r_fs::remove_file("ring_buffer_before");
}

// Writes 10 video frames 100 ms apart from `from`, frame `key_at` a key frame; returns the next ts.
static int64_t _write_run(r_storage_file& sf, const r_storage_write_context& wc, int64_t from, int key_at = 0)
{
    vector<uint8_t> frame(256);
    std::iota(begin(frame), end(frame), 0);
    for(int i = 0; i < 10; ++i)
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), i == key_at, from + i * 100, from + i * 100);
    return from + 1000;
}

void test_r_storage::test_r_storage_file_gap_starts_a_new_segment()
{
    // Video that resumes more than 5 s after the previous frame (a stall shorter than the recorder's 20 s silence
    // timer, so no restart) starts a new segment, and /contents shows the hole. A shorter pause doesn't split.
    const int64_t base = 1'800'000'000'000LL;
    for(bool async : {false, true})
    {
        const string name = async ? "gap_file_async" : "gap_file";
        for(auto ext : {".nts", ".db", ".db-shm", ".db-wal"})
            if(r_fs::file_exists(name + ext))
                r_fs::remove_file(name + ext);
        r_storage_file::allocate(name + ".rvd", 65536, 10);
        {
            r_storage_file sf(name + ".rvd");
            if(async)
                sf.start_async_writes(1024 * 1024);
            {
                auto wc = sf.create_write_context("h264", r_nullable<string>(), R_STORAGE_MEDIA_TYPE_VIDEO);
                auto next = _write_run(sf, wc, base);               // base .. base + 900
                next = _write_run(sf, wc, next - 100 + 3000);       // a 3 s pause: same segment
                next = _write_run(sf, wc, next - 100 + 8000);       // an 8 s gap: a new one
                // As the recorder does: the queue is written out before the context goes.
                if(async)
                    sf.stop_async_writes();
            }
        }
        auto segs = r_storage_file_reader(name + ".rvd").query_segments();
        RTF_ASSERT_EQUAL((int)segs.size(), 2);
        RTF_ASSERT_EQUAL(segs[0].first, base);
        RTF_ASSERT_EQUAL(segs[0].second, base + 900 + 3000 + 900);
        RTF_ASSERT_EQUAL(segs[1].first, base + 900 + 3000 + 900 + 8000);
        RTF_ASSERT_EQUAL(segs[1].second, base + 900 + 3000 + 900 + 8000 + 900);
    }
}

void test_r_storage::test_r_storage_file_gap_segment_starts_at_a_key_frame()
{
    // Video that resumes after a gap with P-frames (the camera was mid-GOP when it stalled): they're dropped, and the
    // new segment starts at the next key frame, so a reader starting there gets a frame it can decode. Before the gap
    // nothing is dropped, key frame or not.
    const int64_t base = 1'800'000'000'000LL;
    for(bool async : {false, true})
    {
        const string name = async ? "gap_key_file_async" : "gap_key_file";
        for(auto ext : {".nts", ".db", ".db-shm", ".db-wal"})
            if(r_fs::file_exists(name + ext))
                r_fs::remove_file(name + ext);
        r_storage_file::allocate(name + ".rvd", 65536, 10);
        {
            r_storage_file sf(name + ".rvd");
            if(async)
                sf.start_async_writes(1024 * 1024);
            {
                auto wc = sf.create_write_context("h264", r_nullable<string>(), R_STORAGE_MEDIA_TYPE_VIDEO);
                auto next = _write_run(sf, wc, base);                  // base .. base + 900
                next = _write_run(sf, wc, next - 100 + 3000, 4);       // a 3 s pause, P-frames first: kept
                next = _write_run(sf, wc, next - 100 + 8000, 3);       // an 8 s gap, the key frame 4th
                if(async)
                    sf.stop_async_writes();
            }
        }
        auto segs = r_storage_file_reader(name + ".rvd").query_segments();
        RTF_ASSERT_EQUAL((int)segs.size(), 2);
        RTF_ASSERT_EQUAL(segs[0].first, base);
        RTF_ASSERT_EQUAL(segs[0].second, base + 900 + 3000 + 900);
        RTF_ASSERT_EQUAL(segs[1].first, base + 900 + 3000 + 900 + 8000 + 300);
        RTF_ASSERT_EQUAL(segs[1].second, base + 900 + 3000 + 900 + 8000 + 900);
    }
    for(auto name : {"gap_key_file", "gap_key_file_async"})
        for(auto ext : {".rvd", ".nts", ".db", ".db-shm", ".db-wal"})
            if(r_fs::file_exists(string(name) + ext))
                r_fs::remove_file(string(name) + ext);
}

// Opening a recording for writing closes the blocks an earlier writer left open. Past 4 GiB that used to delete them, with
// their video. Twice here: once after a writer that didn't close its last block, as a crash or a power cut leaves it, and
// again and again while another writer records.
void test_r_storage::test_r_storage_file_past_4gb_opened_again()
{
#ifndef IS_WINDOWS   // Windows would write the 4 GiB out, not leave a hole.
    const string name = "past_4gb_test";
    auto clean = [&]() {
        for(auto ext : {".nts", ".db", ".db-shm", ".db-wal"})
            if(r_fs::file_exists(name + ext))
                r_fs::remove_file(name + ext);
    };
    const uint32_t block_size = 1024 * 1024;
    const int64_t first_idx = 4096, n_blocks = 16;   // 4096 * 1 MiB is exactly 2^32
    const int64_t base = 1'800'000'000'000LL;
    const vector<uint8_t> frame(100 * 1024, 0x5a);    // ten in a block

    for(bool while_recording : {false, true})
    {
        // Free blocks past 4 GiB, and a hole before them: little of it is on the disk. (This is the only place that opens
        // the index beside nanots: two copies of SQLite in one program undo each other's locks.)
        clean();
        nanots_writer::allocate_growable(name + ".nts", block_size);
        std::filesystem::resize_file(name + ".nts", 65536 + (first_idx + n_blocks) * block_size);
        {
            r_db::r_sqlite_conn db(name + ".db", true, true);
            for(int64_t i = 0; i < n_blocks; ++i)
                db.exec("INSERT INTO blocks (idx, status) VALUES (" + to_string(first_idx + i) + ", 'free');");
        }

        int64_t ts = base;
        {
            r_storage_file sf(name + ".nts");
            auto wc = sf.create_write_context("h264", r_nullable<string>(), R_STORAGE_MEDIA_TYPE_VIDEO);
            auto write = [&](int n) {
                for(int i = 0; i < n; ++i, ts += 100)
                    sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), i == 0, ts, ts - base);
            };
            write(15);
            {
                nanots_writer again(name + ".nts", true);
                RTF_ASSERT_EQUAL((int)again.recovered_open_blocks().size(), 1);
                RTF_ASSERT(!again.recovered_open_blocks()[0].freed);
            }

            // All that was written is there.
            auto segs = r_storage_file_reader(name + ".nts").query_segments();
            RTF_ASSERT_EQUAL((int)segs.size(), 1);
            RTF_ASSERT_EQUAL(segs[0].first, base);
            RTF_ASSERT_EQUAL(segs[0].second, ts - 100);

            if(while_recording)
                for(int i = 0; i < 20; ++i)
                {
                    write(5);
                    r_storage_file again(name + ".nts");
                }
        }

        auto segs = r_storage_file_reader(name + ".nts").query_segments();
        RTF_ASSERT_EQUAL((int)segs.size(), 1);
        RTF_ASSERT_EQUAL(segs[0].first, base);
        RTF_ASSERT_EQUAL(segs[0].second, ts - 100);
        // By key frame: the start, and with the other writer one for every five frames after the first fifteen.
        auto keys = r_storage_file_reader(name + ".nts").key_frame_start_times(R_STORAGE_MEDIA_TYPE_VIDEO);
        RTF_ASSERT_EQUAL((int)keys.size(), while_recording ? 21 : 1);
    }
    clean();
#endif
}


// A 60 s GOP (key frames at 0, 60 and 120 s, one frame a second, 64 bytes each), and the byte limit on the walk back.
void test_r_storage::test_r_storage_file_query_key_backup_limit()
{
    r_storage_file::allocate("key_backup_test.nts", 65536, 20);
    r_storage_file sf("key_backup_test.nts");

    r_nullable<string> vp;
    vp.set_value(string("vparams"));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);

    int64_t base = _wall_now_ms() - 300000;
    for(int i = 0; i < 180; ++i)
    {
        vector<uint8_t> frame(64, (uint8_t)i);
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), i % 60 == 0, base + i * 1000, i * 1000);
    }

    r_storage_file_reader sfr("key_backup_test.nts");
    auto read = [&](int from_s, int to_s, int64_t max_bytes, int extend_s = 0) {
        return _answer_indexes(sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, base + from_s * 1000, base + to_s * 1000, false, max_bytes,
                                         extend_s ? base + extend_s * 1000 : 0));
    };

    // A start in the middle of a long GOP answers from its key frame, however long ago that was.
    auto mid = read(110, 118, 64 * 100);
    RTF_ASSERT(mid.front() == 60 && mid.size() == 58);

    // A window holding one key frame reads on to the next one (a whole GOP), and stops there.
    auto gop = read(61, 91, 64 * 100, 121);
    RTF_ASSERT(gop.front() == 60 && gop.back() == 120 && gop.size() == 61);
    // ...but never past extend_to, and not at all without it.
    RTF_ASSERT(read(61, 91, 64 * 100, 110).back() == 109);
    RTF_ASSERT(read(61, 91, 64 * 100).back() == 90);
    // A window that already holds a second key frame ends where it was asked to.
    RTF_ASSERT(read(55, 80, 64 * 100, 170).back() == 79);

    // Over the byte limit with a key frame inside the window: from that one.
    auto forward = read(50, 70, 64 * 10);
    RTF_ASSERT(forward.front() == 60 && forward.back() == 69);

    // Over it with none: too large, rather than loading back to the key frame.
    bool too_large = false;
    try { read(100, 110, 64 * 10); }
    catch(const r_storage_too_large_exception&) { too_large = true; }
    RTF_ASSERT(too_large);

    // No limit, as it always was.
    RTF_ASSERT(read(100, 110, 0).front() == 60);

    // claim sees every frame before it is loaded, the walked-back ones included, and refusing one stops the query.
    int64_t claimed = 0;
    sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, base + 100000, base + 110000, false, 0, 0, [&](int64_t n) { claimed += n; return true; });
    RTF_ASSERT(claimed == 64 * 50);
    bool busy = false;
    try { sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, base + 100000, base + 110000, false, 0, 0, [](int64_t) { return false; }); }
    catch(const r_storage_busy_exception&) { busy = true; }
    RTF_ASSERT(busy);

    // Audio follows the video past the end it was asked for.
    r_storage_file::allocate("key_audio_test.nts", 65536, 20);
    r_storage_file af("key_audio_test.nts");
    auto avc = af.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);
    auto aac = af.create_write_context("pcma", vp, R_STORAGE_MEDIA_TYPE_AUDIO);
    for(int i = 0; i < 180; ++i)
    {
        vector<uint8_t> frame(64, (uint8_t)i);
        af.write_frame(avc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), i % 60 == 0, base + i * 1000, i * 1000);
        af.write_frame(aac, R_STORAGE_MEDIA_TYPE_AUDIO, frame.data(), frame.size(), true, base + i * 1000 + 1, i * 1000 + 1);
    }
    r_storage_file_reader afr("key_audio_test.nts");
    auto buf = afr.query(R_STORAGE_MEDIA_TYPE_ALL, base + 61000, base + 91000, false, 64 * 100, base + 121000);
    uint32_t version = 0;
    auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
    int64_t last_video = 0, last_audio = 0;
    for(size_t i = 0; i < bt["frames"].size(); ++i)
        (bt["frames"][i]["stream_id"].get_value<int>() == R_STORAGE_MEDIA_TYPE_VIDEO ? last_video : last_audio) =
            bt["frames"][i]["ts"].get_value<int64_t>();
    RTF_ASSERT(last_video == base + 120000);
    RTF_ASSERT(last_audio == base + 119001);   // everything before the key frame the video read on to

    // claim covers the audio too: every frame loaded, video and audio, 64 bytes each.
    int64_t av_claimed = 0;
    auto av = afr.query(R_STORAGE_MEDIA_TYPE_ALL, base + 61000, base + 71000, false, 0, 0, [&](int64_t n) { av_claimed += n; return true; });
    auto av_bt = r_blob_tree::deserialize(av.data(), av.size(), version);
    RTF_ASSERT(av_claimed == 64 * (int64_t)av_bt["frames"].size());
    // A limit the video fits in and the audio does not.
    int64_t video_only = 0;
    afr.query(R_STORAGE_MEDIA_TYPE_VIDEO, base + 61000, base + 71000, false, 0, 0, [&](int64_t n) { video_only += n; return true; });
    RTF_ASSERT(av_claimed > video_only);
    int64_t taken = 0;
    bool audio_busy = false;
    try { afr.query(R_STORAGE_MEDIA_TYPE_ALL, base + 61000, base + 71000, false, 0, 0, [&](int64_t n) { taken += n; return taken <= video_only; }); }
    catch(const r_storage_busy_exception&) { audio_busy = true; }
    RTF_ASSERT(audio_busy);
}

// What a query of both streams answered.
struct _av_answer
{
    vector<int64_t> video, audio;   // the frames' times
    bool first_is_key {false};      // the first video frame
    bool has_audio {false};
    string video_codec, audio_codec;
};

static _av_answer _read_answer(const vector<uint8_t>& buf)
{
    uint32_t version = 0;
    auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
    _av_answer a;
    a.has_audio = bt["has_audio"].get_string() == "true";
    a.video_codec = bt["video_codec_name"].get_string();
    a.audio_codec = bt["audio_codec_name"].get_string();
    const size_t n = bt.has_key("frames") ? bt["frames"].size() : 0;
    for(size_t i = 0; i < n; ++i)
    {
        auto& f = bt["frames"][i];
        const bool video = f["stream_id"].get_value<int>() == R_STORAGE_MEDIA_TYPE_VIDEO;
        if(video && a.video.empty())
            a.first_is_key = f["key"].get_string() == "true";
        (video ? a.video : a.audio).push_back(f["ts"].get_value<int64_t>());
    }
    return a;
}

// A recording whose first frames have no key frame before them: a camera's stream joined midway.
void test_r_storage::test_r_storage_file_query_starts_between_key_frames()
{
    r_storage_file::allocate("no_first_key_test.nts", 65536, 20);
    r_storage_file sf("no_first_key_test.nts");

    r_nullable<string> p;
    p.set_value(string("params"));
    auto vc = sf.create_write_context("h265", p, R_STORAGE_MEDIA_TYPE_VIDEO);
    auto ac = sf.create_write_context("pcmu", p, R_STORAGE_MEDIA_TYPE_AUDIO);

    // A frame a second for 40 s, its key frames at 8, 18, 28 and 38 s, and sound half a second after each.
    const int64_t base = _wall_now_ms() - 300000;
    for(int i = 0; i < 40; ++i)
    {
        vector<uint8_t> frame(64, (uint8_t)i);
        sf.write_frame(vc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), i % 10 == 8, base + i * 1000, i * 1000);
        sf.write_frame(ac, R_STORAGE_MEDIA_TYPE_AUDIO, frame.data(), frame.size(), true, base + i * 1000 + 500, i * 1000 + 500);
    }

    r_storage_file_reader sfr("no_first_key_test.nts");
    auto read = [&](int from_s, int to_s, int64_t max_bytes = 0) {
        return _read_answer(sfr.query(R_STORAGE_MEDIA_TYPE_ALL, base + from_s * 1000, base + to_s * 1000, false, max_bytes));
    };

    // From the first key frame on, and no sound from before it.
    for(int from_s : {0, 3})
    {
        auto a = read(from_s, 15);
        RTF_ASSERT(a.first_is_key);
        RTF_ASSERT_EQUAL(a.video.size(), (size_t)7);
        RTF_ASSERT_EQUAL(a.video.front(), base + 8000);
        RTF_ASSERT_EQUAL(a.video.back(), base + 14000);
        RTF_ASSERT_EQUAL(a.audio.front(), base + 8500);
        RTF_ASSERT_EQUAL(a.audio.back(), base + 14500);
        RTF_ASSERT(a.has_audio && a.video_codec == "h265" && a.audio_codec == "pcmu");
    }

    // The first key frame comes after the window: as empty as a window with nothing recorded, and no sound alone.
    auto none = read(0, 5);
    RTF_ASSERT(none.video.empty() && none.audio.empty());
    RTF_ASSERT(!none.has_audio && none.video_codec.empty() && none.audio_codec.empty());
    // A key frame exactly at the window's end isn't in it.
    RTF_ASSERT(read(0, 8).video.empty());
    // With no limit reached on the walk back, a limit changes nothing.
    RTF_ASSERT(read(0, 15, 64 * 100).video == read(0, 15).video);

    // As before: a start after a key frame goes back to it, and a window with no recording has nothing.
    auto later = read(22, 25);
    RTF_ASSERT(later.first_is_key && later.video.front() == base + 18000 && later.audio.front() == base + 18500);
    auto empty = read(100, 105);
    RTF_ASSERT(empty.video.empty() && empty.audio.empty() && !empty.has_audio && empty.video_codec.empty());

    // A picture of a moment before the first key frame is that key frame; later ones are the one before, as before. A
    // moment before the recording has none.
    auto key_at = [&](int64_t ms) {
        auto buf = sfr.query_key(R_STORAGE_MEDIA_TYPE_VIDEO, base + ms);
        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
        return bt["frames"].size() == 1 ? (int)bt["frames"][0]["data"].get_blob()[0] : -1;
    };
    RTF_ASSERT_EQUAL(key_at(-1), -1);
    RTF_ASSERT_EQUAL(key_at(-600000), -1);
    RTF_ASSERT_EQUAL(key_at(0), 8);
    RTF_ASSERT_EQUAL(key_at(3300), 8);
    RTF_ASSERT_EQUAL(key_at(17000), 8);
    RTF_ASSERT_EQUAL(key_at(18000), 18);

    // A first key frame 400 s into the recording is the picture of the 5 minutes before it, and of nothing earlier.
    r_storage_file::allocate("late_first_key_test.nts", 65536, 20);
    r_storage_file late("late_first_key_test.nts");
    auto lc = late.create_write_context("h265", p, R_STORAGE_MEDIA_TYPE_VIDEO);
    const int64_t start = _wall_now_ms() - 900000;
    for(int i = 0; i < 105; ++i)
    {
        vector<uint8_t> frame(64, (uint8_t)i);
        late.write_frame(lc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), i == 100, start + i * 4000, i * 4000);
    }
    r_storage_file_reader late_reader("late_first_key_test.nts");
    auto has_picture = [&](int64_t ms) {
        auto buf = late_reader.query_key(R_STORAGE_MEDIA_TYPE_VIDEO, start + ms);
        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
        return bt["frames"].size() == 1;
    };
    RTF_ASSERT(!has_picture(0));
    RTF_ASSERT(!has_picture(96000));
    RTF_ASSERT(has_picture(104000));
    RTF_ASSERT(has_picture(399000));
}

// The storage is full and its oldest blocks are used again: what is then the oldest video begins between two key frames.
void test_r_storage::test_r_storage_file_query_reused_block_between_key_frames()
{
    r_storage_file::allocate("reused_block_test.nts", 65536, 6);
    const int64_t base = _wall_now_ms() - 300000;
    const int KEY_EVERY = 25;
    {
        r_storage_file sf("reused_block_test.nts");
        r_nullable<string> p;
        p.set_value(string("params"));
        auto wc = sf.create_write_context("h264", p, R_STORAGE_MEDIA_TYPE_VIDEO);
        for(int i = 0; i < 200; ++i)
        {
            vector<uint8_t> frame(8000, (uint8_t)i);
            sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), i % KEY_EVERY == 0, base + i * 100, i * 100);
        }
    }

    r_storage_file_reader sfr("reused_block_test.nts");
    const int64_t oldest_ts = sfr.query_segments().front().first;
    const int oldest = (int)((oldest_ts - base) / 100);
    // The setup does what it says: blocks were used again, and the oldest frame left isn't a key frame.
    RTF_ASSERT(oldest > 0 && oldest % KEY_EVERY != 0);
    const int next_key = (oldest / KEY_EVERY + 1) * KEY_EVERY;

    auto got = _answer_indexes(sfr.query(R_STORAGE_MEDIA_TYPE_VIDEO, oldest_ts, oldest_ts + 5000));
    RTF_ASSERT(!got.empty());
    RTF_ASSERT_EQUAL(got.front(), next_key);
    RTF_ASSERT_EQUAL(got.back(), 199);

    // A picture: of the oldest video, its first key frame. Of a moment whose video is gone, none, however near it is.
    auto pictures = [&](int64_t ts) {
        auto buf = sfr.query_key(R_STORAGE_MEDIA_TYPE_VIDEO, ts);
        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(buf.data(), buf.size(), version);
        vector<int> out;
        for(size_t i = 0; i < bt["frames"].size(); ++i)
            out.push_back((int)bt["frames"][i]["data"].get_blob()[0]);
        return out;
    };
    RTF_ASSERT(pictures(oldest_ts) == vector<int>{next_key});
    RTF_ASSERT(pictures(oldest_ts + 50) == vector<int>{next_key});
    for(int64_t before_ms : {1000LL, 600000LL, 86400000LL})
        RTF_ASSERT(pictures(oldest_ts - before_ms).empty());
}
