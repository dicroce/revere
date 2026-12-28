#include "test_r_thumb_maker.h"
#include "r_vss/r_thumb_maker.h"
#include "r_storage/r_thumb_storage_file.h"
#include "r_storage/r_storage_file.h"
#include "r_vss/r_query.h"
#include "r_disco/r_devices.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_file.h"
#include "r_utils/r_time_utils.h"
#include <chrono>
#include <thread>
#include <future>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <functional>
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

// For the query: a recorder's top directory and three cameras' recordings.
static const char* const QUERY_TOP = "thumb_query_top";
static const vector<string> QUERY_RECS = {"./thumb_query_a.nts", "./thumb_query_b.nts", "./thumb_query_c.nts"};

static void _whack()
{
    for(const auto& rec : RECS)
    {
        std::error_code ec;
        std::filesystem::remove_all(thumb_file_path(rec) + ".db", ec);   // a test puts a directory there
        thumb_remove_files(thumb_file_path(rec));
        thumb_remove_files(r_thumb_maker::making_path(thumb_file_path(rec)));
    }
    std::filesystem::remove_all(QUERY_TOP);
    for(const auto& rec : QUERY_RECS)
    {
        thumb_remove_files(thumb_file_path(rec));
        const auto base = rec.substr(0, rec.find_last_of('.'));
        for(const char* ext : {".nts", ".nts.db", ".nts.db-wal", ".nts.db-shm", ".db", ".db-wal", ".db-shm"})
            std::filesystem::remove(base + ext);
    }
}

void test_r_thumb_maker::setup() { _whack(); }
void test_r_thumb_maker::teardown() { _whack(); }

namespace
{
// A recorder as the maker sees it: its cameras, each one's newest key frame, its recordings, a clock.
struct fake_recorder
{
    int64_t now {T0};
    vector<r_thumb_camera> cams {{"cam-a", RECS[0]}, {"cam-b", RECS[1]}};
    // Each camera's key frames fall at their own moments (cam-b's 7 ms after cam-a's).
    map<string, int64_t> key_ts {{"cam-a", T0}, {"cam-b", T0 + 7}};
    string failing;      // a camera whose picture can't be made
    string blank;        // a camera whose key frames decode to nothing
    // What the maker said of strips that stopped and went again: (camera, why), why empty for one going again.
    vector<pair<string, string>> stalls;
    int encoded {0};
    // Every recording: one that has filled (it writes over its oldest video, so its oldest frame moves on with the
    // clock) and holds span_days; or one that hasn't, whose oldest frame stays at `born`.
    bool filled {true};
    double span_days {0.1};
    int64_t born {T0 - 3600000};
    uint64_t file_bytes {100ULL << 20};
    int64_t bps {0};     // what the stream brings; 0 for not known
    int recording_asked {0};
    uint64_t disk_size {500ULL << 30};
    uint64_t disk_free {100ULL << 30};
    int disk_asked {0};
    // Called as the maker takes the list of cameras, after the list is made: what happens during a pass.
    function<void()> on_list;
    // Called as a strip being made again is about to be allocated.
    function<void(const string&)> on_making;

