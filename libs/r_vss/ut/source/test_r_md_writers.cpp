#include "test_r_md_writers.h"
#include "r_vss/r_md_writers.h"
#include "r_vss/r_recording_context.h"
#include "r_vss/r_stream_keeper.h"
#include "r_disco/r_devices.h"
#include "r_disco/r_agent.h"
#include "r_storage/r_storage_file.h"
#include <gst/gst.h>
#include <chrono>
#include <filesystem>
#include "r_storage/r_md_storage_file.h"
#include "r_storage/r_md_storage_file_reader.h"
#include "r_db/r_sqlite_conn.h"
#include "r_utils/r_file.h"
#include "r_utils/r_socket.h"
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
    new_context.reset();
    writers.release("cam");
    RTF_ASSERT(writers.open("cam"));   // the old file's context still holds its writer
    old_context.reset();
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
// the camera's writer from the keeper's r_md_writers, and the writer is let go when the camera is suspended (before its
// context goes, which suspend() waits for: the caller may move or delete the .mdnts next), changed or removed, or no longer assigned.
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
    auto torn_down = src.find("_tear_down(std::move(rc))", suspend);
    RTF_ASSERT(released != string::npos && torn_down != string::npos && released < torn_down);
    auto resume = src.find("cmd.first.cmd == R_SK_RESUME");
    RTF_ASSERT(resume != string::npos && torn_down < resume);
    auto suspending = src.find("void r_stream_keeper::suspend(");
    RTF_ASSERT(suspending != string::npos);
    auto waited = src.find("_teardowns.wait_gone(camera_id", suspending);
    RTF_ASSERT(waited != string::npos && waited < src.find("void r_stream_keeper::resume("));

    auto removing = src.find("r_stream_keeper::_remove_recording_contexts(");
    RTF_ASSERT(removing != string::npos);
    RTF_ASSERT(src.find("_md_writers.release(camera.id)", removing) != string::npos);
    RTF_ASSERT(src.find("_md_writers.release_except(assigned_ids)") != string::npos);

    // is_recording() is answered by recording_now() (driven below, in
    // test_removing_a_camera_whose_stream_is_down_closes_its_writer_first).
    auto asked = src.find("cmd.first.cmd == R_SK_IS_RECORDING");
    RTF_ASSERT(asked != string::npos);
    auto answered = src.find("cmd.second.set_value(result)", asked);
    RTF_ASSERT(src.substr(asked, answered - asked).find("recording_now(cmd.first.id)") != string::npos);
}

// A real stream keeper (never started: no ports, no plugins, no threads) and real recording contexts, in a directory of
// their own. The camera's address answers nothing, so its stream never comes up: what is exercised is the contexts'
// analytics writer, written through as the keeper's metadata writes are.
static const string KEEPER_TOP = "md_writers_keeper";
static const string CAM_ID = "cam-md-writers";

namespace
{
struct keeper_rig
{
    r_disco::r_devices devices;
    r_disco::r_agent agent;
    unique_ptr<r_stream_keeper> sk;
    r_disco::r_camera camera;
    string rec;

    keeper_rig() :
        devices((std::filesystem::remove_all(KEEPER_TOP), std::filesystem::create_directories(KEEPER_TOP), KEEPER_TOP)),
        agent(KEEPER_TOP)
    {
        gst_init(nullptr, nullptr);
        devices.start();
        rec = KEEPER_TOP + PATH_SLASH + "video" + PATH_SLASH + "cam.nts";
        std::filesystem::create_directories(KEEPER_TOP + PATH_SLASH + "video");
        r_storage_file::allocate(rec, 65536, 10);
        r_md_storage_file::allocate(rec, 65536, N_BLOCKS);

        camera.id = CAM_ID;
        camera.state = "assigned";
        camera.rtsp_url.set_value("rtsp://127.0.0.1:1/none");
        camera.record_file_path.set_value(rec);
        camera.do_motion_detection.set_value(true);
        devices.save_camera(camera);

        sk = make_unique<r_stream_keeper>(devices, agent, KEEPER_TOP, RTF_NEXT_PORT());   // never bound: the keeper isn't started
    }

    ~keeper_rig()
    {
        ws.reset();   // it refers to the keeper
        sk.reset();
        devices.stop();
        std::filesystem::remove_all(KEEPER_TOP);
    }

    // What _add_recording_contexts makes for the camera.
    shared_ptr<r_recording_context> context()
    {
        return make_shared<r_recording_context>(sk.get(), camera, KEEPER_TOP, sk_ws(), 0, "TCP", &sk->md_writers());
    }

    r_ws& sk_ws()
    {
        if(!ws)
            ws = make_unique<r_ws>(KEEPER_TOP, devices, agent, *sk);
        return *ws;
    }

    unique_ptr<r_ws> ws;
};

// The context ends as a reconnect ends it: stopped and destroyed, its writer kept by the keeper.
void _end(shared_ptr<r_recording_context>& rc)
{
    rc->stop();
    rc.reset();
}
}

