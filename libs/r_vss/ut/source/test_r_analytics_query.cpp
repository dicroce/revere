#include "test_r_analytics_query.h"
#include "r_vss/r_query.h"
#include "r_disco/r_devices.h"
#include "r_disco/r_camera.h"
#include "r_storage/r_md_storage_file.h"
#include "r_storage/r_md_storage_file_reader.h"
#include "r_utils/r_time_utils.h"
#include "r_utils/r_file.h"
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using namespace r_vss;
using namespace r_storage;
using namespace r_utils;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_analytics_query);

// The camera's recording; its analytics are analytics_query_cam.mdnts beside it.
static const char* const TOP = "analytics_query_top";
static const string REC = "./analytics_query_cam.nts";
static const string MD = "./analytics_query_cam.mdnts";

static const int64_t MIN = 60 * 1000;
// The window starts at T: 13:00:00 UTC on 6 Dec 2026.
static const int64_t T = 1796562000000;

static void _remove()
{
    std::filesystem::remove_all(TOP);
    for(auto suffix : {".mdnts", ".mdnts.db", ".mdnts.db-shm", ".mdnts.db-wal"})
        std::filesystem::remove(string("./analytics_query_cam") + suffix);
}

void test_r_analytics_query::setup()
{
    _remove();
    r_md_storage_file::allocate(REC, 65536, 30);
}

void test_r_analytics_query::teardown()
{
    _remove();
}

static string _iso(int64_t ms)
{
    return r_time_utils::tp_to_iso_8601(r_time_utils::epoch_millis_to_tp(ms), true);
}

// An event as the detector stores it: from start to end, under the time of its first detection.
static string _event(int64_t start_ms, int64_t end_ms)
{
    return R"({"analytics": {"motion_start_time": ")" + _iso(start_ms) + R"(", "motion_end_time": ")" + _iso(end_ms) +
           R"(", "detections": [{"class_name": "person"}], "total_detections": 1}})";
}

struct stored { string tag; int64_t at_ms; string json; };

// Written in the order given (a stream's entries oldest first, as a recorder writes them), then closed.
static void _store(const vector<stored>& entries)
{
    r_md_storage_file file(REC);
    for(auto& e : entries)
        file.write_metadata(e.tag, e.json, e.at_ms);
}

static const string YOLO = "yolox_motion_plugin";

void test_r_analytics_query::test_an_event_that_began_before_the_window_is_found_while_it_goes_on()
{
    // A person in frame from 12:15 to 13:27, stored as one event. Scrolled to 12:53, 13:07 and 13:14 a timeline asks
    // for windows that start there: the event is still going at each, though it was stored at 12:15.
    const int64_t began = T - 45 * MIN, ended = T + 27 * MIN;
    _store({{YOLO, began - 10 * MIN, _event(began - 10 * MIN, began - 8 * MIN)}, {YOLO, began, _event(began, ended)}});

    for(int64_t start : {T - 7 * MIN, T + 7 * MIN, T + 14 * MIN})
    {
        auto going = analytics_still_going(MD, start);
        RTF_ASSERT_EQUAL((int)going.size(), 1);
        RTF_ASSERT(going[0].timestamp_ms == began);
        RTF_ASSERT(going[0].json_data == _event(began, ended));
        RTF_ASSERT(going[0].stream_tag == YOLO);
    }

    // Past its first hour it is not looked for (ANALYTICS_REACH_BACK_MS): 13:16 is 61 minutes after it began.
    RTF_ASSERT(analytics_still_going(MD, T + 16 * MIN).empty());

    // The window's own read, by when entries were stored, has never had it.
    r_md_storage_file_reader reader(MD);
    RTF_ASSERT(reader.query_all(T + 7 * MIN, T + 27 * MIN).empty());
}

void test_r_analytics_query::test_an_event_that_ended_by_the_window_is_not()
{
    _store({{YOLO, T - 30 * MIN, _event(T - 30 * MIN, T - 25 * MIN)},
            {YOLO, T - 20 * MIN, _event(T - 20 * MIN, T)},           // ends as the window starts
            {YOLO, T - 10 * MIN, _event(T - 10 * MIN, T + 1)}});     // a millisecond into it
    auto going = analytics_still_going(MD, T);
    RTF_ASSERT_EQUAL((int)going.size(), 1);
    RTF_ASSERT(going[0].timestamp_ms == T - 10 * MIN);
}

void test_r_analytics_query::test_an_entry_stored_at_the_window_start_is_the_windows_own()
{
    _store({{YOLO, T - 1, _event(T - 1, T + 5 * MIN)}, {YOLO, T, _event(T, T + 5 * MIN)}});
    auto going = analytics_still_going(MD, T);
    RTF_ASSERT_EQUAL((int)going.size(), 1);
    RTF_ASSERT(going[0].timestamp_ms == T - 1);

    r_md_storage_file_reader reader(MD);
    auto own = reader.query_all(T, T + 20 * MIN);
    RTF_ASSERT_EQUAL((int)own.size(), 1);
    RTF_ASSERT(own[0].timestamp_ms == T);
}

void test_r_analytics_query::test_no_further_back_than_an_hour()
{
    RTF_ASSERT(ANALYTICS_REACH_BACK_MS == 60 * MIN);
    _store({{YOLO, T - ANALYTICS_REACH_BACK_MS - 1, _event(T - ANALYTICS_REACH_BACK_MS - 1, T + 5 * MIN)},
            {YOLO, T - ANALYTICS_REACH_BACK_MS, _event(T - ANALYTICS_REACH_BACK_MS, T + 5 * MIN)}});
    auto going = analytics_still_going(MD, T);
    RTF_ASSERT_EQUAL((int)going.size(), 1);
    RTF_ASSERT(going[0].timestamp_ms == T - ANALYTICS_REACH_BACK_MS);
}