    r_thumb_maker_deps deps()
    {
        r_thumb_maker_deps d;
        d.cameras = [this]() {
            auto list = cams;
            if(on_list)
                on_list();
            return list;
        };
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
        d.encode = [this](const r_live_key_frame& kf) {
            if(!failing.empty() && key_ts[failing] == kf.ts)
                throw runtime_error("no room on the disk");
            if(!blank.empty() && key_ts[blank] == kf.ts)
                return vector<uint8_t>();
            ++encoded;
            return vector<uint8_t>(6300, (uint8_t)(kf.ts & 0xff));
        };
        d.recording = [this](const string&) {
            ++recording_asked;
            r_thumb_recording rec;
            rec.file_bytes = file_bytes;
            rec.newest_ms = now;
            rec.oldest_ms = filled ? now - (int64_t)(span_days * 86400000.0) : born;
            return rec;
        };
        d.bitrate = [this](const string&) { return bps; };
        d.disk = [this](const string&, uint64_t& size, uint64_t& free) { ++disk_asked; size = disk_size; free = disk_free; };
        d.now_ms = [this]() { return now; };
        d.on_making = [this](const string& id) {
            if(on_making)
                on_making(id);
        };
        d.on_stall = [this](const string& id, const string& why) { stalls.push_back({id, why}); };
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

bool any_file_of(const string& thumb_path)
{
    for(const auto& f : thumb_file_siblings(thumb_path))
        if(r_fs::file_exists(f))
            return true;
    return false;
}

uint64_t size_for(double days)
{
    return thumb_file_bytes(thumb_blocks_for_days(days));
}
}

void test_r_thumb_maker::test_a_picture_a_camera_each_interval()
{
    fake_recorder r;
    r_thumb_maker maker(r.deps());
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    RTF_ASSERT_EQUAL(held(RECS[0]), 1u);
    RTF_ASSERT_EQUAL(held(RECS[1]), 1u);
    // The thread looks every 2 s; nothing is due until the interval has gone by. Cameras first seen in one look have
    // their later turns a look apart, so their frames aren't all decoded at the same moment: the second camera's
    // comes one look before the first's.
    for(int i = 0; i < 8; ++i)
    {
        r.pass(2000);
        RTF_ASSERT_EQUAL(maker.run_once(), 0u);
    }
    r.pass(2000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL(held(RECS[0]), 1u);
    RTF_ASSERT_EQUAL(held(RECS[1]), 2u);
    r.pass(2000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL(held(RECS[0]), 2u);
    RTF_ASSERT_EQUAL(r.encoded, 4);
    // And each keeps its own turn from then on, an interval apart.
    for(int i = 0; i < 8; ++i)
    {
        r.pass(2000);
        RTF_ASSERT_EQUAL(maker.run_once(), 0u);
    }
    r.pass(2000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL(held(RECS[1]), 3u);
    r.pass(2000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL(held(RECS[0]), 3u);
    RTF_ASSERT_EQUAL(r.encoded, 6);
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
    // A camera with no key frame yet: nothing.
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
    RTF_ASSERT(maker.has_open("cam-a"));
    // cam-a is removed: its strip is closed (its files can go), and cam-b carries on.
    r.cams.erase(r.cams.begin());
    r.pass(20000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT(!maker.has_open("cam-a"));
    RTF_ASSERT(maker.has_open("cam-b"));
    RTF_ASSERT(thumb_remove_files(thumb_file_path(RECS[0])));
    // Added again: a new strip, and a picture at once, not an interval later.
    r.cams.insert(r.cams.begin(), {"cam-a", RECS[0]});
    r.pass(2000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL(held(RECS[0]), 1u);
}

// Whatever stops a camera's stream may delete its files next, and an open file can't be deleted on Windows: the
// recorder says so, and the strip is closed before that returns, with no pass in between.
void test_r_thumb_maker::test_a_released_camera_is_closed_at_once()
{
    fake_recorder r;
    r_thumb_maker maker(r.deps());
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    RTF_ASSERT(maker.has_open("cam-a"));
    maker.release("cam-a");
    RTF_ASSERT(!maker.has_open("cam-a"));
    RTF_ASSERT(maker.has_open("cam-b"));
    // A camera never heard of, or released twice: nothing.
    maker.release("cam-a");
    maker.release("cam-nope");
    // Its files go (a retention change), and the camera records again: a new strip, from its starting size.
    RTF_ASSERT(thumb_remove_files(thumb_file_path(RECS[0])));
    r.pass(20000);
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    RTF_ASSERT(maker.has_open("cam-a"));
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(thumb_file_path(RECS[0])), size_for(r_thumb_maker::STARTER_DAYS));
    RTF_ASSERT_EQUAL(held(RECS[0]), 1u);
}

// A pass that took its list of cameras before the release doesn't open the strip again behind it.
void test_r_thumb_maker::test_a_camera_released_during_a_pass_is_left_alone_by_it()
{
    fake_recorder r;
    r_thumb_maker maker(r.deps());
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    // The stream stops as the pass begins: the list it holds still names cam-a.
    r.on_list = [&]() { maker.release("cam-a"); };
    r.pass(20000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT(!maker.has_open("cam-a"));
    RTF_ASSERT_EQUAL(held(RECS[0]), 1u);
    // Still recording after all (a reconnect): the next pass has it again, in the strip it had.
    r.on_list = nullptr;
    r.pass(20000);
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    RTF_ASSERT(maker.has_open("cam-a"));
    RTF_ASSERT_EQUAL(held(RECS[0]), 2u);
}

// A camera's recordings are cleared while it goes on recording and nobody said so: the files are deleted and the
// camera never leaves the list. The next picture goes into a new strip, not into the deleted one. Not on Windows,
// where an open file can't be deleted: there the recorder releases a camera's strip before its files go (as
// test_the_keeper_releases_a_strip_before_its_files_can_go shows), and nothing deletes one under it.
void test_r_thumb_maker::test_a_strip_deleted_under_it_is_made_again()
{
#ifndef _WIN32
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
#endif
}

// A strip starts at a day of pictures, at once. A recording that has filled holds what it will hold: once two looks
// have seen that, its strip is made again for that span, with no bitrate asked, and its pictures go over into it.
void test_r_thumb_maker::test_a_filled_recordings_strip_is_sized_for_its_span()
{
    fake_recorder r;
    r.cams.pop_back();
    r.span_days = 2.0;
    r.bps = 0;
    r_thumb_maker maker(r.deps());
    const auto path = thumb_file_path(RECS[0]);
    // What a strip being made again left behind when the recorder stopped in the middle: cleared with the first strip.
    r_thumb_storage_file::allocate(r_thumb_maker::making_path(path), 2);
    // And a catalog that had the strip's name before the strip did (the strip itself is renamed last): a bigger
    // strip's, with pictures in it.
    {
        const string bigger = path + ".bigger";
        r_thumb_storage_file::allocate(bigger, thumb_blocks_for_days(2.0));
        {
            r_thumb_storage_file f(bigger);
            const vector<uint8_t> picture(6300, 7);
            for(int i = 0; i < 300; ++i)
                f.write(T0 - (300 - i) * 20000LL, picture.data(), picture.size());
        }
        std::filesystem::rename(bigger + ".db", path + ".db");
        thumb_remove_files(bigger);
    }
    // One look can't tell a filled recording from a new one: the starting size, and a picture already.
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT(!any_file_of(r_thumb_maker::making_path(path)));
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(r_thumb_maker::STARTER_DAYS));
    RTF_ASSERT_EQUAL(size_for(r_thumb_maker::STARTER_DAYS), (uint64_t)65536 + 34ULL * 1024 * 1024);
    r.pass(20000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    r.pass(20000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL(r.recording_asked, 1);
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(r_thumb_maker::STARTER_DAYS));
    // The second look, a minute after the first: its oldest frame has moved on. Two days.
    r.pass(20000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL(r.recording_asked, 2);
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(2.0));
    RTF_ASSERT(maker.has_open("cam-a"));
    RTF_ASSERT(!any_file_of(r_thumb_maker::making_path(path)));
    // Every picture so far is in the new strip.
    RTF_ASSERT_EQUAL(held(RECS[0]), 4u);
    RTF_ASSERT_EQUAL(read_thumbnails(path, 0, T0 * 2).front().ts_ms, T0);
    // The same size after more pictures: it doesn't grow, and it isn't made again.
    for(int i = 0; i < 30; ++i)
    {
        r.pass(20000);
        RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    }
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(2.0));
    RTF_ASSERT_EQUAL(held(RECS[0]), 34u);
    // After its first twenty minutes the recording is looked at once an hour, not once a minute.
    for(int i = 0; i < 60; ++i)
    {
        r.pass(20000);
        maker.run_once();
    }
    const int asked = r.recording_asked;
    for(int i = 0; i < 90; ++i)
    {
        r.pass(20000);
        maker.run_once();
    }
    RTF_ASSERT(r.recording_asked <= asked + 1);
    // The margin: 2 GiB, whatever the disk's size.
    RTF_ASSERT_EQUAL(r_thumb_maker::room_needed(100), 100 + (2ULL << 30));
}

// A new camera's recording hasn't filled: its strip stays at its starting size until ten minutes of recording give a
// mean bitrate, and is then sized from the file's size over that mean, never from a stream's first seconds.
void test_r_thumb_maker::test_a_new_cameras_strip_waits_for_ten_minutes_of_bitrate()
{
    fake_recorder r;
    r.cams.pop_back();
    r.filled = false;
    r.born = T0;
    // A stream's first seconds are a key frame: ten times its real rate. Then 100 KB/s into a file of 3 days of that.
    r.file_bytes = 100000ULL * 86400 * 3;
    r.bps = 1000000;
    r_thumb_maker maker(r.deps());
    const auto path = thumb_file_path(RECS[0]);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    r.bps = 100000;
    int64_t waited = 0;
    for(; waited + 10000 < r_thumb_maker::SAMPLE_MS; waited += 10000)
    {
        r.pass(10000);
        maker.run_once();
        RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(r_thumb_maker::STARTER_DAYS));
    }
    const size_t before = held(RECS[0]);
    RTF_ASSERT(before >= 29u);
    r.pass(20000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    // The stream's first seconds were never sampled: 3 days, not the 2.6 a mean with them in it gives.
    const auto blocks = thumb_blocks_of_file(path);
    RTF_ASSERT_EQUAL(blocks, thumb_blocks_for_days(3.0));
    RTF_ASSERT_EQUAL(held(RECS[0]), before + 1);
    // Sized once: the mean going on to change (busy hours, at four times the rate) doesn't move it again, not even
    // after the day a strip just made again is left alone for.
    r.bps = 400000;
    r.pass(r_thumb_maker::RECHECK_MS);
    for(int i = 0; i < 4 * 180; ++i)
    {
        r.pass(20000);
        maker.run_once();
    }
    RTF_ASSERT_EQUAL(thumb_blocks_of_file(path), blocks);
}

void test_r_thumb_maker::test_the_days_a_strip_is_sized_for()
{
    const int64_t TEN_MIN = r_thumb_maker::SAMPLE_MS;
    const uint64_t FILE = 100000ULL * 86400 * 7;   // 7 days at 100 KB/s
    // Filled: the span, whatever the bitrate says, even a quiet one.
    RTF_ASSERT_EQUAL(r_thumb_maker::strip_days(true, 14.0, FILE, 100000.0, TEN_MIN, 60), 14.0);
    RTF_ASSERT_EQUAL(r_thumb_maker::strip_days(true, 14.0, FILE, 100.0, TEN_MIN, 60), 14.0);
    RTF_ASSERT_EQUAL(r_thumb_maker::strip_days(true, 14.0, 0, 0.0, 0, 0), 14.0);
    RTF_ASSERT_EQUAL(r_thumb_maker::strip_days(true, 0.0, FILE, 100000.0, TEN_MIN, 60), 0.0);
    // Not filled: nothing until ten minutes and enough samples of bitrate.
    RTF_ASSERT_EQUAL(r_thumb_maker::strip_days(false, 0.01, FILE, 100000.0, TEN_MIN - 1, 60), 0.0);
    RTF_ASSERT_EQUAL(r_thumb_maker::strip_days(false, 0.01, FILE, 100000.0, TEN_MIN, r_thumb_maker::SAMPLES_MIN - 1), 0.0);
    RTF_ASSERT_EQUAL(r_thumb_maker::strip_days(false, 0.01, FILE, 0.0, TEN_MIN, 60), 0.0);
    RTF_ASSERT_EQUAL(r_thumb_maker::strip_days(false, 0.01, 0, 100000.0, TEN_MIN, 60), 0.0);
    // Then the file over the mean.
    RTF_ASSERT_EQUAL(r_thumb_maker::strip_days(false, 0.01, FILE, 100000.0, TEN_MIN, 60), 7.0);
    // A quiet ten minutes reads low: never the 30 days a strip may hold for it, 15 at most.
    RTF_ASSERT_EQUAL(r_thumb_maker::strip_days(false, 0.01, FILE, 1000.0, TEN_MIN, 60), r_thumb_maker::ESTIMATE_MAX_DAYS);
    RTF_ASSERT(r_thumb_maker::ESTIMATE_MAX_DAYS < (double)THUMB_MAX_DAYS);
    // And never less than the recording already holds.
    RTF_ASSERT_EQUAL(r_thumb_maker::strip_days(false, 9.0, FILE, 200000.0, TEN_MIN, 60), 9.0);
    RTF_ASSERT_EQUAL(r_thumb_maker::strip_days(false, 40.0, FILE, 1000.0, TEN_MIN, 60), 40.0);

    // The wrong size for a filled recording: more than half again off, either way.
    const auto blocks = [](double days) { return thumb_blocks_for_days(days); };
    RTF_ASSERT(!r_thumb_maker::wrong_size(blocks(10.0), 10.0));
    RTF_ASSERT(!r_thumb_maker::wrong_size(blocks(10.0), 14.0));
    RTF_ASSERT(r_thumb_maker::wrong_size(blocks(10.0), 16.0));
    RTF_ASSERT(!r_thumb_maker::wrong_size(blocks(10.0), 7.0));
    RTF_ASSERT(r_thumb_maker::wrong_size(blocks(10.0), 6.0));
    // A span past the 30 days a strip may hold is not a reason to make a 30-day strip again.
    RTF_ASSERT(!r_thumb_maker::wrong_size(blocks(30.0), 200.0));
    RTF_ASSERT(!r_thumb_maker::wrong_size(0, 10.0));
    RTF_ASSERT(!r_thumb_maker::wrong_size(blocks(10.0), 0.0));
}

// A strip sized from an estimate is put right once its recording has filled, when it is well off. Its newest pictures
// go over into the new strip, as many as CARRY_MAX.
void test_r_thumb_maker::test_a_strip_far_from_its_filled_recordings_span_is_made_again()
{
    fake_recorder r;
    r.cams.pop_back();
    r.filled = false;
    r.born = T0;
    r.file_bytes = 100000ULL * 86400 * 3;
    r.bps = 100000;
    r_thumb_maker maker(r.deps());
    const auto path = thumb_file_path(RECS[0]);
    for(int64_t waited = 0; waited <= r_thumb_maker::SAMPLE_MS + 20000; waited += 10000)
    {
        maker.run_once();
        r.pass(10000);
    }
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(3.0));
    // A strip just made again is left alone for a day, whatever is learned meanwhile.
    RTF_ASSERT(r_thumb_maker::RECHECK_MS > 2 * r_thumb_maker::SETTLED_WATCH_MS);
    r.pass(r_thumb_maker::RECHECK_MS);
    // Two days on and still not filled: it stays as it is, though the span is nothing like 3 days yet.
    for(int i = 0; i < 25 * 180; ++i)
    {
        r.pass(20000);
        maker.run_once();
    }
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(3.0));
    const size_t before = held(RECS[0]);
    RTF_ASSERT(before > r_thumb_maker::CARRY_MAX);
    // It fills, holding under five hours: the camera's real bitrate was many times the ten minutes'.
    // Within two hourly looks the strip is made again, at the day a strip is for at least.
    r.filled = true;
    r.span_days = 0.2;
    int passes = 0;
    for(; passes < 2 * 180 + 2 && (uint64_t)r_fs::file_size(path) != size_for(1.0); ++passes)
    {
        r.pass(20000);
        maker.run_once();
    }
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(1.0));
    RTF_ASSERT(maker.has_open("cam-a"));
    // Its newest day of pictures went over, and the pass's own picture after them.
    RTF_ASSERT_EQUAL(r_thumb_maker::CARRY_MAX, (size_t)4320);
    auto kept = read_thumbnails(path, 0, T0 * 2, 0, 100000);
    RTF_ASSERT_EQUAL(kept.size(), r_thumb_maker::CARRY_MAX + 1);
    RTF_ASSERT_EQUAL(kept.back().ts_ms, r.key_ts["cam-a"]);
    RTF_ASSERT_EQUAL(kept.front().ts_ms, r.key_ts["cam-a"] - (int64_t)r_thumb_maker::CARRY_MAX * 20000);
    // A recording that comes to hold a little more (a quieter week) leaves the strip alone.
    r.span_days = 1.3;
    for(int i = 0; i < 2 * 180 + 2; ++i)
    {
        r.pass(20000);
        maker.run_once();
    }
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(1.0));
    RTF_ASSERT_EQUAL(held(RECS[0]), r_thumb_maker::CARRY_MAX + 1 + 2 * 180 + 2);
}

// A bigger strip is only made with the room for it (the old one's room counted as coming back); without, it stays.
void test_r_thumb_maker::test_a_strip_is_not_made_bigger_without_the_room()
{
    fake_recorder r;
    r.cams.pop_back();
    r.span_days = 4.0;
    r_thumb_maker maker(r.deps());
    const auto path = thumb_file_path(RECS[0]);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(1.0));
    // The recording holds 4 days, as the second look finds, on a disk with only its margin free.
    r.span_days = 4.0;
    r.disk_size = 100ULL << 30;
    r.disk_free = (2ULL << 30) + (64ULL << 20);
    for(int i = 0; i < 2 * 180 + 2; ++i)
    {
        r.pass(20000);
        maker.run_once();
    }
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(1.0));
    RTF_ASSERT(maker.has_open("cam-a"));
    const size_t kept = held(RECS[0]);
    RTF_ASSERT(kept > 300u);
    // Room comes: at the next daily look it is made again at 4 days.
    r.disk_free = 50ULL << 30;
    for(int i = 0; i < 180; ++i)
    {
        r.pass(20000);
        maker.run_once();
    }
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(1.0));
    r.pass(r_thumb_maker::RECHECK_MS);
    maker.run_once();
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(4.0));
}

