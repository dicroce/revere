#include "test_r_thumb_maker.h"
#include "r_vss/r_thumb_maker.h"
#include "r_storage/r_thumb_storage_file.h"
#include "r_utils/r_file.h"
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

using namespace std;
using namespace r_utils;
using namespace r_storage;
using namespace r_vss;

REGISTER_TEST_FIXTURE(test_r_thumb_maker);

static const vector<string> RECS = {"thumb_maker_a.nts", "thumb_maker_b.nts"};
static const int64_t T0 = 1790000000000LL;

static void _whack()
{
    for(const auto& rec : RECS)
        for(const auto& f : thumb_file_siblings(thumb_file_path(rec)))
            if(r_fs::file_exists(f))
                r_fs::remove_file(f);
}

void test_r_thumb_maker::setup() { _whack(); }
void test_r_thumb_maker::teardown() { _whack(); }

namespace
{
// A recorder as the maker sees it: its cameras, each one's newest key frame, a clock.
struct fake_recorder
{
    int64_t now {T0};
    vector<r_thumb_camera> cams {{"cam-a", RECS[0]}, {"cam-b", RECS[1]}};
    // Each camera's key frames fall at their own moments (cam-b's 7 ms after cam-a's).
    map<string, int64_t> key_ts {{"cam-a", T0}, {"cam-b", T0 + 7}};
    string failing;      // a camera whose picture can't be made
    int encoded {0};
    double days {0.1};   // what each camera's recording holds
    uint64_t disk_size {500ULL << 30};
    uint64_t disk_free {100ULL << 30};
    int disk_asked {0};

    r_thumb_maker_deps deps()
    {
        r_thumb_maker_deps d;
        d.cameras = [this]() { return cams; };
        d.key_frame = [this](const string& id) {
            r_nullable<r_live_key_frame> out;
            auto it = key_ts.find(id);
            if(it == key_ts.end())
                return out;
            r_live_key_frame kf;
            kf.ts = it->second;
            kf.codec_name = "h264";
            kf.data = {1, 2, 3};
            out.set_value(kf);
            return out;
        };
        d.jpeg = [this](const r_live_key_frame& kf) {
            if(!failing.empty() && key_ts[failing] == kf.ts)
                throw runtime_error("no room on the disk");
            ++encoded;
            return vector<uint8_t>(9000, (uint8_t)(kf.ts & 0xff));
        };
        d.retention_days = [this](const string&) { return days; };
        d.disk = [this](const string&, uint64_t& size, uint64_t& free) { ++disk_asked; size = disk_size; free = disk_free; };
        d.now_ms = [this]() { return now; };
        return d;
    }

    // Time goes by, and each camera's stream delivers a new key frame.
    void pass(int64_t ms)
    {
        now += ms;
        for(auto& k : key_ts)
            k.second += ms;
    }
};

size_t held(const string& rec)
{
    return read_thumbnails(thumb_file_path(rec), 0, T0 * 2, 0, 100000).size();
}
}

void test_r_thumb_maker::test_a_picture_a_camera_each_interval()
{
    fake_recorder r;
    r_thumb_maker maker(r.deps());
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    RTF_ASSERT_EQUAL(held(RECS[0]), 1u);
    RTF_ASSERT_EQUAL(held(RECS[1]), 1u);
    // The thread looks every 2 s; nothing is due until the interval has gone by.
    for(int i = 0; i < 9; ++i)
    {
        r.pass(2000);
        RTF_ASSERT_EQUAL(maker.run_once(), 0u);
    }
    r.pass(2000);
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    RTF_ASSERT_EQUAL(held(RECS[0]), 2u);
    RTF_ASSERT_EQUAL(r.encoded, 4);
    // A picture carries its key frame's time, and sits beside the recording.
    auto pictures = read_thumbnails(thumb_file_path(RECS[0]), 0, T0 * 2);
    RTF_ASSERT_EQUAL(pictures[0].ts_ms, T0);
    RTF_ASSERT_EQUAL(pictures[1].ts_ms, T0 + 20000);
    RTF_ASSERT_EQUAL(r_thumb_maker::INTERVAL_MS, (int64_t)20000);
}