void test_r_analytics_query::test_an_entry_without_an_end_is_passed_over()
{
    _store({{"doorbell_rings", T - 9 * MIN, R"({"ring": {"pressed_at": "2026-12-06T12:51:00.000Z"}})"},
            {YOLO, T - 8 * MIN, R"({"analytics": {"motion_start_time": ")" + _iso(T - 8 * MIN) + R"("}})"},
            {YOLO, T - 7 * MIN, R"({"analytics": {"motion_end_time": "soon"}})"},
            {YOLO, T - 6 * MIN, "not json"},
            {YOLO, T - 5 * MIN, _event(T - 5 * MIN, T + 5 * MIN)}});
    auto going = analytics_still_going(MD, T);
    RTF_ASSERT_EQUAL((int)going.size(), 1);
    RTF_ASSERT(going[0].timestamp_ms == T - 5 * MIN);
}

void test_r_analytics_query::test_one_stream_when_asked()
{
    _store({{YOLO, T - 5 * MIN, _event(T - 5 * MIN, T + 5 * MIN)},
            {"camera_events", T - 4 * MIN, _event(T - 4 * MIN, T + 2 * MIN)},
            {"camera_events", T, _event(T, T + 3 * MIN)}});              // the window's own, asked by stream or not
    RTF_ASSERT_EQUAL((int)analytics_still_going(MD, T).size(), 2);

    r_nullable<string> tag;
    tag.set_value(string("camera_events"));
    auto going = analytics_still_going(MD, T, tag);
    RTF_ASSERT_EQUAL((int)going.size(), 1);
    RTF_ASSERT(going[0].stream_tag == "camera_events");
    RTF_ASSERT(going[0].timestamp_ms == T - 4 * MIN);

    tag.set_value(string("no_such_stream"));
    RTF_ASSERT(analytics_still_going(MD, T, tag).empty());
}

void test_r_analytics_query::test_no_file_is_no_events()
{
    RTF_ASSERT(analytics_still_going("./analytics_query_none.mdnts", T).empty());
}

void test_r_analytics_query::test_entry_end()
{
    RTF_ASSERT(analytics_entry_end_ms(_event(T, T + 90 * 1000)) == T + 90 * 1000);
    RTF_ASSERT(analytics_entry_end_ms(R"({"analytics": {"motion_end_time": "2026-12-06T13:00:00.000Z"}})") == T);
    for(auto unread : {R"({"analytics": {"motion_start_time": "2026-12-06T13:00:00.000Z"}})", R"({"analytics": {"motion_end_time": ""}})",
                       R"({"analytics": {"motion_end_time": 5}})", R"({"analytics": "x"})", R"({"motion_end_time": "2026-12-06T13:00:00.000Z"})",
                       R"({"analytics": {"motion_end_time": "soon"}})", "[1, 2]", "not json", ""})
        RTF_ASSERT(analytics_entry_end_ms(unread) == INT64_MIN);
}

void test_r_analytics_query::test_the_cameras_answer_has_them_before_the_windows_own()
{
    _store({{YOLO, T - 45 * MIN, _event(T - 45 * MIN, T + 27 * MIN)},      // still going at T
            {YOLO, T - 20 * MIN, _event(T - 20 * MIN, T - 18 * MIN)},      // over before it
            {YOLO, T + 3 * MIN, _event(T + 3 * MIN, T + 4 * MIN)},         // the window's own
            {YOLO, T + 30 * MIN, _event(T + 30 * MIN, T + 31 * MIN)}});    // after it

    r_fs::mkdir(TOP);
    r_disco::r_devices devices(TOP);
    devices.start();
    r_disco::r_camera cam;
    cam.id = "cam-analytics";
    cam.state = "assigned";
    cam.record_file_path.set_value(REC);
    devices.save_camera(cam);

    const auto at = [](int64_t ms) { return r_time_utils::epoch_millis_to_tp(ms); };

    auto reaching = query_get_analytics_reaching(TOP, devices, "cam-analytics", at(T), at(T + 20 * MIN));
    RTF_ASSERT_EQUAL((int)reaching.size(), 2);
    RTF_ASSERT(reaching[0].timestamp_ms == T - 45 * MIN);
    RTF_ASSERT(reaching[1].timestamp_ms == T + 3 * MIN);

    // The plain read is as it was: by when entries were stored.
    auto plain = query_get_analytics(TOP, devices, "cam-analytics", at(T), at(T + 20 * MIN));
    RTF_ASSERT_EQUAL((int)plain.size(), 1);
    RTF_ASSERT(plain[0].timestamp_ms == T + 3 * MIN);

    // A window the long event began in has it once.
    auto from_its_start = query_get_analytics_reaching(TOP, devices, "cam-analytics", at(T - 50 * MIN), at(T - 30 * MIN));
    RTF_ASSERT_EQUAL((int)from_its_start.size(), 1);
    RTF_ASSERT(from_its_start[0].timestamp_ms == T - 45 * MIN);

    RTF_ASSERT_THROWS(query_get_analytics_reaching(TOP, devices, "no-such-camera", at(T), at(T + 20 * MIN)), r_not_found_exception);

    devices.stop();
}
