#include "test_r_camera_stats.h"
#include "r_vss/r_camera_stats.h"
#include "r_utils/r_file.h"
#include "r_utils/r_time_utils.h"
#include <chrono>
#include <cstdio>
#include <ctime>
#include <atomic>
#include <future>
#include <mutex>
#include <thread>
#include <string>
#include <vector>

using namespace r_vss;
using namespace r_utils;
using namespace std;
using namespace std::chrono;

REGISTER_TEST_FIXTURE(test_r_camera_stats);

static motion_event_info _event(system_clock::time_point start)
{
    motion_event_info e {};
    e.start = start;
    e.end = start + seconds(10);
    return e;
}

static r_storage::r_metadata_entry _entry(const string& json)
{
    r_storage::r_metadata_entry e;
    e.stream_tag = "yolox_motion_plugin";
    e.json_data = json;
    e.timestamp_ms = 0;
    return e;
}

static void _write(const string& path, size_t bytes)
{
    FILE* f = fopen(path.c_str(), "wb");
    string data(bytes, 'x');
    fwrite(data.data(), 1, data.size(), f);
    fclose(f);
}

void test_r_camera_stats::test_motion_hour_buckets()
{
    auto day = system_clock::time_point(hours(24 * 20000));
    vector<motion_event_info> events {
        _event(day - minutes(5)),                       // yesterday: not counted
        _event(day),                                    // 00:00
        _event(day + minutes(59)),                      // 00:59
        _event(day + hours(13) + minutes(5)),           // 13:05
        _event(day + hours(23) + minutes(59)),          // 23:59
        _event(day + hours(24)),                        // tomorrow: not counted
    };
    auto b = motion_hour_buckets(events, day);
    RTF_ASSERT_EQUAL(b[0], 2);
    RTF_ASSERT_EQUAL(b[13], 1);
    RTF_ASSERT_EQUAL(b[23], 1);
    int total = 0;
    for(int n : b)
        total += n;
    RTF_ASSERT_EQUAL(total, 4);
}

void test_r_camera_stats::test_count_detections()
{
    vector<r_storage::r_metadata_entry> entries {
        // Two people and a car in one event count once each.
        _entry(R"({"analytics": {"detections": [{"class_name": "person"}, {"class_name": "person"}, {"class_name": "car"}], "total_detections": 3}})"),
        _entry(R"({"analytics": {"detections": [{"class_name": "person"}, {"class_name": "dog"}]}})"),
        _entry(R"({"analytics": {"detections": [{"class_name": "truck"}, {"class_name": "backpack"}]}})"),
        _entry("not json"),
        _entry(R"({"analytics": {"total_detections": 0}})"),
    };
    auto c = count_detections(entries);
    RTF_ASSERT_EQUAL(c.size(), (size_t)4);
    RTF_ASSERT_EQUAL(c[0].first, string("person"));
    RTF_ASSERT_EQUAL(c[0].second, 2);
    RTF_ASSERT_EQUAL(c[1].first, string("vehicle"));
    RTF_ASSERT_EQUAL(c[1].second, 2);
    // Ties keep name order.
    RTF_ASSERT_EQUAL(c[2].first, string("animal"));
    RTF_ASSERT_EQUAL(c[3].first, string("backpack"));

    RTF_ASSERT_EQUAL(detection_group("bus"), string("vehicle"));
    RTF_ASSERT_EQUAL(detection_group("cat"), string("animal"));
    RTF_ASSERT_EQUAL(detection_group("umbrella"), string("umbrella"));
    RTF_ASSERT_EQUAL(detection_group("person"), string("person"));
    // The vehicles a home camera sees, under either name the detector gives a motorcycle.
    for(auto v : {"car", "truck", "bus", "bicycle", "motorcycle", "motorbike"})
        RTF_ASSERT_EQUAL(detection_group(v), string("vehicle"));
    // Not a train, an airplane or a boat: each is counted as itself, never as a vehicle.
    for(auto v : {"train", "airplane", "aeroplane", "boat"})
        RTF_ASSERT_EQUAL(detection_group(v), string(v));
    auto trains = count_detections({
        _entry(R"({"analytics": {"detections": [{"class_name": "train"}]}})"),
        _entry(R"({"analytics": {"detections": [{"class_name": "train"}, {"class_name": "boat"}]}})"),
        _entry(R"({"analytics": {"detections": [{"class_name": "motorbike"}]}})"),
    });
    RTF_ASSERT_EQUAL(trains.size(), (size_t)3);
    RTF_ASSERT_EQUAL(trains[0].first, string("train"));
    RTF_ASSERT_EQUAL(trains[0].second, 2);
    for(const auto& t : trains)
        RTF_ASSERT(t.first != "vehicle" || t.second == 1);
}