// The old strip is deleted before the new one is made, so its room counts towards the new one's: a disk that has the
// room only with it counted still gets the bigger strip.
void test_r_thumb_maker::test_the_old_strips_room_counts_towards_the_new_one()
{
    fake_recorder r;
    r.cams.pop_back();
    r.span_days = 4.0;
    r_thumb_maker maker(r.deps());
    const auto path = thumb_file_path(RECS[0]);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(1.0));
    // 2 GiB is kept clear. Free: 20 MiB short of the new strip and the margin, and the old strip is 34 MiB.
    r.disk_size = 100ULL << 30;
    r.disk_free = (2ULL << 30) + size_for(4.0) - (20ULL << 20);
    RTF_ASSERT(r.disk_free < r_thumb_maker::room_needed(size_for(4.0)));
    RTF_ASSERT(r.disk_free + size_for(1.0) >= r_thumb_maker::room_needed(size_for(4.0)));
    r.pass(r_thumb_maker::WATCH_MS);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(4.0));
    RTF_ASSERT_EQUAL(held(RECS[0]), 2u);
}

// A disk without the room: no strip, no pictures, one look a day, and the cameras that have strips carry on. With the
// room back, the strip is made at the next look.
void test_r_thumb_maker::test_no_strip_without_room_and_a_look_a_day()
{
    fake_recorder r;
    // 2 GiB free on a 100 GiB disk: under the strip's 34 MiB plus the 2 GiB kept clear.
    r.disk_size = 100ULL << 30;
    r.disk_free = 2ULL << 30;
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

// A recorder whose recordings are allocated whole fills its disk by design: a 2.8 TB disk with 33 GB free still gets
// its strips, the margin being a set amount and not a share of the disk.
void test_r_thumb_maker::test_a_large_disk_its_recordings_fill_still_gets_strips()
{
    fake_recorder r;
    r.disk_size = 2800ULL * 1000 * 1000 * 1000;
    r.disk_free = 33ULL * 1000 * 1000 * 1000;
    r_thumb_maker maker(r.deps());
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    RTF_ASSERT(r_fs::file_exists(thumb_file_path(RECS[0])));
    RTF_ASSERT(r_fs::file_exists(thumb_file_path(RECS[1])));
}

// A strip file left broken (power lost as it was being made) never opens. After three tries it is deleted and made
// again, and the camera has its pictures; it isn't retried for ever.
void test_r_thumb_maker::test_a_strip_file_that_never_opens_is_made_again()
{
    fake_recorder r;
    r.cams.pop_back();
    const auto path = thumb_file_path(RECS[0]);
    const vector<uint8_t> junk(4096, 0x5a);
    r_fs::write_file(junk.data(), junk.size(), path);
    r_thumb_maker maker(r.deps());
    for(int tries = 1; tries <= r_thumb_maker::OPEN_FAILURES_MAX; ++tries)
    {
        RTF_ASSERT_EQUAL(maker.run_once(), 0u);
        RTF_ASSERT(!maker.has_open("cam-a"));
        // Still the broken file until the last try.
        RTF_ASSERT_EQUAL(r_fs::file_exists(path), tries < r_thumb_maker::OPEN_FAILURES_MAX);
        r.pass(r_thumb_maker::RETRY_AFTER_MS);
    }
    // Made again at its starting size, and written to.
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(r_thumb_maker::STARTER_DAYS));
    RTF_ASSERT(maker.has_open("cam-a"));
    RTF_ASSERT_EQUAL(held(RECS[0]), 1u);
}

