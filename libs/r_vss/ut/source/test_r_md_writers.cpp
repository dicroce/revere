#include "test_r_md_writers.h"
#include "r_vss/r_md_writers.h"
#include "r_storage/r_md_storage_file.h"
#include "r_storage/r_md_storage_file_reader.h"
#include "r_db/r_sqlite_conn.h"
#include "r_utils/r_file.h"
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace std;
using namespace r_utils;
using namespace r_db;
using namespace r_storage;
using namespace r_vss;

REGISTER_TEST_FIXTURE(test_r_md_writers);

// The camera's recording; its analytics ring is md_writers_cam.mdnts beside it. 30 blocks, as revere allocates them,
// smaller so the test is quick.
static const string REC = "md_writers_cam.nts";
static const string OTHER_REC = "md_writers_other.nts";
static const size_t N_BLOCKS = 30;

static void _remove(const string& rec)
{
    auto base = rec.substr(0, rec.find_last_of('.'));
    for(auto suffix : {".mdnts", ".mdnts.db", ".mdnts.db-shm", ".mdnts.db-wal"})
        if(r_fs::file_exists(base + suffix))
            r_fs::remove_file(base + suffix);
}

static string _index(const string& rec)
{
    return rec.substr(0, rec.find_last_of('.')) + ".mdnts.db";
}

static int _count(const string& rec, const string& sql)
{
    r_sqlite_conn conn(_index(rec), false);
    auto rows = conn.exec(sql);
    return stoi(rows.front().begin()->second.value());
}

static int _segments(const string& rec) { return _count(rec, "SELECT COUNT(*) AS n FROM segments"); }
static int _blocks_used(const string& rec) { return _count(rec, "SELECT COUNT(DISTINCT block_idx) AS n FROM segment_blocks"); }

// One stream's run: the recording context takes the camera's writer, a handful of events go in, and the context ends
// (a reconnect).
static void _one_run(r_md_writers& writers, const string& rec, int64_t& ts)
{
    auto writer = writers.get("cam", rec);
    for(int i = 0; i < 5; ++i)
        writer->write_metadata("yolox_motion_plugin", R"({"detections":[{"class_name":"person"}]})", ts += 1000);
}

void test_r_md_writers::setup()
{
    _remove(REC);
    _remove(OTHER_REC);
    r_md_storage_file::allocate(REC, 65536, N_BLOCKS);
    r_md_storage_file::allocate(OTHER_REC, 65536, N_BLOCKS);
}

void test_r_md_writers::teardown()
{
    _remove(REC);
    _remove(OTHER_REC);
}

// A camera whose stream restarts N times, with a handful of events each time, uses one block of its ring, not N, and
// keeps every event.
void test_r_md_writers::test_reconnects_share_one_block()
{
    const int N = 10;
    int64_t ts = 1764400000000;
    {
        r_md_writers writers;
        for(int run = 0; run < N; ++run)
            _one_run(writers, REC, ts);
        RTF_ASSERT_EQUAL(writers.size(), (size_t)1);
    }   // revere stopping: the writer closes and its segment is finalized

    RTF_ASSERT_EQUAL(_segments(REC), 1);
    RTF_ASSERT_EQUAL(_blocks_used(REC), 1);

    r_md_storage_file_reader reader(REC);
    RTF_ASSERT_EQUAL(reader.query_all(0, ts + 1).size(), (size_t)(N * 5));
}

// Stopping for anything but a reconnect (removed, changed, suspended for a storage move) lets the writer go: the next
// start is a new segment in a new block, as every reconnect used to be.
void test_r_md_writers::test_a_released_camera_starts_a_new_segment()
{
    const int N = 4;
    int64_t ts = 1764400000000;
    {
        r_md_writers writers;
        for(int run = 0; run < N; ++run)
        {
            _one_run(writers, REC, ts);
            writers.release("cam");
            RTF_ASSERT_EQUAL(writers.size(), (size_t)0);
        }
    }

    RTF_ASSERT_EQUAL(_segments(REC), N);
    RTF_ASSERT_EQUAL(_blocks_used(REC), N);
}

// A camera that now records to another file (its storage moved, or it records from its smaller stream) gets a writer
// for that file; the old one isn't written to again.
void test_r_md_writers::test_a_different_file_gets_its_own_writer()
{
    int64_t ts = 1764400000000;
    {
        r_md_writers writers;
        auto first = writers.get("cam", REC);
        _one_run(writers, REC, ts);
        auto second = writers.get("cam", OTHER_REC);
        RTF_ASSERT(first != second);
        RTF_ASSERT(writers.get("cam", OTHER_REC) == second);
        _one_run(writers, OTHER_REC, ts);
        RTF_ASSERT_EQUAL(writers.size(), (size_t)1);
    }

    RTF_ASSERT_EQUAL(r_md_storage_file_reader(REC).query_all(0, ts + 1).size(), (size_t)5);
    RTF_ASSERT_EQUAL(r_md_storage_file_reader(OTHER_REC).query_all(0, ts + 1).size(), (size_t)5);
}