void test_r_camera_stats::test_covered_time()
{
    auto t0 = system_clock::time_point(hours(24 * 20000));
    vector<r_vss::segment> segs {
        {t0 - minutes(30), t0 + minutes(10)},           // clipped to the window start
        {t0 + minutes(5), t0 + minutes(20)},            // overlaps the first
        {t0 + minutes(40), t0 + minutes(50)},
        {t0 + minutes(55), t0 + minutes(90)},           // clipped to the window end
    };
    auto covered = covered_time(segs, t0, t0 + minutes(60));
    RTF_ASSERT_EQUAL(covered.count(), (long long)((20 + 10 + 5) * 60));
    RTF_ASSERT_EQUAL(covered_time({}, t0, t0 + minutes(60)).count(), 0LL);
}

void test_r_camera_stats::test_health_event_log()
{
    auto t0 = system_clock::time_point(hours(24 * 20000));
    health_event_log log(t0);
    RTF_ASSERT(log.started_at() == t0);
    RTF_ASSERT_EQUAL(log.count_since("a", health_event::stall, t0), (size_t)0);

    log.record("a", health_event::stall, t0 + hours(1));
    log.record("a", health_event::stall, t0 + hours(2));
    log.record("a", health_event::lag_reconnect, t0 + hours(2));
    log.record("b", health_event::stall, t0 + hours(2));
    // Each kind and each camera is counted by itself.
    RTF_ASSERT_EQUAL(log.count_since("a", health_event::stall, t0), (size_t)2);
    RTF_ASSERT_EQUAL(log.count_since("a", health_event::lag_reconnect, t0), (size_t)1);
    RTF_ASSERT_EQUAL(log.count_since("a", health_event::stream_failure, t0), (size_t)0);
    RTF_ASSERT_EQUAL(log.count_since("b", health_event::stall, t0), (size_t)1);
    RTF_ASSERT_EQUAL(log.count_since("a", health_event::stall, t0 + hours(1) + minutes(1)), (size_t)1);

    // Older than a day is dropped when the next one of that kind comes in.
    log.record("a", health_event::stall, t0 + hours(27));
    RTF_ASSERT_EQUAL(log.count_since("a", health_event::stall, t0), (size_t)1);
}