// Allocating a bigger strip takes the time, so it is done with no lock held, under a name of the maker's own: a camera
// released in the middle of it is released at once, and nothing of the half-made strip is left.
void test_r_thumb_maker::test_a_release_while_a_strip_is_allocated_does_not_wait()
{
    fake_recorder r;
    r.cams.pop_back();
    r.span_days = 4.0;
    r_thumb_maker maker(r.deps());
    const auto path = thumb_file_path(RECS[0]);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    int told = 0;
    bool old_there = true, new_there = true;
    std::atomic<bool> was_open {true};
    bool waited = false;
    std::thread releaser;
    r.on_making = [&](const string& id) {
        if(id != "cam-a")
            return;
        ++told;
        // The old strip is closed and gone already.
        old_there = any_file_of(path);
        // Released from another thread, as the recorder does it, and given five seconds: with the maker's lock held
        // here it would only return once this pass has let the camera go.
        std::promise<void> released;
        auto done = released.get_future();
        releaser = std::thread([&maker, &was_open, p = std::move(released)]() mutable {
            was_open = maker.has_open("cam-a");
            maker.release("cam-a");
            p.set_value();
        });
        waited = done.wait_for(std::chrono::seconds(5)) != std::future_status::ready;
        new_there = any_file_of(r_thumb_maker::making_path(path));
    };
    r.pass(r_thumb_maker::WATCH_MS);
    const size_t written = maker.run_once();
    if(releaser.joinable())
        releaser.join();
    RTF_ASSERT_EQUAL(told, 1);
    RTF_ASSERT(!waited);
    RTF_ASSERT_EQUAL(written, 0u);
    RTF_ASSERT(!was_open.load() && !old_there && !new_there);
    // Released: the maker holds nothing of the camera's, and what it was making is gone, not given the strip's name.
    RTF_ASSERT(!maker.has_open("cam-a"));
    RTF_ASSERT(!any_file_of(path));
    RTF_ASSERT(!any_file_of(r_thumb_maker::making_path(path)));
    // Still recording: picked up afresh, from a starting strip, and sized again once its recording is seen to be full.
    r.on_making = nullptr;
    r.pass(2000);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(r_thumb_maker::STARTER_DAYS));
    r.pass(r_thumb_maker::WATCH_MS);
    RTF_ASSERT_EQUAL(maker.run_once(), 1u);
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(4.0));
    RTF_ASSERT(!any_file_of(r_thumb_maker::making_path(path)));
    RTF_ASSERT_EQUAL(held(RECS[0]), 2u);
}

