#include "test_r_key_frame_reply.h"
#include "r_vss/r_query.h"
#include "r_storage/r_storage_file.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_av/r_video_encoder.h"
#include "r_utils/r_file.h"
#include "r_utils/r_nullable.h"
#include <chrono>
#include <cmath>
#include <string>
#include <vector>

using namespace r_vss;
using namespace r_storage;
using namespace r_av;
using namespace r_utils;
using namespace std;
using namespace std::chrono;

REGISTER_TEST_FIXTURE(test_r_key_frame_reply);

static const char* REC = "key_frame_reply_test.nts";
static const uint16_t SRC_W = 320, SRC_H = 240;

static int64_t _now_ms()
{
    return duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
}

// A grey picture whose brightness says which frame it is.
static vector<uint8_t> _picture(uint8_t luma)
{
    vector<uint8_t> yuv(SRC_W * SRC_H * 3 / 2, 128);
    fill(yuv.begin(), yuv.begin() + SRC_W * SRC_H, luma);
    return yuv;
}

// Records three one-second GOPs at 10 fps, as revere does: H.264 with the
// parameter sets in band on each key frame. GOP n is luma 40 + 70 * n.
static int64_t _record()
{
    r_storage_file::allocate(REC, 65536, 40);
    r_storage_file sf(REC);
    r_nullable<string> vp;
    vp.set_value(string(""));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);

    r_video_encoder enc(AV_CODEC_ID_H264, 1000000, SRC_W, SRC_H, AVRational{10, 1}, AV_PIX_FMT_YUV420P, 0, 10,
                        AV_PROFILE_H264_HIGH, 41, "veryfast", "zerolatency");
    auto parameter_sets = enc.get_extradata();

    int64_t base = _now_ms() - 20000, ts = base;
    for(int i = 0; i < 30; ++i)
    {
        auto pic = _picture((uint8_t)(40 + 70 * (i / 10)));
        enc.attach_buffer(pic.data(), pic.size(), i);
        while(enc.encode() == R_CODEC_STATE_HAS_OUTPUT)
        {
            auto pi = enc.get();
            vector<uint8_t> au;
            if(pi.key)
                au = parameter_sets;
            au.insert(au.end(), pi.data, pi.data + pi.size);
            ts = base + i * 100;
            sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, au.data(), au.size(), pi.key, ts, i * 100);
        }
    }
    return ts;
}

static double _mean(const uint8_t* p, size_t n, size_t stride, size_t offset)
{
    double sum = 0;
    size_t count = 0;
    for(size_t i = offset; i < n; i += stride, ++count)
        sum += p[i];
    return count ? sum / count : 0;
}

void test_r_key_frame_reply::setup()
{
    teardown();
}

void test_r_key_frame_reply::teardown()
{
    auto files = r_storage::recording_index_files(REC);
    files.push_back(REC);
    for(const auto& f : files)
        if(r_fs::file_exists(f))
            r_fs::remove_file(f);
}

void test_r_key_frame_reply::test_newest_recorded_key_frame()
{
    auto newest = _record();

    // What GET /key_frame answers for "now", a minute after the last frame:
    // the newest key frame, the start of the third GOP.
    auto reply = r_storage_file_reader(REC).query_key(R_STORAGE_MEDIA_TYPE_VIDEO, newest + 60000);
    auto kf = decode_key_frame_reply(reply, false, 200, 200);

    RTF_ASSERT(kf.pixels != nullptr);
    RTF_ASSERT(!kf.nv12);
    RTF_ASSERT(kf.source_w == SRC_W && kf.source_h == SRC_H);
    // Fits inside 200 x 200 with the recording's 4:3 kept.
    RTF_ASSERT(kf.w == 200 && kf.h == 150);
    RTF_ASSERT(kf.pixels->size() == (size_t)kf.w * kf.h * 4);
    RTF_ASSERT(kf.ts == newest - 900);

    // BGRA grey at the third GOP's brightness (luma 180, about 191 in RGB).
    double b = _mean(kf.pixels->data(), kf.pixels->size(), 4, 0);
    double g = _mean(kf.pixels->data(), kf.pixels->size(), 4, 1);
    RTF_ASSERT(fabs(b - g) < 4.0);
    RTF_ASSERT(b > 175.0 && b < 205.0);
}

void test_r_key_frame_reply::test_nv12()
{
    auto newest = _record();
    auto reply = r_storage_file_reader(REC).query_key(R_STORAGE_MEDIA_TYPE_VIDEO, newest);
    auto kf = decode_key_frame_reply(reply, true, 640, 480);

    RTF_ASSERT(kf.pixels != nullptr);
    RTF_ASSERT(kf.nv12);
    // Never enlarged past the recording.
    RTF_ASSERT(kf.w == SRC_W && kf.h == SRC_H);
    RTF_ASSERT(kf.pixels->size() == (size_t)kf.w * kf.h * 3 / 2);
    double y = _mean(kf.pixels->data(), (size_t)kf.w * kf.h, 1, 0);
    RTF_ASSERT(y > 172.0 && y < 188.0);
}