void test_r_camera_stats::test_coverage_of()
{
    auto now = system_clock::time_point(hours(24 * 20000));
    auto start = now - hours(24);

    // Nothing recorded yet: nothing to say.
    auto none = coverage_of({}, r_utils::r_nullable<system_clock::time_point>(), start, now);
    RTF_ASSERT_EQUAL(none.window.count(), 0LL);
    RTF_ASSERT(none.gaps.empty());

    r_utils::r_nullable<system_clock::time_point> first;
    first.set_value(start - hours(100));
    vector<r_vss::segment> segs {
        {start - hours(2), start + hours(1)},                          // clipped to the window start
        {start + hours(1) + seconds(10), start + hours(10)},            // 10 s after the last: not a gap
        {start + hours(9), start + hours(11)},                          // overlaps the last
        {start + hours(12), start + minutes(12 * 60 + 5)},              // after a one hour gap
        {start + hours(20) + minutes(5), now - seconds(5)},             // eight hours on, then up to 5 s short of now
    };
    auto c = coverage_of(segs, first, start, now);
    RTF_ASSERT_EQUAL(c.window.count(), 24LL * 3600);
    // 11 h to the end of the third (less the 10 s between the first two), 5 min, and 3 h 55 min less 5 s at the end.
    RTF_ASSERT_EQUAL(c.recorded.count(), (long long)(15 * 3600 - 15));
    RTF_ASSERT_EQUAL(c.gaps.size(), (size_t)2);
    RTF_ASSERT(c.gaps[0].start == start + hours(11) && c.gaps[0].end == start + hours(12));
    RTF_ASSERT(c.gaps[1].start == start + minutes(12 * 60 + 5) && c.gaps[1].end == start + hours(20) + minutes(5));

    // Recording that began two hours ago: the window is two hours, and the time before it is not a gap.
    first.set_value(now - hours(2));
    vector<r_vss::segment> recent { {now - hours(2), now - minutes(30)}, {now - minutes(20), now} };
    auto r = coverage_of(recent, first, start, now);
    RTF_ASSERT_EQUAL(r.window.count(), 7200LL);
    RTF_ASSERT_EQUAL(r.recorded.count(), (long long)(90 * 60 + 20 * 60));
    RTF_ASSERT_EQUAL(r.gaps.size(), (size_t)1);
    RTF_ASSERT(r.gaps[0].start == now - minutes(30) && r.gaps[0].end == now - minutes(20));

    // A gap of exactly 20 s is one, and one of 19 s is not.
    first.set_value(start);
    vector<r_vss::segment> edge { {start, now - hours(2) - seconds(20)}, {now - hours(2), now - hours(1) - seconds(19)}, {now - hours(1), now} };
    auto e = coverage_of(edge, first, start, now);
    RTF_ASSERT_EQUAL(e.gaps.size(), (size_t)1);
    RTF_ASSERT(e.gaps[0].start == now - hours(2) - seconds(20) && e.gaps[0].end == now - hours(2));

    // Not recording now: the time since the last segment is a gap, too; a recording that started late in the window is one from the start.
    vector<r_vss::segment> stopped { {now - hours(3), now - hours(1)} };
    first.set_value(now - hours(5));
    auto s = coverage_of(stopped, first, start, now);
    RTF_ASSERT_EQUAL(s.gaps.size(), (size_t)2);
    RTF_ASSERT(s.gaps[0].start == now - hours(5) && s.gaps[0].end == now - hours(3));
    RTF_ASSERT(s.gaps[1].start == now - hours(1) && s.gaps[1].end == now);
}

void test_r_camera_stats::test_coverage_keeps_the_longest_gaps()
{
    auto now = system_clock::time_point(hours(24 * 20000));
    auto start = now - hours(24);
    r_utils::r_nullable<system_clock::time_point> first;
    first.set_value(start);

    // 30 segments of a minute each, with a gap before each that grows from 21 s to 50 s.
    vector<r_vss::segment> segs;
    auto at = start;
    for(int n = 0; n < 30; ++n)
    {
        at += seconds(21 + n);
        segs.push_back({at, at + minutes(1)});
        at += minutes(1);
    }
    segs.push_back({at, now});
    auto c = coverage_of(segs, first, start, now);
    RTF_ASSERT_EQUAL(c.gaps.size(), COVERAGE_MAX_GAPS);
    // The 20 longest (the last 20 of them), oldest first.
    RTF_ASSERT_EQUAL((long long)duration_cast<seconds>(c.gaps.front().end - c.gaps.front().start).count(), 31LL);
    RTF_ASSERT_EQUAL((long long)duration_cast<seconds>(c.gaps.back().end - c.gaps.back().start).count(), 50LL);
    for(size_t n = 1; n < c.gaps.size(); ++n)
        RTF_ASSERT(c.gaps[n - 1].start < c.gaps[n].start);
}