// A new strip that can't be had, after the old one was deleted for it: the camera starts a new strip when it is next
// tried, and the pictures read from the old one go into that. Whether it couldn't be allocated, or couldn't be given the
// strip's name. Into that new strip only: a strip that turns up there meanwhile isn't one they belong in.
void test_r_thumb_maker::test_a_strip_that_cant_be_made_again_keeps_its_pictures()
{
    enum how { NOT_ALLOCATED, NOT_RENAMED, ANOTHER_STRIP_THERE };
    for(how h : {NOT_ALLOCATED, NOT_RENAMED, ANOTHER_STRIP_THERE})
    {
        _whack();
        fake_recorder r;
        r.cams.pop_back();
        r.span_days = 4.0;
        r_thumb_maker maker(r.deps());
        const auto path = thumb_file_path(RECS[0]);
        const string in_the_way = path + ".db";
        RTF_ASSERT_EQUAL(maker.run_once(), 1u);
        r.pass(20000);
        RTF_ASSERT_EQUAL(maker.run_once(), 1u);
        r.on_making = [&](const string&) {
            if(h != NOT_RENAMED)
                throw runtime_error("no space left on the disk");
            // The catalog's name is taken by something that can't be renamed over: a directory with a file in it.
            std::filesystem::create_directory(in_the_way);
            std::ofstream f(in_the_way + "/x");
            f << "x";
        };
        r.pass(r_thumb_maker::WATCH_MS - 20000);
        RTF_ASSERT_EQUAL(maker.run_once(), 0u);
        RTF_ASSERT(!maker.has_open("cam-a"));
        RTF_ASSERT(!r_fs::file_exists(path));
        if(h == NOT_RENAMED)
            std::filesystem::remove_all(in_the_way);
        else
            RTF_ASSERT(!any_file_of(r_thumb_maker::making_path(path)));
        // Left alone like any camera that failed.
        r.on_making = nullptr;
        r.pass(20000);
        RTF_ASSERT_EQUAL(maker.run_once(), 0u);
        RTF_ASSERT(!r_fs::file_exists(path));
        if(h == ANOTHER_STRIP_THERE)
            r_thumb_storage_file::allocate(path, thumb_blocks_for_days(r_thumb_maker::STARTER_DAYS));
        r.pass(r_thumb_maker::RETRY_AFTER_MS);
        RTF_ASSERT_EQUAL(maker.run_once(), 1u);
        RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(r_thumb_maker::STARTER_DAYS));
        RTF_ASSERT(!any_file_of(r_thumb_maker::making_path(path)));
        auto kept = read_thumbnails(path, 0, T0 * 2);
        if(h == ANOTHER_STRIP_THERE)
        {
            RTF_ASSERT_EQUAL(kept.size(), 1u);
            continue;
        }
        // A starting strip with the two pictures and the pass's own.
        RTF_ASSERT_EQUAL(kept.size(), 3u);
        RTF_ASSERT_EQUAL(kept[0].ts_ms, T0);
        RTF_ASSERT_EQUAL(kept[1].ts_ms, T0 + 20000);
        // They were written once: nothing more of them the next time.
        r.pass(20000);
        RTF_ASSERT_EQUAL(maker.run_once(), 1u);
        RTF_ASSERT_EQUAL(held(RECS[0]), 4u);
        // The size is tried again after a day, and then it is made.
        r.pass(r_thumb_maker::RECHECK_MS);
        RTF_ASSERT_EQUAL(maker.run_once(), 1u);
        RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(4.0));
    }
}