// A camera forgotten while its stream was down (so never released) loses its writer once it isn't assigned; the ones
// still assigned keep theirs.
void test_r_md_writers::test_a_forgotten_camera_lets_its_writer_go()
{
    r_md_writers writers;
    auto kept = writers.get("kept", REC);
    auto gone = writers.get("gone", OTHER_REC);
    RTF_ASSERT_EQUAL(writers.size(), (size_t)2);
    writers.release_except({"kept"});
    RTF_ASSERT_EQUAL(writers.size(), (size_t)1);
    RTF_ASSERT(writers.get("kept", REC) == kept);
    RTF_ASSERT(writers.get("gone", OTHER_REC) != gone);
}

// A camera removed with its files: they are deleted once the keeper says it isn't recording, which it answers from
// open(). A writer let go of (released, or for a camera no longer assigned) stays open while a recording context still
// being torn down holds it, and only then is closed.
void test_r_md_writers::test_a_released_writer_is_open_until_its_last_holder_lets_go()
{
    r_md_writers writers;
    RTF_ASSERT(!writers.open("cam"));

    auto context = writers.get("cam", REC);
    RTF_ASSERT(writers.open("cam"));
    writers.release("cam");
    RTF_ASSERT_EQUAL(writers.size(), (size_t)0);
    RTF_ASSERT(writers.open("cam"));
    context.reset();
    RTF_ASSERT(!writers.open("cam"));

    // Forgotten while its stream was down: nothing else holds it, so it is closed as soon as it is let go.
    writers.get("cam", REC);
    RTF_ASSERT(writers.open("cam"));
    writers.release_except({});
    RTF_ASSERT(!writers.open("cam"));

    // A move to another file: the old file's writer is open until its context ends.
    auto old_context = writers.get("cam", REC);
    auto new_context = writers.get("cam", OTHER_REC);
    old_context.reset();
    new_context.reset();
    RTF_ASSERT(writers.open("cam"));   // the registry still lends the new one
    writers.release("cam");
    RTF_ASSERT(!writers.open("cam"));
}

// One writer is shared by whoever writes a camera's analytics (its plugins, the detection pass, its own events), and
// by an ending context and the one after it: writes at once from several threads all land.
void test_r_md_writers::test_writes_from_many_threads_are_all_kept()
{
    const int THREADS = 8, EACH = 400;
    {
        r_md_writers writers;
        auto writer = writers.get("cam", REC);
        vector<thread> ths;
        for(int t = 0; t < THREADS; ++t)
            ths.emplace_back([&writer, t]() {
                for(int i = 0; i < EACH; ++i)
                    writer->write_metadata("tag_" + to_string(t % 4), R"({"n":1})", 1764400000000 + (int64_t)t * 100000 + i);
            });
        for(auto& th : ths)
            th.join();
    }

    r_md_storage_file_reader reader(REC);
    RTF_ASSERT_EQUAL(reader.query_all(0, 1764500000000).size(), (size_t)(THREADS * EACH));
}

// The stream keeper's wiring, read from its source (a keeper needs live cameras): every recording context it makes takes
// the camera's writer from the keeper's r_md_writers, and the writer is let go when the camera is suspended (before the
// ack, as the caller may move or delete the .mdnts next), changed or removed, or no longer assigned.
void test_r_md_writers::test_the_keeper_lends_its_writers_and_lets_them_go()
{
    std::ifstream in(std::string(R_VSS_SOURCE_DIR) + "/r_stream_keeper.cpp");
    RTF_ASSERT(in.good());
    std::stringstream ss;
    ss << in.rdbuf();
    auto src = ss.str();

    auto made = src.find("make_shared<r_recording_context>(");
    RTF_ASSERT(made != string::npos);
    RTF_ASSERT(src.find("make_shared<r_recording_context>(", made + 1) == string::npos);
    auto line_end = src.find('\n', made);
    RTF_ASSERT(src.substr(made, line_end - made).find("&_md_writers)") != string::npos);

    auto suspend = src.find("cmd.first.cmd == R_SK_SUSPEND");
    RTF_ASSERT(suspend != string::npos);
    auto released = src.find("_md_writers.release(cmd.first.id)", suspend);
    auto reset = src.find("rc.reset()", suspend);
    RTF_ASSERT(released != string::npos && reset != string::npos && released < reset);

    auto removing = src.find("r_stream_keeper::_remove_recording_contexts(");
    RTF_ASSERT(removing != string::npos);
    RTF_ASSERT(src.find("_md_writers.release(camera.id)", removing) != string::npos);
    RTF_ASSERT(src.find("_md_writers.release_except(assigned_ids)") != string::npos);

    // Removing a camera with its files waits for is_recording() to say false: for one no longer assigned it lets the
    // writer go there and then, and says false only once that writer is closed.
    auto asked = src.find("cmd.first.cmd == R_SK_IS_RECORDING");
    RTF_ASSERT(asked != string::npos);
    auto answered = src.find("cmd.second.set_value(result)", asked);
    auto handler = src.substr(asked, answered - asked);
    RTF_ASSERT(handler.find("_md_writers.release(cmd.first.id)") != string::npos);
    RTF_ASSERT(handler.find("result.is_recording = _md_writers.open(cmd.first.id)") != string::npos);
}