void test_r_camera_stats::test_coverage_cache()
{
    std::atomic<int> reads {0};
    std::mutex m;
    vector<string> read_ids;
    coverage_cache cache([&](const r_disco::r_camera& c) {
        ++reads;
        { lock_guard<mutex> g(m); read_ids.push_back(c.id); }
        coverage_24h out;
        out.recorded = seconds(100 + (c.id == "b" ? 1 : 0));
        return out;
    }, seconds(300));

    r_disco::r_camera a, b, off;
    a.id = "a"; a.state = "assigned";
    b.id = "b"; b.state = "assigned";
    off.id = "off"; off.state = "discovered";
    vector<r_disco::r_camera> cams { off, a, b };

    auto t = steady_clock::now();
    RTF_ASSERT(cache.get("a") == nullptr);
    auto t_b = t + seconds(1);

    // One read at a time, for assigned cameras only, each in turn.
    // Only a is listed until it has been read, so b is read (and timed) after it.
    vector<r_disco::r_camera> only_a { off, a };
    cache.poll(only_a, t);
    cache.poll(only_a, t);
    for(int n = 0; n < 500 && !cache.get("a"); ++n)
    {
        std::this_thread::sleep_for(milliseconds(10));
        cache.poll(only_a, t);
    }
    RTF_ASSERT(cache.get("a") != nullptr);
    RTF_ASSERT_EQUAL(cache.get("a")->recorded.count(), 100LL);
    // b a second later, so a is the one read longest ago.
    for(int n = 0; n < 500 && !cache.get("b"); ++n)
    {
        std::this_thread::sleep_for(milliseconds(10));
        cache.poll(cams, t_b);
    }
    RTF_ASSERT(cache.get("b") != nullptr);
    RTF_ASSERT_EQUAL(cache.get("b")->recorded.count(), 101LL);
    RTF_ASSERT(cache.get("off") == nullptr);

    // Read again only once the interval has passed, the one read longest ago first.
    const int before = reads;
    for(int n = 0; n < 20; ++n)
    {
        std::this_thread::sleep_for(milliseconds(10));
        cache.poll(cams, t + seconds(100));
    }
    RTF_ASSERT_EQUAL((int)reads, before);
    // Both are due now; b is listed first, but a was read first.
    vector<r_disco::r_camera> b_first { off, b, a };
    t += seconds(400);
    for(int n = 0; n < 200 && reads == before; ++n)
    {
        std::this_thread::sleep_for(milliseconds(10));
        cache.poll(b_first, t);
    }
    RTF_ASSERT_EQUAL((int)reads, before + 1);
    lock_guard<mutex> g(m);
    RTF_ASSERT_EQUAL(read_ids[2], string("a"));
}

void test_r_camera_stats::test_stall_counter()
{
    stall_counter s;
    RTF_ASSERT_EQUAL(s.fresh("a", 0), 0);
    RTF_ASSERT_EQUAL(s.fresh("a", 2), 2);
    RTF_ASSERT_EQUAL(s.fresh("a", 2), 0);   // looked at again: nothing new
    RTF_ASSERT_EQUAL(s.fresh("a", 3), 1);
    // A new stream's watchdog starts again from 0: its episodes are new, and counted from there.
    RTF_ASSERT_EQUAL(s.fresh("a", 0), 0);
    RTF_ASSERT_EQUAL(s.fresh("a", 1), 1);
    // More than the last look saw is the difference.
    RTF_ASSERT_EQUAL(s.fresh("a", 5), 4);
    RTF_ASSERT_EQUAL(s.fresh("a", 2), 2);
    // Each camera by itself.
    RTF_ASSERT_EQUAL(s.fresh("b", 4), 4);
    RTF_ASSERT_EQUAL(s.fresh("a", 2), 0);
}

void test_r_camera_stats::test_failure_runs()
{
    failure_runs f;
    // A camera that can't be reached fails at every retry: one failure for the run.
    RTF_ASSERT(f.failed("a"));
    RTF_ASSERT(!f.failed("a"));
    RTF_ASSERT(!f.failed("a"));
    // Another camera is its own run.
    RTF_ASSERT(f.failed("b"));
    // Sending video ends the run, so the next failure counts again.
    f.streaming("a");
    RTF_ASSERT(f.failed("a"));
    RTF_ASSERT(!f.failed("b"));
    // Sending video with no failure open is harmless.
    f.streaming("c");
    RTF_ASSERT(f.failed("c"));
}