// A camera whose stream stops and comes back within the hour goes on with the bitrate samples it had, the time away not
// counted: a camera that reconnects now and then still gets its strip sized. Away for longer, it starts over.
void test_r_thumb_maker::test_a_camera_back_soon_goes_on_with_its_bitrate_samples()
{
    fake_recorder r;
    r.cams.pop_back();
    r.filled = false;
    r.born = T0;
    r.file_bytes = 100000ULL * 86400 * 3;
    r.bps = 100000;
    r_thumb_maker maker(r.deps());
    const auto path = thumb_file_path(RECS[0]);
    auto record = [&](int64_t ms) {
        for(int64_t t = 0; t < ms; t += 10000)
        {
            maker.run_once();
            r.pass(10000);
        }
    };
    // Six minutes of recording, then away for over an hour: what was sampled is dropped.
    record(6 * 60000);
    maker.release("cam-a");
    r.pass(r_thumb_maker::SAMPLES_KEEP_MS + 60000);
    // Back for nine minutes: fifteen in all, but only nine that count. Still its starting strip.
    record(9 * 60000);
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(r_thumb_maker::STARTER_DAYS));
    // Its stream drops for a minute, the maker told by a release. Back: not sized at once, as the minute away isn't a
    // minute sampled.
    maker.release("cam-a");
    r.pass(60000);
    record(40000);
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(r_thumb_maker::STARTER_DAYS));
    // It drops again, the maker just finding it gone from the list. Back: sized within two minutes, not after ten.
    r.cams.clear();
    maker.run_once();
    RTF_ASSERT(!maker.has_open("cam-a"));
    r.pass(60000);
    r.cams.push_back({"cam-a", RECS[0]});
    record(100000);
    RTF_ASSERT_EQUAL((uint64_t)r_fs::file_size(path), size_for(3.0));
}