// The camera's settings were saved (r_stream_keeper::settings_saved): its recording is taken out, closed on another thread,
// and counts as recording until it is. Not a fault, and nothing at all when what changed doesn't concern the recording.
void test_r_md_writers::test_saved_settings_start_the_recording_again()
{
    keeper_rig rig;
    std::map<string, shared_ptr<r_recording_context>> streams;
    streams[CAM_ID] = rig.context();
    auto saved = [&]() { return rig.devices.get_camera_by_id(CAM_ID).value(); };
    rig.sk->starting_from(saved());

    // Saved as it was, and with other hours to keep: it records on.
    RTF_ASSERT(!rig.sk->settings_saved(streams, CAM_ID));
    auto c = saved();
    c.min_continuous_recording_hours.set_value(72);
    rig.devices.save_camera(c);
    RTF_ASSERT(!rig.sk->settings_saved(streams, CAM_ID));
    RTF_ASSERT_EQUAL(streams.size(), (size_t)1);
    RTF_ASSERT(!rig.sk->recording_now(CAM_ID));   // (these streams aren't the keeper's own)

    // Motion detection off. Something still looks at the old recording: it stays open, and the camera counts as recording.
    auto looking = streams[CAM_ID];
    c.do_motion_detection.set_value(false);
    rig.devices.save_camera(c);
    RTF_ASSERT(rig.sk->settings_saved(streams, CAM_ID));
    RTF_ASSERT(streams.empty());
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    RTF_ASSERT(rig.sk->recording_now(CAM_ID));
    std::weak_ptr<r_recording_context> old = looking;
    looking.reset();

    // Saved again before it's back: there's nothing to stop, and nothing goes wrong.
    c.do_motion_detection.set_value(true);
    rig.devices.save_camera(c);
    RTF_ASSERT(!rig.sk->settings_saved(streams, CAM_ID));

    for(int i = 0; i < 1000 && rig.sk->recording_now(CAM_ID); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    RTF_ASSERT(!rig.sk->recording_now(CAM_ID));
    RTF_ASSERT(old.expired());

    for(auto kind : {health_event::stream_failure, health_event::lag_reconnect, health_event::stall})
        RTF_ASSERT_EQUAL(rig.sk->health_events().count_since(CAM_ID, kind, std::chrono::system_clock::time_point()), (size_t)0);
}

// A camera's stream reconnecting: the context after it writes on in the same segment and block.
void test_r_md_writers::test_two_recording_contexts_in_a_row_share_one_segment()
{
    int64_t ts = 1764400000000;
    {
        keeper_rig rig;
        for(int run = 0; run < 3; ++run)
        {
            auto rc = rig.context();
            for(int i = 0; i < 5; ++i)
                rc->write_metadata("yolox_motion_plugin", R"({"n":1})", ts += 1000);
            _end(rc);
        }
        rig.ws.reset();
        rig.sk.reset();   // the keeper going: its writers close, the segment is finalized

        RTF_ASSERT_EQUAL(_segments(rig.rec), 1);
        RTF_ASSERT_EQUAL(_blocks_used(rig.rec), 1);
        RTF_ASSERT_EQUAL(r_md_storage_file_reader(rig.rec).query_all(0, ts + 1).size(), (size_t)15);
    }
}

// Removing a camera with its files: unassigned, then is_recording() (recording_now()) asked until it says false, then
// the files deleted. Its stream is down, so the keeper has no context for it, only its writer.
void test_r_md_writers::test_removing_a_camera_whose_stream_is_down_closes_its_writer_first()
{
    keeper_rig rig;
    auto rc = rig.context();
    rc->write_metadata("yolox_motion_plugin", R"({"n":1})", 1764400000000);
    auto held = rc;            // a context still being torn down holds the writer a while
    _end(rc);

    // Still assigned with its stream down: not recording, and its writer is kept for the reconnect.
    RTF_ASSERT(!rig.sk->recording_now(CAM_ID));
    RTF_ASSERT(rig.sk->md_writers().open(CAM_ID));

    rig.devices.unassign_camera(rig.camera);

    // Unassigned: let go of, but still open in the context being torn down, so still recording.
    RTF_ASSERT(rig.sk->recording_now(CAM_ID));
    held->stop();
    held.reset();

    // Now closed: not recording, and its files may go.
    RTF_ASSERT(!rig.sk->recording_now(CAM_ID));
    RTF_ASSERT(!rig.sk->md_writers().open(CAM_ID));
    _remove(rig.rec);

    // Nothing writes them again: no index comes back once the keeper is gone.
    rig.ws.reset();
    rig.sk.reset();
    RTF_ASSERT(!r_fs::file_exists(_index(rig.rec)));
}

// The restart this is for: the keeper's pass finds the camera's stream dead and takes it out to start again
// (reap_reconnects). The camera's writer stays, and the next context writes on in the same segment and block.
void test_r_md_writers::test_a_dead_stream_reconnect_keeps_the_writer()
{
    int64_t ts = 1764400000000;
    keeper_rig rig;
    for(int run = 0; run < 3; ++run)
    {
        std::map<std::string, shared_ptr<r_recording_context>> streams;
        streams[CAM_ID] = rig.context();
        for(int i = 0; i < 5; ++i)
            streams[CAM_ID]->write_metadata("yolox_motion_plugin", R"({"n":1})", ts += 1000);

        streams[CAM_ID]->drop();   // dead: the pass reaps it
        vector<shared_ptr<r_recording_context>> doomed;
        vector<string> give_up;
        rig.sk->reap_reconnects(streams, 0, doomed, give_up);
        RTF_ASSERT(streams.empty());
        RTF_ASSERT_EQUAL(doomed.size(), (size_t)1);
        RTF_ASSERT(rig.sk->md_writers().open(CAM_ID));
        for(auto& rc : doomed)
            _end(rc);
    }
    rig.ws.reset();
    rig.sk.reset();

    RTF_ASSERT_EQUAL(_segments(rig.rec), 1);
    RTF_ASSERT_EQUAL(_blocks_used(rig.rec), 1);
    RTF_ASSERT_EQUAL(r_md_storage_file_reader(rig.rec).query_all(0, ts + 1).size(), (size_t)15);
}

// The other reconnect, and the commoner one on a camera that falls behind: the pass finds the stream too far behind live
// (told so here, rather than made to lag) and takes it out to start again. The writer stays, and the next context writes
// on in the same segment and block.
void test_r_md_writers::test_a_lag_reconnect_keeps_the_writer()
{
    int64_t ts = 1764400000000;
    keeper_rig rig;
    // A camera that takes the connection and never answers: its stream stays up (not dead) for the length of the test,
    // as one that has fallen behind does.
    const int port = RTF_NEXT_PORT();
    r_socket silent;
    silent.bind(port, "127.0.0.1");
    silent.listen();
    rig.camera.rtsp_url.set_value("rtsp://127.0.0.1:" + to_string(port) + "/main");
    int asked = 0;
    auto lagging = [&asked](const string& id, const r_recording_context&) { ++asked; return id == CAM_ID; };
    for(int run = 0; run < 3; ++run)
    {
        std::map<std::string, shared_ptr<r_recording_context>> streams;
        streams[CAM_ID] = rig.context();
        for(int i = 0; i < 5; ++i)
            streams[CAM_ID]->write_metadata("yolox_motion_plugin", R"({"n":1})", ts += 1000);

        RTF_ASSERT(!streams[CAM_ID]->dead());   // not the dead-stream branch
        vector<shared_ptr<r_recording_context>> doomed;
        vector<string> give_up;
        rig.sk->reap_reconnects(streams, 0, doomed, give_up, lagging);
        RTF_ASSERT(streams.empty());
        RTF_ASSERT_EQUAL(doomed.size(), (size_t)1);
        RTF_ASSERT(rig.sk->md_writers().open(CAM_ID));
        for(auto& rc : doomed)
            _end(rc);
    }
    RTF_ASSERT_EQUAL(asked, 3);
    rig.ws.reset();
    rig.sk.reset();

    RTF_ASSERT_EQUAL(_segments(rig.rec), 1);
    RTF_ASSERT_EQUAL(_blocks_used(rig.rec), 1);
    RTF_ASSERT_EQUAL(r_md_storage_file_reader(rig.rec).query_all(0, ts + 1).size(), (size_t)15);
}

// A recording's analytics written by two openings (a recorder restarted) are two segments. A read reaching from the
// older into the newer has both: nanots alone read the newer one's first block first, came to an entry past the end,
// and stopped, missing every entry of the older one in the span.
void test_r_md_writers::test_a_read_across_two_openings_has_both()
{
    const string rec = "md_across.nts";
    _remove(rec);
    const int64_t t0 = 1790000000000LL;
    const string pad(1000, 'x');
    r_md_storage_file::allocate(rec, 64 * 1024, 40);
    {
        r_md_storage_file md(rec);
        for(int i = 0; i < 300; ++i)   // several blocks
            md.write_metadata("analytics", "{\"i\":" + to_string(i) + ",\"pad\":\"" + pad + "\"}", t0 + i * 1000);
    }
    {
        r_md_storage_file md(rec);
        for(int i = 0; i < 5; ++i)
            md.write_metadata("analytics", "{\"j\":" + to_string(i) + "}", t0 + 300500 + i * 1000);
    }
    RTF_ASSERT(_segments(rec) >= 2);
    auto across = r_md_storage_file_reader(rec).query_stream("analytics", t0 + 250000, t0 + 301000);
    RTF_ASSERT_EQUAL(across.size(), (size_t)51);
    RTF_ASSERT_EQUAL(across.front().timestamp_ms, t0 + 250000);
    RTF_ASSERT_EQUAL(across.back().timestamp_ms, t0 + 300500);
    _remove(rec);
}