void test_r_camera_stats::test_camera_storage_files()
{
    const string base = "./camera_stats_test";
    r_disco::r_camera cam;
    cam.id = "cam";
    cam.record_file_path.set_value(base + ".nts");
    cam.motion_detection_file_path.set_value(base + "_motion.mdb");

    _write(base + ".nts", 1000);
    _write(base + ".mdnts", 200);
    _write(base + ".mdnts.db", 30);
    _write(base + "_motion.mdb", 4);
    // Its thumbnail strip and the strip's catalog count too.
    _write(base + ".thumbs", 50000);
    _write(base + ".thumbs.db", 600);
    // No .mdnts.db-wal, _motion.db, .thumbs.db-wal: skipped.

    auto files = camera_storage_files("unused", cam);
    RTF_ASSERT_EQUAL(files.size(), (size_t)6);
    RTF_ASSERT_EQUAL(files[0], base + ".nts");
    uint64_t total = 0;
    for(const auto& f : files)
        total += r_fs::file_size(f);
    RTF_ASSERT_EQUAL(total, (uint64_t)51834);

    for(const auto& f : files)
        r_fs::remove_file(f);

    // A camera with no files configured has none.
    r_disco::r_camera none;
    RTF_ASSERT(camera_storage_files("unused", none).empty());
}

void test_r_camera_stats::test_reconnect_log()
{
    auto t0 = system_clock::time_point(hours(24 * 20000));
    reconnect_log log(t0);
    RTF_ASSERT(log.started_at() == t0);
    RTF_ASSERT_EQUAL(log.count_since("a", t0), (size_t)0);

    log.record("a", t0 + hours(1));
    log.record("a", t0 + hours(10));
    log.record("b", t0 + hours(10));
    RTF_ASSERT_EQUAL(log.count_since("a", t0), (size_t)2);
    RTF_ASSERT_EQUAL(log.count_since("a", t0 + hours(5)), (size_t)1);
    RTF_ASSERT_EQUAL(log.count_since("b", t0), (size_t)1);

    // Older than a day is dropped when the next one comes in.
    log.record("a", t0 + hours(26));
    RTF_ASSERT_EQUAL(log.count_since("a", t0), (size_t)2);
}

void test_r_camera_stats::test_local_day_start()
{
    auto now = system_clock::now();
    auto start = local_day_start(now);
    RTF_ASSERT(start <= now);
    RTF_ASSERT(now - start < hours(25));    // 25: a DST day
    time_t t = system_clock::to_time_t(start);
    tm local = r_utils::r_time_utils::to_local_tm(t);
    RTF_ASSERT_EQUAL(local.tm_hour, 0);
    RTF_ASSERT_EQUAL(local.tm_min, 0);
    RTF_ASSERT_EQUAL(local.tm_sec, 0);
}

void test_r_camera_stats::test_formats()
{
    RTF_ASSERT_EQUAL(format_storage(212ULL * 1000 * 1000 * 1000), string("212 GB"));
    RTF_ASSERT_EQUAL(format_storage(840ULL * 1000 * 1000), string("840 MB"));
    RTF_ASSERT_EQUAL(format_storage(2400ULL * 1000 * 1000 * 1000), string("2.4 TB"));

    RTF_ASSERT_EQUAL(format_ago(seconds(20)), string("just now"));
    RTF_ASSERT_EQUAL(format_ago(minutes(4)), string("4 min ago"));
    RTF_ASSERT_EQUAL(format_ago(hours(3) + minutes(20)), string("3 h ago"));
    RTF_ASSERT_EQUAL(format_ago(hours(50)), string("2 d ago"));

    vector<pair<string, int>> c {{"person", 14}, {"vehicle", 3}, {"animal", 1}, {"umbrella", 1}};
    RTF_ASSERT_EQUAL(format_detections(c), string("14 people \xC2\xB7 3 vehicles \xC2\xB7 1 animal"));
    RTF_ASSERT_EQUAL(format_detections({{"person", 1}}), string("1 person"));
    RTF_ASSERT_EQUAL(format_detections({}), string());
    RTF_ASSERT_EQUAL(format_detection_count("person", 7), string("7 people"));
    RTF_ASSERT_EQUAL(format_detection_count("vehicle", 1), string("1 vehicle"));
    RTF_ASSERT_EQUAL(format_detection_count("animal", 0), string("0 animals"));
    RTF_ASSERT_EQUAL(format_detection_count("skis", 2), string("2 skis"));
}