// The stream keeper's wiring, read from its source (a keeper needs live cameras): a camera's strip is released before
// anything that lets its files be deleted. A suspend releases before its ack; a stream taken out of the list, by the pass
// or by a settings change, is released as it is handed to teardown; and "not recording" is only answered after a release.
void test_r_thumb_maker::test_the_keeper_releases_a_strip_before_its_files_can_go()
{
    std::ifstream in(std::string(R_VSS_SOURCE_DIR) + "/r_stream_keeper.cpp");
    RTF_ASSERT(in.good());
    std::stringstream ss;
    ss << in.rdbuf();
    const auto src = ss.str();

    const auto suspend = src.find("cmd.first.cmd == R_SK_SUSPEND");
    RTF_ASSERT(suspend != string::npos);
    const auto resume = src.find("cmd.first.cmd == R_SK_RESUME", suspend);
    RTF_ASSERT(resume != string::npos);
    const auto taken_out = src.find("_streams.erase(it)", suspend);
    const auto released = src.find("_release_pictures(cmd.first.id)", suspend);
    const auto acked = src.find("cmd.second.set_value(result)", suspend);
    RTF_ASSERT(taken_out != string::npos && released != string::npos && acked != string::npos);
    // Out of the list first (or the maker's next pass would open it again), then released, then the ack.
    RTF_ASSERT(taken_out < released && released < acked && acked < resume);

    const auto doomed = src.find("for(auto& rc : doomed)");
    RTF_ASSERT(doomed != string::npos);
    const auto torn_down = src.find("_tear_down(std::move(rc))", doomed);
    RTF_ASSERT(torn_down != string::npos && torn_down < src.find("doomed.clear()", doomed));

    const auto saved = src.find("bool r_stream_keeper::settings_saved(");
    RTF_ASSERT(saved != string::npos);
    const auto saved_out = src.find("streams.erase(camera_id)", saved);
    const auto saved_torn_down = src.find("_tear_down(std::move(rc))", saved);
    RTF_ASSERT(saved_out != string::npos && saved_torn_down != string::npos && saved_out < saved_torn_down);

    // Both by the same two: _tear_down releases before it hands over, and _release_pictures releases the strip.
    const auto tear_down = src.find("void r_stream_keeper::_tear_down(");
    RTF_ASSERT(tear_down != string::npos);
    const auto handed_released = src.find("_release_pictures(camera.id)", tear_down);
    const auto handed_over = src.find("_teardowns.push(", tear_down);
    RTF_ASSERT(handed_released != string::npos && handed_over != string::npos && handed_released < handed_over);
    const auto release = src.find("void r_stream_keeper::_release_pictures(");
    RTF_ASSERT(release != string::npos);
    const auto strip = src.find("_thumb_maker->release(camera_id)", release);
    RTF_ASSERT(strip != string::npos && strip < src.find("\n}\n", release));

    const auto asked = src.find("bool r_stream_keeper::recording_now(");
    RTF_ASSERT(asked != string::npos);
    const auto asked_released = src.find("_thumb_maker->release(id)", asked);
    const auto answered = src.find("return recording;", asked);
    RTF_ASSERT(asked_released != string::npos && answered != string::npos && asked_released < answered);
    // And is_recording() is answered by recording_now().
    const auto is_recording = src.find("cmd.first.cmd == R_SK_IS_RECORDING");
    RTF_ASSERT(is_recording != string::npos);
    const auto is_answered = src.find("cmd.second.set_value(result)", is_recording);
    RTF_ASSERT(src.substr(is_recording, is_answered - is_recording).find("recording_now(cmd.first.id)") != string::npos);
}

void test_r_thumb_maker::test_it_starts_and_stops()
{
    fake_recorder r;
    r_thumb_maker maker(r.deps());
    maker.start();
    maker.start();   // a second start is the same thread
    maker.stop();
    maker.stop();
    // Stopped: nothing runs on its own, and a look by hand still works; so does a release. The thread may have made a
    // pass before it stopped, so the look is an interval on, with a new key frame from each camera.
    r.pass(r_thumb_maker::INTERVAL_MS);
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    maker.release("cam-a");
    RTF_ASSERT(!maker.has_open("cam-a"));
}

namespace
{
// A recording whose video runs from first_ms to last_ms (a key frame at each end).
void make_recording(const string& rec, int64_t first_ms, int64_t last_ms)
{
    r_storage_file::allocate(rec, 65536, 40);
    r_storage_file sf(rec);
    r_nullable<string> vp;
    vp.set_value(string(""));
    auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);
    const vector<uint8_t> frame(64, 0x41);
    sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), true, first_ms, 0);
    sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), true, last_ms, last_ms - first_ms);
}

// A strip beside it with n pictures, 20 s apart from first_ms.
void make_strip(const string& rec, int64_t first_ms, int n)
{
    const auto path = thumb_file_path(rec);
    r_thumb_storage_file::allocate(path, 64);
    r_thumb_storage_file f(path);
    const vector<uint8_t> image(2000, 0x7e);
    for(int i = 0; i < n; ++i)
        f.write(first_ms + (int64_t)i * 20000, image.data(), image.size());
}
}