void test_r_key_frame_reply::test_nothing_recorded()
{
    // Over 5 minutes past the newest frame, /key_frame has nothing: no picture.
    auto newest = _record();
    auto reply = r_storage_file_reader(REC).query_key(R_STORAGE_MEDIA_TYPE_VIDEO, newest + 6 * 60000);
    RTF_ASSERT(decode_key_frame_reply(reply, false, 200, 200).pixels == nullptr);
}

void test_r_key_frame_reply::test_not_a_reply()
{
    RTF_ASSERT(decode_key_frame_reply({}, false, 200, 200).pixels == nullptr);
    vector<uint8_t> junk(64, 7);
    RTF_ASSERT(decode_key_frame_reply(junk, false, 200, 200).pixels == nullptr);
    // A real reply, but no room to draw it.
    auto newest = _record();
    auto reply = r_storage_file_reader(REC).query_key(R_STORAGE_MEDIA_TYPE_VIDEO, newest);
    RTF_ASSERT(decode_key_frame_reply(reply, false, 0, 0).pixels == nullptr);
}

void test_r_key_frame_reply::test_codec_at_a_time()
{
    // The camera's other stream is recorded from 5 s after the last frame on, in H.265. What the frame holds doesn't
    // matter here: the codec is the recording's word for it.
    auto newest = _record();
    const int64_t change = newest + 5000;
    {
        r_storage_file sf(REC);
        r_nullable<string> vp;
        vp.set_value(string(""));
        auto wc = sf.create_write_context("H265", vp, R_STORAGE_MEDIA_TYPE_VIDEO);
        vector<uint8_t> frame(100, 1);
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), true, change, 0);
    }

    auto codec_at = [](int64_t ts) { return key_frame_reply_codec(r_storage_file_reader(REC).query_key(R_STORAGE_MEDIA_TYPE_VIDEO, ts)); };
    RTF_ASSERT(codec_at(newest) == "h264");
    // Between the two, still the one before; from the first frame of the new one, that one.
    RTF_ASSERT(codec_at(change - 1) == "h264");
    RTF_ASSERT(codec_at(change) == "h265");

    // No frame, or no reply at all: no codec, which must not pass for another one.
    RTF_ASSERT(codec_at(change + 6 * 60000).empty());
    RTF_ASSERT(key_frame_reply_codec({}).empty());
    RTF_ASSERT(key_frame_reply_codec(vector<uint8_t>(64, 7)).empty());
}

void test_r_key_frame_reply::test_where_the_codec_changes()
{
    // Seconds into a recording: H.264 from 0 to 100, H.265 from 101 with a break at 160, H.264 again from 200.
    auto at = [](double s) { return system_clock::time_point(milliseconds((int64_t)(s * 1000))); };
    const vector<system_clock::time_point> recording {at(200), at(0), at(160), at(101)};
    int asked = 0;
    auto codec_at = [&](const system_clock::time_point& tp) { ++asked; return string(tp >= at(200) || tp < at(101) ? "h264" : "h265"); };
    // Where a playback told `codec` and started at `start` goes on, as a second of the recording. -1: nowhere.
    auto goes_on = [&](double start, double until, const string& codec) -> double
    {
        asked = 0;
        auto c = codec_change_start(recording, at(start), at(until), codec, codec_at);
        return c.is_null() ? -1. : (double)duration_cast<milliseconds>(c.value().time_since_epoch()).count() / 1000.;
    };

    // The last picture is from 100. Shown as 100 (started on a key frame), and as 103.5 (started 3.5 s after one), which is
    // past the start of what hasn't been played yet: 101 both times.
    RTF_ASSERT(goes_on(60, 100 + 3, "h264") == 101);
    RTF_ASSERT(goes_on(63.5, 103.5 + 3, "h264") == 101);
    // Started in the pause itself.
    RTF_ASSERT(goes_on(100.5, 103.5, "h264") == 101);
    // Noticed only after the break in the new part: still from its beginning.
    RTF_ASSERT(goes_on(60, 163, "h264") == 101);
    // And back again, from a playback that began with the other codec.
    RTF_ASSERT(goes_on(101, 203, "h265") == 200);

    // Not decoded for another reason, with the change still to come: it plays on.
    RTF_ASSERT(goes_on(60, 100.9, "h264") == -1 && asked == 0);
    // The same inside the new part, and past a break in it: the codec is the one it was told. Asked once, not for each one.
    RTF_ASSERT(goes_on(101, 150, "h265") == -1 && asked == 0);
    RTF_ASSERT(goes_on(101, 170, "h265") == -1 && asked == 1);
    // Past the way back to the first codec: nothing to go back for.
    RTF_ASSERT(goes_on(60, 230, "h264") == -1 && asked == 1);

    // A recorder that doesn't say which codec it is: no change, and a segment before it isn't taken for one.
    auto silent = [&](const system_clock::time_point& tp) { return tp == at(160) ? string() : string("h265"); };
    RTF_ASSERT(codec_change_start(recording, at(60), at(163), "h264", silent).is_null());
    RTF_ASSERT(codec_change_start({}, at(60), at(163), "h264", codec_at).is_null());
}