static r_disco::r_camera _camera(const string& id)
{
    r_disco::r_camera c;
    c.id = id;
    return c;
}

// Polls until a read finishes (or 5 s pass).
static bool _poll_until_done(camera_stats_cache& cache, const r_nullable<r_disco::r_camera>& sel, steady_clock::time_point now)
{
    for(int i = 0; i < 500; ++i)
    {
        if(cache.poll(sel, now))
            return true;
        this_thread::sleep_for(milliseconds(10));
    }
    return false;
}

void test_r_camera_stats::test_stats_cache()
{
    atomic<int> calls {0};
    camera_stats_cache cache([&](const r_disco::r_camera& c) {
        camera_stats s;
        s.motion_events_today = ++calls;
        s.detections_today.push_back({c.id, 1});
        return s;
    }, hours(1));

    auto t0 = steady_clock::now();
    r_nullable<r_disco::r_camera> none;
    RTF_ASSERT(!cache.poll(none, t0));
    RTF_ASSERT_EQUAL(calls.load(), 0);

    r_nullable<r_disco::r_camera> a;
    a.set_value(_camera("a"));
    RTF_ASSERT(cache.get("a") == nullptr);
    RTF_ASSERT(_poll_until_done(cache, a, t0));
    RTF_ASSERT(cache.get("a") != nullptr);
    RTF_ASSERT_EQUAL(cache.get("a")->motion_events_today, 1);
    RTF_ASSERT_EQUAL(cache.get("a")->detections_today[0].first, string("a"));

    // Within the interval: no new read.
    RTF_ASSERT(!cache.poll(a, t0 + minutes(1)));
    this_thread::sleep_for(milliseconds(50));
    RTF_ASSERT(!cache.poll(a, t0 + minutes(1)));
    RTF_ASSERT_EQUAL(calls.load(), 1);

    // After it: read again, keeping the old result until the new one lands.
    cache.poll(a, t0 + hours(2));
    RTF_ASSERT(_poll_until_done(cache, a, t0 + hours(2)));
    RTF_ASSERT_EQUAL(cache.get("a")->motion_events_today, 2);

    // Another camera has its own result.
    r_nullable<r_disco::r_camera> b;
    b.set_value(_camera("b"));
    RTF_ASSERT(_poll_until_done(cache, b, t0 + hours(2)));
    RTF_ASSERT_EQUAL(cache.get("b")->detections_today[0].first, string("b"));
    RTF_ASSERT_EQUAL(cache.get("a")->motion_events_today, 2);
}

void test_r_camera_stats::test_stats_cache_one_at_a_time()
{
    promise<void> release;
    auto released = release.get_future().share();
    atomic<int> calls {0};
    camera_stats_cache cache([&](const r_disco::r_camera&) {
        ++calls;
        released.wait();
        return camera_stats();
    }, seconds(0));

    auto now = steady_clock::now();
    r_nullable<r_disco::r_camera> a, b;
    a.set_value(_camera("a"));
    b.set_value(_camera("b"));

    RTF_ASSERT(!cache.poll(a, now));      // starts a, which blocks
    RTF_ASSERT(!cache.poll(b, now));      // a still running: b waits
    RTF_ASSERT(!cache.poll(a, now));
    this_thread::sleep_for(milliseconds(50));
    RTF_ASSERT_EQUAL(calls.load(), 1);

    release.set_value();
    RTF_ASSERT(_poll_until_done(cache, b, now));
    RTF_ASSERT(cache.get("a") != nullptr);
    RTF_ASSERT(cache.get("b") == nullptr);
}