// What /thumbnails answers from: never a picture from before the recording's oldest frame, where the camera's strip
// begins, and whether the span holds more than one answer does.
void test_r_thumb_maker::test_the_query_clips_to_the_recording_and_says_where_the_strip_begins()
{
    const int64_t now = chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
    const int64_t base = now - 5 * 3600000LL;
    const auto at = [](int64_t ms) { return r_time_utils::epoch_millis_to_tp(ms); };

    // cam-a: the strip still holds five pictures from before what is left of the recording.
    make_recording(QUERY_RECS[0], base, base + 600000);
    make_strip(QUERY_RECS[0], base - 100000, 20);
    // cam-b: the recording is older than its strip (video from before strips were kept), and the strip is long.
    make_recording(QUERY_RECS[1], base, base + 4 * 3600000LL);
    make_strip(QUERY_RECS[1], base + 200000, 700);
    // cam-c: no strip at all.
    make_recording(QUERY_RECS[2], base, base + 600000);

    r_fs::mkdir(QUERY_TOP);
    r_disco::r_devices devices(QUERY_TOP);
    devices.start();
    const char* ids[] = {"cam-a", "cam-b", "cam-c"};
    for(int i = 0; i < 3; ++i)
    {
        r_disco::r_camera cam;
        cam.id = ids[i];
        cam.state = "assigned";
        cam.record_file_path.set_value(QUERY_RECS[i]);
        devices.save_camera(cam);
    }

    // cam-a: only the pictures of video that is still there, and the strip is said to begin with the recording.
    auto a = query_get_thumbnails(QUERY_TOP, devices, "cam-a", at(base - 3600000), at(now), 0);
    RTF_ASSERT_EQUAL(a.pictures.size(), 15u);
    RTF_ASSERT_EQUAL(a.pictures.front().ts_ms, base);
    RTF_ASSERT_EQUAL(a.strip_from_ms, base);
    RTF_ASSERT(!a.more);
    // A span of its own inside that.
    auto part = query_get_thumbnails(QUERY_TOP, devices, "cam-a", at(base + 40000), at(base + 100000), 0);
    RTF_ASSERT_EQUAL(part.pictures.size(), 4u);
    RTF_ASSERT_EQUAL(part.strip_from_ms, base);

    // cam-b: the strip begins after the recording does. A span before that is empty, and strip_from says why.
    auto early = query_get_thumbnails(QUERY_TOP, devices, "cam-b", at(base), at(base + 100000), 0);
    RTF_ASSERT(early.pictures.empty());
    RTF_ASSERT_EQUAL(early.strip_from_ms, base + 200000);
    // The whole span holds more than one answer: its oldest 600, and that there are more.
    auto b = query_get_thumbnails(QUERY_TOP, devices, "cam-b", at(base), at(now), 0);
    RTF_ASSERT_EQUAL(b.pictures.size(), (size_t)THUMB_READ_MAX);
    RTF_ASSERT_EQUAL(b.pictures.front().ts_ms, base + 200000);
    RTF_ASSERT(b.more);
    // Exactly what fits is not "more"; nor is a thinned read that fits.
    auto fits = query_get_thumbnails(QUERY_TOP, devices, "cam-b", at(base), at(base + 200000 + 599 * 20000), 0);
    RTF_ASSERT_EQUAL(fits.pictures.size(), (size_t)THUMB_READ_MAX);
    RTF_ASSERT(!fits.more);
    auto thinned = query_get_thumbnails(QUERY_TOP, devices, "cam-b", at(base), at(now), 60000);
    RTF_ASSERT_EQUAL(thinned.pictures.size(), 234u);
    RTF_ASSERT(!thinned.more);

    // cam-c: no strip. Nothing, and 0 for where it begins.
    auto c = query_get_thumbnails(QUERY_TOP, devices, "cam-c", at(base), at(now), 0);
    RTF_ASSERT(c.pictures.empty());
    RTF_ASSERT_EQUAL(c.strip_from_ms, (int64_t)0);
    RTF_ASSERT(!c.more);

    RTF_ASSERT_THROWS(query_get_thumbnails(QUERY_TOP, devices, "cam-nope", at(base), at(now), 0), r_not_found_exception);
    devices.stop();
}

void test_r_thumb_maker::test_a_strip_that_keeps_nothing_while_its_stream_goes_on_says_so()
{
    fake_recorder r;
    r_thumb_maker maker(r.deps());
    RTF_ASSERT_EQUAL(maker.run_once(), 2u);
    // cam-a's key frames go on coming, but none can be made into a picture.
    r.blank = "cam-a";
    auto go = [&](int64_t until) {
        while(r.now < until)
        {
            r.pass(r_thumb_maker::TICK_MS);
            maker.run_once();
        }
    };
    go(T0 + r_thumb_maker::STALL_MS - r_thumb_maker::TICK_MS);
    RTF_ASSERT(r.stalls.empty());
    // Past STALL_MS it is said, once, with why; cam-b goes on as ever.
    go(T0 + r_thumb_maker::STALL_MS + 3 * r_thumb_maker::INTERVAL_MS);
    RTF_ASSERT_EQUAL(r.stalls.size(), 1u);
    RTF_ASSERT_EQUAL(r.stalls[0].first, string("cam-a"));
    RTF_ASSERT(r.stalls[0].second.find("couldn't be made into a picture") != string::npos);
    RTF_ASSERT_EQUAL(held(RECS[0]), 1u);
    RTF_ASSERT(held(RECS[1]) > 5u);
    // Mended: the next picture is kept, and that is said too.
    r.blank.clear();
    go(r.now + r_thumb_maker::INTERVAL_MS);
    RTF_ASSERT_EQUAL(held(RECS[0]), 2u);
    RTF_ASSERT_EQUAL(r.stalls.size(), 2u);
    RTF_ASSERT_EQUAL(r.stalls[1].first, string("cam-a"));
    RTF_ASSERT(r.stalls[1].second.empty());

    // A camera whose stream brings nothing new (stopped, or a key frame now and then) has no picture to miss: nothing
    // is said of it, however long.
    for(int64_t until = r.now + 3 * r_thumb_maker::STALL_MS; r.now < until;)
    {
        r.now += r_thumb_maker::TICK_MS;
        r.key_ts["cam-a"] += r_thumb_maker::TICK_MS;
        maker.run_once();
    }
    RTF_ASSERT_EQUAL(r.stalls.size(), 2u);
}