void test_r_thumb_maker::test_no_new_key_frame_no_picture()
{
    fake_recorder r;
    r_thumb_maker maker(r.deps());
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    // Time passes and cam-a's stream sends nothing new (a camera that stopped): no second picture of the same frame.
    r.now += 20000;
    r.key_ts["cam-b"] += 20000;
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL(held(RECS[0]), 1u);
    RTF_ASSERT_EQUAL(held(RECS[1]), 2u);
    RTF_ASSERT_EQUAL(r.encoded, 3);   // not even decoded
    // A camera with no key frame yet: nothing, and no strip made for it.
    r.key_ts.erase("cam-a");
    r.pass(20000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
}

void test_r_thumb_maker::test_a_camera_that_fails_waits_and_the_others_go_on()
{
    fake_recorder r;
    r.failing = "cam-a";
    r_thumb_maker maker(r.deps());
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL(held(RECS[0]), 0u);
    RTF_ASSERT_EQUAL(held(RECS[1]), 1u);
    // Mended at once, but it waits out its 10 minutes; cam-b isn't held up.
    r.failing.clear();
    r.pass(20000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL(held(RECS[0]), 0u);
    r.pass(r_thumb_maker::RETRY_AFTER_MS);
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    RTF_ASSERT_EQUAL(held(RECS[0]), 1u);
}

void test_r_thumb_maker::test_a_camera_that_stops_recording_is_let_go()
{
    fake_recorder r;
    r_thumb_maker maker(r.deps());
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    // cam-a is removed: its strip is closed (its files can go), and cam-b carries on.
    r.cams.erase(r.cams.begin());
    r.pass(20000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    for(const auto& f : thumb_file_siblings(thumb_file_path(RECS[0])))
        if(r_fs::file_exists(f))
            r_fs::remove_file(f);
    // Added again: a new strip, and a picture at once, not an interval later.
    r.cams.insert(r.cams.begin(), {"cam-a", RECS[0]});
    r.pass(2000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL(held(RECS[0]), 1u);
}

// A camera's recordings are cleared (or its retention changed) while it goes on recording: the files are deleted and the
// camera never leaves the list. The next picture goes into a new strip, not into the deleted one.
void test_r_thumb_maker::test_a_strip_deleted_under_it_is_made_again()
{
    fake_recorder r;
    r_thumb_maker maker(r.deps());
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    for(const auto& f : thumb_file_siblings(thumb_file_path(RECS[0])))
        if(r_fs::file_exists(f))
            r_fs::remove_file(f);
    r.pass(20000);
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    RTF_ASSERT(r_fs::file_exists(thumb_file_path(RECS[0])));
    RTF_ASSERT_EQUAL(held(RECS[0]), 1u);
    RTF_ASSERT_EQUAL(held(RECS[1]), 2u);
}

// A camera with no strip gets one the size of its recording's days, whole, when the disk keeps its margin after it.
void test_r_thumb_maker::test_a_strip_is_made_at_its_full_size_when_there_is_room()
{
    fake_recorder r;
    r.days = 2.0;
    r_thumb_maker maker(r.deps());
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    const auto path = thumb_file_path(RECS[0]);
    RTF_ASSERT(r_fs::file_exists(path));
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), thumb_file_bytes(thumb_blocks_for_days(2.0)));
    // The same size after more pictures: it doesn't grow.
    r.pass(20000);
    maker.run_once();
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), thumb_file_bytes(thumb_blocks_for_days(2.0)));
    // The margin: 2 GiB at least, 5% of a disk when that is more.
    RTF_ASSERT_EQUAL(r_thumb_maker::room_needed(100, 10ULL << 30), 100 + (2ULL << 30));
    RTF_ASSERT_EQUAL(r_thumb_maker::room_needed(100, 400ULL << 30), 100 + (20ULL << 30));
}

// A disk without the room: no strip, no pictures, one look a day, and the cameras that have strips carry on. With the
// room back, the strip is made at the next look.
void test_r_thumb_maker::test_no_strip_without_room_and_a_look_a_day()
{
    fake_recorder r;
    // 5 GiB free on a 100 GiB disk: under the strip's 43 MiB plus the 5 GiB kept clear.
    r.disk_size = 100ULL << 30;
    r.disk_free = 5ULL << 30;
    r_thumb_maker maker(r.deps());
    RTF_ASSERT_EQUAL(maker.run_once(), 0u);
    RTF_ASSERT(!r_fs::file_exists(thumb_file_path(RECS[0])));
    RTF_ASSERT(!r_fs::file_exists(thumb_file_path(RECS[1])));
    RTF_ASSERT_EQUAL(r.disk_asked, 2);
    // Room comes back, but it isn't looked at again for a day.
    r.disk_free = 50ULL << 30;
    for(int i = 0; i < 5; ++i)
    {
        r.pass(20000);
        RTF_ASSERT_EQUAL(maker.run_once(), 0u);
    }
    RTF_ASSERT_EQUAL(r.disk_asked, 2);
    r.pass(r_thumb_maker::RECHECK_MS);
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    RTF_ASSERT(r_fs::file_exists(thumb_file_path(RECS[0])));
    RTF_ASSERT_EQUAL(r_thumb_maker::RECHECK_MS, (int64_t)24 * 60 * 60 * 1000);
}

// How many days a camera's recording holds isn't known until its bitrate is measured: no strip is sized on a guess.
void test_r_thumb_maker::test_no_strip_until_the_recordings_days_are_known()
{
    fake_recorder r;
    r.days = 0.0;
    r_thumb_maker maker(r.deps());
    RTF_ASSERT_EQUAL(maker.run_once(), 0u);
    RTF_ASSERT(!r_fs::file_exists(thumb_file_path(RECS[0])));
    RTF_ASSERT_EQUAL(r.disk_asked, 0);
    r.days = 1.0;
    r.pass(20000);
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
}

void test_r_thumb_maker::test_it_starts_and_stops()
{
    fake_recorder r;
    r_thumb_maker maker(r.deps());
    maker.start();
    maker.start();   // a second start is the same thread
    maker.stop();
    maker.stop();
    // Stopped: nothing runs on its own, and a look by hand still works.
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
}
