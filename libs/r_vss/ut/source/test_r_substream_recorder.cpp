#include "test_r_substream_recorder.h"
#include "r_vss/r_lag_watchdog.h"
#include "r_vss/r_substream_recorder.h"
#include "r_vss/r_frame_feeds.h"
#include "r_vss/r_live_restream_host.h"
#include "r_vss/r_recording_context.h"
#include "r_vss/r_rtsp_auth.h"
#include "r_pipeline/r_stream_probe.h"
#include <gst/rtsp-server/rtsp-server.h>
#include <thread>
#include "r_vss/r_query.h"
#include "r_fakey/r_fake_camera.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_vss/r_query.h"
#include "r_disco/r_devices.h"
#include "r_utils/r_blob_tree.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_file.h"
#include "r_utils/r_string_utils.h"
#include <chrono>
#include <functional>
#include <memory>
#include <thread>

using namespace std;
using namespace std::chrono;
using namespace r_vss;
using namespace r_pipeline;
using namespace r_disco;
using namespace r_utils;

REGISTER_TEST_FIXTURE(test_r_substream_recorder);

static const string RING_DIR = "substream_ut";

static void _remove_dir()
{
    vector<string> files = {"front_sub.nts", "none_sub.nts"};
    for(auto f : {"cameras.db", "cameras.db-wal", "cameras.db-shm"})
        files.push_back("db" + PATH_SLASH + f);
    for(auto& f : files)
    {
        auto p = RING_DIR + PATH_SLASH + f;
        if(r_fs::file_exists(p))
            r_fs::remove_file(p);
    }
}

void test_r_substream_recorder::setup()
{
    if(!r_fs::file_exists(RING_DIR))
        r_fs::mkdir(RING_DIR);
    _remove_dir();
}

void test_r_substream_recorder::teardown()
{
    _remove_dir();
}

void test_r_substream_recorder::test_ring_path()
{
    RTF_ASSERT(substream_ring_path("/video/front_door.nts") == "/video/front_door_sub.nts");
    RTF_ASSERT(substream_ring_path("C:\\video\\front.door.nts") == "C:\\video\\front.door_sub.nts");
    // No extension, and a dot only in a directory name.
    RTF_ASSERT(substream_ring_path("/video/front") == "/video/front_sub");
    RTF_ASSERT(substream_ring_path("/vid.eo/front") == "/vid.eo/front_sub");
}

void test_r_substream_recorder::test_next_step()
{
    // wanted, main_receiving, running, running_dead, backoff_over
    RTF_ASSERT(substream_next_step(true, true, false, false, true) == substream_step::start);
    RTF_ASSERT(substream_next_step(true, true, false, false, false) == substream_step::none);   // backoff
    RTF_ASSERT(substream_next_step(true, false, false, false, true) == substream_step::none);   // main first
    RTF_ASSERT(substream_next_step(false, true, false, false, true) == substream_step::none);   // not chosen
    RTF_ASSERT(substream_next_step(true, true, true, false, true) == substream_step::none);    // running fine
    RTF_ASSERT(substream_next_step(true, true, true, true, false) == substream_step::stop);    // dead
    RTF_ASSERT(substream_next_step(false, true, true, false, true) == substream_step::stop);   // turned off
    RTF_ASSERT(substream_next_step(true, false, true, false, true) == substream_step::stop);   // main stopped receiving
}

// A live H.264 substream on loopback: 320x240 at 15 fps, a keyframe every 15 frames. Null without x264enc.
static shared_ptr<r_fakey::r_fake_camera> _substream_camera()
{
    // Nothing has started GStreamer yet in this process; without it the factory is never found and the test skips.
    gst_init(nullptr, nullptr);
    auto x264 = gst_element_factory_find("x264enc");
    if(!x264)
        return nullptr;
    gst_object_unref(x264);
    auto fc = make_shared<r_fakey::r_fake_camera>(
        "/sub",
        "( videotestsrc is-live=true pattern=ball ! video/x-raw,width=320,height=240,framerate=15/1 ! "
        "x264enc key-int-max=15 bframes=0 speed-preset=ultrafast ! video/x-h264,profile=constrained-baseline ! "
        "rtph264pay name=pay0 pt=96 config-interval=-1 )",
        0);
    thread([fc]() { fc->start(); }).detach();
    return fc;
}

static r_camera _camera(const string& url)
{
    r_camera c;
    c.id = "cam-sub";
    c.friendly_name = string("Front");
    c.sub_mode = string("on");
    c.sub_status = string("ok");
    c.sub_rtsp_url = url;
    return c;
}

void test_r_substream_recorder::test_records_into_its_ring()
{
    auto fc = _substream_camera();
    if(!fc)
        return;
    while(fc->bound_port() < 0)
        this_thread::sleep_for(milliseconds(10));

    auto ring = RING_DIR + PATH_SLASH + "front_sub.nts";
    ensure_substream_ring(ring);
    RTF_ASSERT(r_fs::file_exists(ring));
    {
        r_substream_recorder rec(_camera(r_string_utils::format("rtsp://127.0.0.1:%d/sub", fc->bound_port())), ring, "tcp");
        RTF_ASSERT(!rec.fresh());   // nothing yet
        auto deadline = steady_clock::now() + seconds(15);
        while(rec.frames_written() < 20 && steady_clock::now() < deadline)
            this_thread::sleep_for(milliseconds(100));
        RTF_ASSERT(rec.answered());
        RTF_ASSERT(rec.frames_written() >= 20);
        RTF_ASSERT(rec.fresh());
        RTF_ASSERT(!rec.dead());
    }
    fc->quit();

    // An existing ring is kept as it is.
    ensure_substream_ring(ring);
    {
        r_storage::r_storage_file_reader reader(ring);
        RTF_ASSERT(!reader.query_segments().empty());
    }

    // /video?stream=sub reads it: the camera records to front.nts, so its ring is front_sub.nts.
    r_devices devices(RING_DIR);
    devices.start();
    r_stream_config sc;
    sc.id = "cam-sub";
    sc.ipv4 = "127.0.0.1";
    sc.rtsp_url = "rtsp://127.0.0.1/main";
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    auto cam = devices.get_camera_by_id("cam-sub").value();
    cam.record_file_path = RING_DIR + PATH_SLASH + "front.nts";
    devices.save_camera(cam);

    auto now = system_clock::now();
    auto video = query_get_video(RING_DIR, devices, "cam-sub", now - minutes(5), now, true);
    uint32_t version = 0;
    auto bt = r_blob_tree::deserialize(video.data(), video.size(), version);
    RTF_ASSERT(bt["frames"].size() >= 15);
    RTF_ASSERT(bt["video_codec_name"].get_string() == "h264");

    // A camera with no ring: not found (a 404), not some other error.
    cam.record_file_path = RING_DIR + PATH_SLASH + "back.nts";
    devices.save_camera(cam);
    bool not_found = false;
    try
    {
        query_get_video(RING_DIR, devices, "cam-sub", now - minutes(5), now, true);
    }
    catch(const r_not_found_exception&)
    {
        not_found = true;
    }
    RTF_ASSERT(not_found);
    devices.stop();
}

void test_r_substream_recorder::test_no_camera()
{
    // Nothing listens on port 1: the camera never answers, nothing is written, and it isn't fresh.
    auto ring = RING_DIR + PATH_SLASH + "none_sub.nts";
    ensure_substream_ring(ring);
    r_substream_recorder rec(_camera("rtsp://127.0.0.1:1/sub"), ring, "tcp");
    this_thread::sleep_for(seconds(2));
    RTF_ASSERT(!rec.answered());
    RTF_ASSERT_EQUAL(rec.frames_written(), 0);
    RTF_ASSERT(!rec.fresh());
    RTF_ASSERT(!rec.dead());   // not until SUBSTREAM_DEAD_MS without video
}

// After the camera's clock jumps back, the ring re-anchors the frames (as main's recording does), and the "sub" frame
// feed, the "now" picture's key frame and motion must carry the time the ring stored them at, not the camera's.
void test_r_substream_recorder::test_frames_go_on_at_the_time_the_ring_stored_them()
{
    gst_init(nullptr, nullptr);
    auto ring = RING_DIR + PATH_SLASH + "none_sub.nts";
    ensure_substream_ring(ring);

    r_frame_feeds feeds;
    auto feed = feeds.subscribe("cam-sub", "sub", r_frame_feeds::VIDEO, 0);
    feeds.substream_fresh("cam-sub", true);
    int64_t key_frame_ts = 0, motion_ts = 0;
    // Nothing listens on port 1: the recorder never gets a frame of its own, only the ones given to it here.
    r_substream_recorder rec(_camera("rtsp://127.0.0.1:1/sub"), ring, "tcp", &feeds, nullptr,
        [&](const r_live_key_frame& kf){ key_frame_ts = kf.ts; },
        [&](const r_gst_buffer&, int64_t ts, const string&, const string&){ motion_ts = ts; });
    rec.set_feeds_motion(true);

    const uint8_t data[64] = {0x65};
    r_gst_buffer buffer(data, sizeof(data));
    const int64_t now_ms = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    const int64_t base = now_ms - 10000;
    const string params = "p";
    for(int i = 0; i < 10; ++i)
        rec.store_video_frame(buffer, i % 5 == 0, base + i * 33, i * 33, "h264", params);
    RTF_ASSERT_EQUAL(key_frame_ts, base + 5 * 33);
    RTF_ASSERT_EQUAL(motion_ts, base + 5 * 33);

    // The camera's clock goes back a day; the key frame after it.
    const int64_t jumped = base - 24LL * 60 * 60 * 1000;
    rec.store_video_frame(buffer, true, jumped, 330, "h264", params);

    RTF_ASSERT(key_frame_ts != jumped);
    RTF_ASSERT(key_frame_ts > base + 5 * 33);                   // later than anything before it
    RTF_ASSERT(now_ms - key_frame_ts < 60000);                  // re-anchored near now
    RTF_ASSERT_EQUAL(motion_ts, key_frame_ts);

    int64_t fed_ts = 0;
    int frames = 0;
    r_feed_frame fr;
    while(feeds.next(feed, 20, fr) == 1)
    {
        fed_ts = fr.ts;
        ++frames;
    }
    RTF_ASSERT_EQUAL(frames, 11);
    RTF_ASSERT_EQUAL(fed_ts, key_frame_ts);
}

// ---- r_substream_governor ----

static r_substream_pass _pass(shared_ptr<const void> ctx, int64_t now_ms)
{
    r_substream_pass in;
    in.wanted = true;
    in.context = ctx;
    in.main_receiving = true;
    in.now_ms = now_ms;
    return in;
}

void test_r_substream_recorder::test_governor_starts_after_main_and_backs_off()
{
    r_substream_governor g;
    auto ctx = make_shared<int>(0);

    auto in = _pass(ctx, 1000);
    in.main_receiving = false;
    RTF_ASSERT(g.pass("a", in).step == substream_step::none);       // main first
    in.main_receiving = true;
    RTF_ASSERT(g.pass("a", in).step == substream_step::start);

    // It died after 25 s having written frames: stopped, and not started again until the backoff is over.
    in = _pass(ctx, 26000);
    in.running = true; in.dead = true; in.frames_written = 300;
    RTF_ASSERT(g.pass("a", in).step == substream_step::stop);
    RTF_ASSERT(g.pass("a", _pass(ctx, 27000)).step == substream_step::none);    // 26 s since the start
    RTF_ASSERT(g.pass("a", _pass(ctx, 31000)).step == substream_step::start);   // 30 s
}

void test_r_substream_recorder::test_governor_counts_a_refusal_at_setup()
{
    r_substream_governor g;
    auto ctx = make_shared<int>(0);

    // Start; it answers DESCRIBE but is refused at SETUP: dead after 20 s with no frame.
    RTF_ASSERT(g.pass("a", _pass(ctx, 0)).step == substream_step::start);
    auto in = _pass(ctx, 21000);
    in.running = true; in.dead = true; in.frames_written = 0;
    auto d = g.pass("a", in);
    RTF_ASSERT(d.step == substream_step::stop);
    RTF_ASSERT(!d.gave_up);                                          // once is not yet

    RTF_ASSERT(g.pass("a", _pass(ctx, 31000)).step == substream_step::start);
    in = _pass(ctx, 52000);
    in.running = true; in.dead = true; in.frames_written = 0;
    d = g.pass("a", in);
    RTF_ASSERT(d.step == substream_step::stop);
    RTF_ASSERT(d.gave_up);                                           // twice in a row

    // A recorder that wrote frames before it died is not a refusal, and clears the count.
    r_substream_governor h;
    RTF_ASSERT(h.pass("b", _pass(ctx, 0)).step == substream_step::start);
    in = _pass(ctx, 21000);
    in.running = true; in.dead = true; in.frames_written = 0;
    RTF_ASSERT(!h.pass("b", in).gave_up);
    RTF_ASSERT(h.pass("b", _pass(ctx, 31000)).step == substream_step::start);
    in = _pass(ctx, 60000);
    in.running = true; in.dead = true; in.frames_written = 500;      // it worked for a while
    RTF_ASSERT(!h.pass("b", in).gave_up);
    RTF_ASSERT(h.pass("b", _pass(ctx, 91000)).step == substream_step::start);
    in = _pass(ctx, 112000);
    in.running = true; in.dead = true; in.frames_written = 0;
    RTF_ASSERT(!h.pass("b", in).gave_up);                            // only the first of a new run
}

// The saved give-up never reaches the recording context's copy of the camera, which still says wanted: the governor
// holds the camera off for as long as that context lives, and not past it.
void test_r_substream_recorder::test_governor_holds_a_given_up_camera_until_its_context_changes()
{
    r_substream_governor g;
    auto ctx = make_shared<int>(0);

    RTF_ASSERT(g.pass("a", _pass(ctx, 0)).step == substream_step::start);
    auto in = _pass(ctx, 21000);
    in.running = true; in.dead = true;
    g.pass("a", in);
    RTF_ASSERT(g.pass("a", _pass(ctx, 31000)).step == substream_step::start);
    in = _pass(ctx, 52000);
    in.running = true; in.dead = true;
    RTF_ASSERT(g.pass("a", in).gave_up);

    // Passes later, the copy still says wanted: nothing starts, however long it has been.
    RTF_ASSERT(g.pass("a", _pass(ctx, 60000)).step == substream_step::none);
    RTF_ASSERT(g.pass("a", _pass(ctx, 600000)).step == substream_step::none);

    // The camera's context is replaced (a Save, or main reconnecting): its copy is the saved one. If that says
    // wanted (someone chose a substream again), it starts.
    auto next = make_shared<int>(0);
    RTF_ASSERT(g.pass("a", _pass(next, 700000)).step == substream_step::start);

    // A new context at the old one's address after it is gone is not the old one.
    r_substream_governor h;
    auto old = make_shared<int>(0);
    RTF_ASSERT(h.pass("b", _pass(old, 0)).step == substream_step::start);
    in = _pass(old, 21000);
    in.running = true; in.dead = true;
    h.pass("b", in);
    RTF_ASSERT(h.pass("b", _pass(old, 31000)).step == substream_step::start);
    in = _pass(old, 52000);
    in.running = true; in.dead = true;
    RTF_ASSERT(h.pass("b", in).gave_up);
    in = r_substream_pass();   // drops its hold on the context
    old.reset();
    RTF_ASSERT(h.pass("b", _pass(make_shared<int>(0), 700000)).step == substream_step::start);
}

// A camera that closes its older session when a second opens stops sending main's video as the substream starts.
// The keeper only notices ~20 s later (main has had no video for 20 s), so what counts is when main's last frame came
// against when the recorder started, not when the drop was noticed.
void test_r_substream_recorder::test_governor_counts_main_drops_soon_after_a_start()
{
    r_substream_governor g;
    auto ctx = make_shared<int>(0);

    RTF_ASSERT(!g.main_dropped("a", 5000, 100));                       // nothing started yet
    RTF_ASSERT(g.pass("a", _pass(ctx, 10000)).step == substream_step::start);
    // Noticed at 31 s, main's newest frame 20.5 s old: it came at 10.5 s, half a second after the start.
    RTF_ASSERT(!g.main_dropped("a", 31000, 20500));                    // once
    RTF_ASSERT(g.pass("a", _pass(ctx, 50000)).step == substream_step::start);
    // This time main kept sending until 60.5 s, past the window (50 s + 10 s), with the recorder up: not its doing.
    auto up = _pass(ctx, 61000);
    up.running = true; up.frames_written = 100; up.main_video_age_ms = 500;
    RTF_ASSERT(g.pass("a", up).step == substream_step::none);          // the earlier drop is forgotten
    RTF_ASSERT(!g.main_dropped("a", 90000, 20000));                    // its last frame came at 70 s: not in the window
    RTF_ASSERT(g.pass("a", _pass(ctx, 100000)).step == substream_step::start);
    RTF_ASSERT(!g.main_dropped("a", 121000, 20800));                   // 100.2 s: the first of a new run
    RTF_ASSERT(g.pass("a", _pass(ctx, 140000)).step == substream_step::start);
    RTF_ASSERT(g.main_dropped("a", 161000, 20900));                    // 140.1 s: twice in a row, given up
    RTF_ASSERT(!g.main_dropped("a", 162000, 20500));                   // the count starts again

    // Main's video that stopped before the recorder started (more than the slack) wasn't cut by it; a frame within
    // the slack before it may have been (the camera's frames arrive a little ahead of the start).
    r_substream_governor h;
    RTF_ASSERT(h.pass("b", _pass(ctx, 10000)).step == substream_step::start);
    RTF_ASSERT(!h.main_dropped("b", 31000, 25000));                    // last frame at 6 s: 4 s before the start
    RTF_ASSERT(!h.main_dropped("b", 31000, 25000));                    // and again: still not counted
    RTF_ASSERT(!h.main_dropped("b", 31000, 20500));                    // 10.5 s: counted once
    RTF_ASSERT(h.main_dropped("b", 31000, 22000));                     // 9 s, within the slack before the start: twice

    // An earlier drop stands while the recorder isn't running, even with main back and sending: a camera that kicks
    // main each time the recorder starts is told by the second kick, not the first.
    r_substream_governor m;
    RTF_ASSERT(m.pass("m", _pass(ctx, 10000)).step == substream_step::start);
    RTF_ASSERT(!m.main_dropped("m", 31000, 20500));                    // once
    auto back = _pass(ctx, 35000);
    back.main_video_age_ms = 100;                                      // main has reconnected; backoff still running
    RTF_ASSERT(m.pass("m", back).step == substream_step::none);
    RTF_ASSERT(m.pass("m", _pass(ctx, 50000)).step == substream_step::start);
    // The recorder is up past the window and main has had no video since 50.5 s: that doesn't clear the drop
    // (receiving_video stays true once main has had its first frame, so it can't tell).
    auto stale = _pass(ctx, 65000);
    stale.running = true; stale.frames_written = 100; stale.main_video_age_ms = 14500;
    RTF_ASSERT(m.pass("m", stale).step == substream_step::none);
    RTF_ASSERT(m.main_dropped("m", 71000, 20500));                     // 50.5 s: twice

    // A camera whose recorder never started is not a suspect.
    r_substream_governor k;
    RTF_ASSERT(!k.main_dropped("c", 31000, 20500));
}

void test_r_substream_recorder::test_governor_stops_a_moved_ring()
{
    r_substream_governor g;
    auto ctx = make_shared<int>(0);
    auto in = _pass(ctx, 0);
    in.running = true; in.frames_written = 10;
    RTF_ASSERT(g.pass("a", in).step == substream_step::none);
    in.ring_moved = true;
    RTF_ASSERT(g.pass("a", in).step == substream_step::stop);
}

void test_r_substream_recorder::test_governor_forget()
{
    r_substream_governor g;
    auto ctx = make_shared<int>(0);
    RTF_ASSERT(g.pass("a", _pass(ctx, 0)).step == substream_step::start);
    RTF_ASSERT(g.pass("a", _pass(ctx, 1000)).step == substream_step::none);   // backoff
    g.forget("a");
    RTF_ASSERT(g.pass("a", _pass(ctx, 2000)).step == substream_step::start);  // a suspended camera starts fresh
}

// The frames it records also go to plugins' "sub" feeds, from a key frame, each saying it came from the substream.
void test_r_substream_recorder::test_posts_to_the_frame_feeds()
{
    auto fc = _substream_camera();
    if(!fc)
        return;
    while(fc->bound_port() < 0)
        this_thread::sleep_for(milliseconds(10));

    r_frame_feeds feeds;
    auto feed = feeds.subscribe("cam-sub", "sub", r_frame_feeds::VIDEO, 0);
    feeds.substream_fresh("cam-sub", true);

    auto ring = RING_DIR + PATH_SLASH + "front_sub.nts";
    ensure_substream_ring(ring);
    int64_t first_ts = 0;
    int frames = 0;
    bool first_is_key = false, all_sub = true, codec_ok = true;
    {
        r_substream_recorder rec(_camera(r_string_utils::format("rtsp://127.0.0.1:%d/sub", fc->bound_port())), ring, "tcp", &feeds);
        auto deadline = steady_clock::now() + seconds(15);
        while(frames < 20 && steady_clock::now() < deadline)
        {
            r_feed_frame fr;
            if(feeds.next(feed, 200, fr) != 1)
                continue;
            if(frames == 0)
            {
                first_is_key = (fr.flags & r_frame_feeds::KEY) != 0;
                first_ts = fr.ts;
            }
            all_sub = all_sub && fr.stream == "sub";
            codec_ok = codec_ok && fr.codec_name == "h264" && !fr.codec_params.empty() && !fr.data.empty();
            ++frames;
        }
    }
    fc->quit();
    RTF_ASSERT(frames >= 20);
    RTF_ASSERT(first_is_key);
    RTF_ASSERT(first_ts > 0);
    RTF_ASSERT(all_sub);
    RTF_ASSERT(codec_ok);
}

// ---- the smaller stream's live restream mount ----

void test_r_substream_recorder::test_mount_path()
{
    r_camera c;
    c.id = "cam-1";
    c.friendly_name = string("Front Door");
    RTF_ASSERT(substream_mount_path(c) == "/Front_Door/sub");      // as the main mount is named, plus /sub
    r_camera unnamed;
    unnamed.id = "cam-2";
    RTF_ASSERT(substream_mount_path(unnamed) == "/cam-2/sub");
    // By id: the name plays no part, so a rename leaves it where it was.
    RTF_ASSERT(substream_id_mount_path("cam-1") == "/camera/cam-1/sub");
    RTF_ASSERT(restream_id_mount_path("cam-1") == "/camera/cam-1");
    // The "camera/" prefix is the id mounts': a friendly name can't land on it or beside it.
    RTF_ASSERT(friendly_mount_path("Front Door") == "/Front_Door");
    RTF_ASSERT(friendly_mount_path("camera") == "/camera_");
    RTF_ASSERT(friendly_mount_path("camera/abc") == "/camera_/abc");
    RTF_ASSERT(friendly_mount_path("camera 2") == "/camera_2");         // not under it: left alone
    RTF_ASSERT(friendly_mount_path("cameras") == "/cameras");
    RTF_ASSERT(friendly_mount_path("camera_") == "/camera_");           // still not an id mount's path
    for(auto n : {"camera", "camera/cam-1", "camera/cam-1/sub", "camera/"})
    {
        auto p = friendly_mount_path(n);
        RTF_ASSERT(p != "/camera" && p.compare(0, 8, "/camera/") != 0);
    }
    c.friendly_name = string("camera");
    RTF_ASSERT(substream_mount_path(c) == "/camera_/sub");
    RTF_ASSERT(view_mount_path("camera", "", "", false, false) == "/camera_");
    c.friendly_name = string("Porch");
    RTF_ASSERT(substream_mount_path(c) == "/Porch/sub");
    RTF_ASSERT(substream_id_mount_path(c.id) == "/camera/cam-1/sub");
}

// Which mount a viewer plays: the smaller stream's only for a grid tile, and only when it is up and fresh.
void test_r_substream_recorder::test_view_mount_path()
{
    // A grid tile with a fresh smaller stream plays it.
    RTF_ASSERT(view_mount_path("Front Door", "/Front_Door", "/Front_Door/sub", true, true) == "/Front_Door/sub");
    // A single view plays main, whatever is up.
    RTF_ASSERT(view_mount_path("Front Door", "/Front_Door", "/Front_Door/sub", true, false) == "/Front_Door");
    // A smaller stream that isn't fresh (or isn't mounted) isn't used: main's.
    RTF_ASSERT(view_mount_path("Front Door", "/Front_Door", "/Front_Door/sub", false, true) == "/Front_Door");
    RTF_ASSERT(view_mount_path("Front Door", "/Front_Door", "", true, true) == "/Front_Door");
    // An older revere sends no mounts: the label with underscores, as before.
    RTF_ASSERT(view_mount_path("Front Door", "", "", false, true) == "/Front_Door");
    RTF_ASSERT(view_mount_path("Front Door", "", "", false, false) == "/Front_Door");
    // The path revere gives wins over the label's.
    RTF_ASSERT(view_mount_path("Front Door", "/cam/abc", "", false, true) == "/cam/abc");
}

namespace
{
// A bare RTSP server standing in for the stream keeper, so the recorder's mount and viewers are the real thing
// (the keeper's constructor starts the system plugin host, which a unit test must not).
class bare_host final : public r_live_restream_host
{
public:
    bare_host() :
        _server(gst_rtsp_server_new()),
        _auth(r_rtsp_auth::make_auth(PASSWORD))
    {
        gst_rtsp_server_set_service(_server, "0");     // any free port
        _mounts = gst_rtsp_server_get_mount_points(_server);
        gst_rtsp_server_set_auth(_server, _auth);
        _th = thread([this]() {
            GMainContext* context = g_main_context_new();
            g_main_context_push_thread_default(context);
            gst_rtsp_server_attach(_server, context);
            _port = gst_rtsp_server_get_bound_port(_server);
            while(_running)
            {
                while(g_main_context_pending(context))
                    g_main_context_iteration(context, false);
                this_thread::sleep_for(milliseconds(1));
            }
            g_main_context_pop_thread_default(context);
            g_main_context_unref(context);
        });
        auto deadline = steady_clock::now() + seconds(5);
        while(_port <= 0 && steady_clock::now() < deadline)
            this_thread::sleep_for(milliseconds(10));
    }

    ~bare_host() override
    {
        _running = false;
        _th.join();
        g_object_unref(_mounts);
        g_object_unref(_server);
        g_object_unref(_auth);
    }

    int port() const { return _port; }
    size_t viewers() const { lock_guard<mutex> g(_lock); return _states.size(); }

    // Whether a mount (the longest prefix of the path) is registered on the server.
    bool has_mount(const string& path) const
    {
        gint matched = 0;
        auto factory = gst_rtsp_mount_points_match(_mounts, path.c_str(), &matched);
        if(factory)
            g_object_unref(factory);
        return factory != nullptr;
    }

    void add_live_restreaming_state(_GstRTSPMedia* media, shared_ptr<live_restreaming_state> lrs) override
    {
        lock_guard<mutex> g(_lock);
        _states[media] = lrs;
    }

    void remove_live_restreaming_state(_GstRTSPMedia* media) override
    {
        lock_guard<mutex> g(_lock);
        _states.erase(media);
    }

    void iterate_live_restreaming_states(const string& key, function<void(live_restreaming_state&)> fn) override
    {
        vector<shared_ptr<live_restreaming_state>> snapshot;
        {
            lock_guard<mutex> g(_lock);
            for(auto& s : _states)
            {
                if(s.second->camera_id == key)
                    snapshot.push_back(s.second);
            }
        }
        for(auto& s : snapshot)
            fn(*s);
    }

    string add_substream_mount(const r_camera& camera, const map<string, r_sdp_media>& sdp_medias, r_nullable<r_encoding> video_encoding, r_substream_recorder* recorder) override
    {
        return add_substream_mount_to(_mounts, camera, sdp_medias, video_encoding, recorder);
    }

    void remove_restream_mount(const string& path) override
    {
        gst_rtsp_mount_points_remove_factory(_mounts, path.c_str());
    }

    static constexpr const char* PASSWORD = "bare-host-password";

private:
    GstRTSPServer* _server;
    GstRTSPMountPoints* _mounts {nullptr};
    GstRTSPAuth* _auth;
    thread _th;
    atomic<bool> _running {true};
    atomic<int> _port {0};
    mutable mutex _lock;
    map<_GstRTSPMedia*, shared_ptr<live_restreaming_state>> _states;
};
}

// The recorder mounts the camera's smaller stream at <main mount>/sub as soon as it has video, serves it to a viewer
// that connects (video only, at the substream's size), and takes the mount down with it.
void test_r_substream_recorder::test_serves_its_sub_mount()
{
    auto fc = _substream_camera();
    if(!fc)
        return;
    while(fc->bound_port() < 0)
        this_thread::sleep_for(milliseconds(10));

    bare_host host;
    RTF_ASSERT(host.port() > 0);

    auto ring = RING_DIR + PATH_SLASH + "front_sub.nts";
    ensure_substream_ring(ring);

    string mount;
    r_stream_probe_result served, after;
    {
        r_substream_recorder rec(_camera(r_string_utils::format("rtsp://127.0.0.1:%d/sub", fc->bound_port())), ring, "tcp", nullptr, &host);
        auto deadline = steady_clock::now() + seconds(15);
        while((rec.mount_path().empty() || rec.frames_written() < 20) && steady_clock::now() < deadline)
            this_thread::sleep_for(milliseconds(50));
        mount = rec.mount_path();
        RTF_ASSERT(mount == "/Front/sub");
        RTF_ASSERT(host.has_mount(mount));

        auto url = r_string_utils::format("rtsp://127.0.0.1:%d%s", host.port(), mount.c_str());
        served = probe_stream(url, r_nullable<string>(string(r_rtsp_auth::RTSP_USER)), r_nullable<string>(string(bare_host::PASSWORD)), 2, 10);
        RTF_ASSERT(served.answered);
        RTF_ASSERT(served.received_video);
        RTF_ASSERT_EQUAL(served.width, 320);
        RTF_ASSERT_EQUAL(served.height, 240);
        RTF_ASSERT(served.key_frames >= 1);

        // The same stream by the camera's id, behind the same credential.
        auto id_mount = substream_id_mount_path(_camera("rtsp://127.0.0.1:1/sub").id);
        RTF_ASSERT(id_mount.find("/camera/") == 0);
        RTF_ASSERT(host.has_mount(id_mount));
        auto by_id = probe_stream(r_string_utils::format("rtsp://127.0.0.1:%d%s", host.port(), id_mount.c_str()),
            r_nullable<string>(string(r_rtsp_auth::RTSP_USER)), r_nullable<string>(string(bare_host::PASSWORD)), 2, 10);
        RTF_ASSERT(by_id.received_video);
        RTF_ASSERT_EQUAL(by_id.width, 320);
        RTF_ASSERT_EQUAL(by_id.height, 240);
    }
    // The viewer's session ends with its client (the server tears it down a moment after), and the recorder is gone,
    // its mount with it.
    {
        auto deadline = steady_clock::now() + seconds(5);
        while(host.viewers() > 0 && steady_clock::now() < deadline)
            this_thread::sleep_for(milliseconds(20));
    }
    RTF_ASSERT_EQUAL(host.viewers(), (size_t)0);
    after = probe_stream(r_string_utils::format("rtsp://127.0.0.1:%d%s", host.port(), mount.c_str()),
        r_nullable<string>(string(r_rtsp_auth::RTSP_USER)), r_nullable<string>(string(bare_host::PASSWORD)), 1, 3);
    RTF_ASSERT(!after.received_video);
    RTF_ASSERT(!host.has_mount(mount));      // unmounted with the recorder
    RTF_ASSERT(!host.has_mount(substream_id_mount_path(_camera("rtsp://127.0.0.1:1/sub").id)));   // and its by-id mount
    fc->quit();
}

// ---- "now" snapshots from the substream ----

void test_r_substream_recorder::test_snapshot_fits()
{
    // main 2560 x 1920 (4:3), substream 640 x 480.
    RTF_ASSERT(substream_snapshot_fits(640, 480, 640, 480, 2560, 1920));      // the default box: exactly the substream
    RTF_ASSERT(substream_snapshot_fits(320, 240, 640, 480, 2560, 1920));      // smaller: scaled down, fine
    RTF_ASSERT(!substream_snapshot_fits(1280, 960, 640, 480, 2560, 1920));    // main's picture in the box is bigger than the substream
    RTF_ASSERT(!substream_snapshot_fits(700, 700, 640, 480, 2560, 1920));     // 700 x 525 once its shape is kept
    // The box bounds the picture, whose shape is main's: extra room in one direction changes nothing.
    RTF_ASSERT(substream_snapshot_fits(641, 480, 640, 480, 2560, 1920));      // still 640 x 480
    RTF_ASSERT(substream_snapshot_fits(1000, 300, 640, 480, 2560, 1920));     // 400 x 300
    RTF_ASSERT(!substream_snapshot_fits(1000, 700, 640, 480, 2560, 1920));    // 933 x 700
    // A squeezed substream (704 x 576 for a 16:9 main) is the wrong shape: main's picture is used.
    RTF_ASSERT(!substream_snapshot_fits(640, 360, 704, 576, 2560, 1440));
    RTF_ASSERT(substream_snapshot_fits(640, 360, 640, 360, 2560, 1440));      // 16:9 on 16:9
    RTF_ASSERT(substream_snapshot_fits(640, 360, 640, 352, 2560, 1440));      // a macroblock row short: within the rounding
    RTF_ASSERT(!substream_snapshot_fits(640, 360, 480, 270, 2560, 1440));     // a smaller substream than the box asks
    // A substream a few percent off main's shape is still main's shape, but each direction has to hold on its own:
    RTF_ASSERT(!substream_snapshot_fits(645, 363, 616, 360, 2560, 1440));     // 645 wide asked of 616 (height alone would pass)
    RTF_ASSERT(!substream_snapshot_fits(651, 366, 640, 350, 2560, 1440));     // 366 high asked of 350 (width alone would pass)
    RTF_ASSERT(substream_snapshot_fits(640, 360, 616, 360, 2560, 1440));      // 640 wide of 616 is within the rounding
    // Anything unknown: main's.
    RTF_ASSERT(!substream_snapshot_fits(640, 480, 640, 480, 0, 0));
    RTF_ASSERT(!substream_snapshot_fits(640, 480, 0, 0, 2560, 1920));
    RTF_ASSERT(!substream_snapshot_fits(0, 0, 640, 480, 2560, 1920));
}

// The width and height a baseline or progressive JPEG says (its SOF marker); 0 x 0 for anything else.
static pair<int, int> _jpeg_size(const vector<uint8_t>& jpg)
{
    if(jpg.size() < 4 || jpg[0] != 0xFF || jpg[1] != 0xD8)
        return {0, 0};
    for(size_t i = 2; i + 9 < jpg.size(); ++i)
    {
        if(jpg[i] == 0xFF && (jpg[i + 1] == 0xC0 || jpg[i + 1] == 0xC1 || jpg[i + 1] == 0xC2))
            return {(jpg[i + 7] << 8) | jpg[i + 8], (jpg[i + 5] << 8) | jpg[i + 6]};
    }
    return {0, 0};
}

// Each key frame it records is handed on, whole and decodable: a snapshot made from it is a JPEG in the box asked for.
void test_r_substream_recorder::test_keeps_its_newest_key_frame_for_snapshots()
{
    auto fc = _substream_camera();
    if(!fc)
        return;
    while(fc->bound_port() < 0)
        this_thread::sleep_for(milliseconds(10));

    auto ring = RING_DIR + PATH_SLASH + "front_sub.nts";
    ensure_substream_ring(ring);

    mutex lock;
    r_live_key_frame newest;
    int key_frames = 0;
    {
        r_substream_recorder rec(_camera(r_string_utils::format("rtsp://127.0.0.1:%d/sub", fc->bound_port())), ring, "tcp", nullptr, nullptr,
            [&](const r_live_key_frame& kf) {
                lock_guard<mutex> g(lock);
                newest = kf;
                ++key_frames;
            });
        auto deadline = steady_clock::now() + seconds(15);
        while(rec.frames_written() < 40 && steady_clock::now() < deadline)    // 15 fps, a key frame every 15 frames
            this_thread::sleep_for(milliseconds(50));
    }
    fc->quit();

    lock_guard<mutex> g(lock);
    RTF_ASSERT(key_frames >= 2);
    RTF_ASSERT(newest.ts > 0);
    RTF_ASSERT(newest.codec_name == "h264");
    RTF_ASSERT(!newest.codec_parameters.empty());
    RTF_ASSERT(newest.data.size() > 100);

    auto jpg = encode_key_frame_jpg(newest.codec_name, newest.codec_parameters, newest.data, 160, 120);
    auto size = _jpeg_size(jpg);
    RTF_ASSERT_EQUAL(size.first, 160);        // the 320 x 240 picture scaled into the 160 x 120 box
    RTF_ASSERT_EQUAL(size.second, 120);

    // Cached by camera, key frame and box: the same bytes the second time.
    auto first = jpg_from_live_key_frame("cam-sub", newest, 160, 120);
    auto second = jpg_from_live_key_frame("cam-sub", newest, 160, 120);
    RTF_ASSERT(first == second);
    RTF_ASSERT_EQUAL(_jpeg_size(first).first, 160);
    // And a different box is a different picture, not the cached one.
    auto small = jpg_from_live_key_frame("cam-sub", newest, 80, 60);
    RTF_ASSERT_EQUAL(_jpeg_size(small).first, 80);
    RTF_ASSERT_EQUAL(_jpeg_size(small).second, 60);
}

// ---- motion detection on the substream ----

void test_r_substream_recorder::test_key_interval()
{
    r_key_interval k;
    RTF_ASSERT(k.interval_ms() < 0);          // nothing yet
    k.record(1000);
    RTF_ASSERT(k.interval_ms() < 0);          // one key frame has no gap
    k.record(2000);
    RTF_ASSERT_EQUAL(k.interval_ms(), (int64_t)1000);
    k.record(6000);                           // a long GOP: the longest of the gaps is what to rely on
    RTF_ASSERT_EQUAL(k.interval_ms(), (int64_t)4000);
    k.record(7000); k.record(8000); k.record(9000);
    RTF_ASSERT_EQUAL(k.interval_ms(), (int64_t)4000);  // still one of the last four gaps
    k.record(10000);                                   // the fourth gap since: the 4 s one is out
    RTF_ASSERT_EQUAL(k.interval_ms(), (int64_t)1000);
}

static motion_source_inputs _motion_ok()
{
    motion_source_inputs in;
    in.sub_analysis = true;
    in.sub_in_use = true;
    in.sub_fresh = true;
    in.do_motion = true;
    in.tier_1 = true;
    in.sub_w = 640; in.sub_h = 480;
    in.main_w = 2560; in.main_h = 1920;
    in.sub_key_interval_ms = 1000;
    in.main_key_interval_ms = 2000;
    return in;
}

void test_r_substream_recorder::test_motion_main_size_comes_from_the_running_stream()
{
    // 640x360, as x264 writes it; the description a camera gives when it is added often has no SPS at all.
    const string with_sps = "packetization-mode=1, profile-level-id=42c016, sprop-parameter-sets=Z0LAFtkAoC/5cBEAAAMAAQAAAwAeDxYuSA==,aMuDyyA=";
    const string without = "control=stream=0, framerate=15, packetization-mode=1, profile-level-id=42c01f";

    r_camera camera;
    camera.video_codec.set_value("h264");
    camera.video_codec_parameters.set_value(without);
    auto size = motion_main_size(camera, "", "");
    RTF_ASSERT(size.first == 0 && size.second == 0);                    // nothing recorded yet, and no SPS stored
    size = motion_main_size(camera, "h264", with_sps);
    RTF_ASSERT(size.first == 640 && size.second == 360);                // the stream being recorded says

    // The stored description is used while the stream hasn't said, or when its parameters carry no size.
    camera.video_codec_parameters.set_value(with_sps);
    size = motion_main_size(camera, "", "");
    RTF_ASSERT(size.first == 640 && size.second == 360);
    size = motion_main_size(camera, "h264", without);
    RTF_ASSERT(size.first == 640 && size.second == 360);

    // A camera with neither.
    size = motion_main_size(r_camera(), "", "");
    RTF_ASSERT(size.first == 0 && size.second == 0);
}

void test_r_substream_recorder::test_motion_on_sub_possible()
{
    RTF_ASSERT(motion_on_sub_possible(_motion_ok()));
    auto in = _motion_ok(); in.sub_analysis = false;            RTF_ASSERT(!motion_on_sub_possible(in));    // not asked for
    in = _motion_ok(); in.sub_in_use = false;                   RTF_ASSERT(!motion_on_sub_possible(in));    // no substream
    in = _motion_ok(); in.sub_fresh = false;                    RTF_ASSERT(!motion_on_sub_possible(in));    // it stalled
    in = _motion_ok(); in.do_motion = false;                    RTF_ASSERT(!motion_on_sub_possible(in));    // no motion detection
    in = _motion_ok(); in.tier_1 = false;                       RTF_ASSERT(!motion_on_sub_possible(in));    // the camera's own motion
    // The shape: a squeezed substream's boxes would mean something else on main.
    in = _motion_ok(); in.sub_w = 704; in.sub_h = 576; in.main_w = 2560; in.main_h = 1440;
    RTF_ASSERT(!motion_on_sub_possible(in));
    in = _motion_ok(); in.sub_w = 640; in.sub_h = 352; in.main_w = 2560; in.main_h = 1440;                  // 2.3%: rounding
    RTF_ASSERT(motion_on_sub_possible(in));
    in = _motion_ok(); in.sub_w = 0;                            RTF_ASSERT(!motion_on_sub_possible(in));    // sizes unknown
    in = _motion_ok(); in.main_w = 0;                           RTF_ASSERT(!motion_on_sub_possible(in));
    in = _motion_ok(); in.sub_w = 0; in.sub_h = 0;              RTF_ASSERT(!motion_on_sub_possible(in));    // 0/0 is no shape at all
    in = _motion_ok(); in.main_w = 0; in.main_h = 0;            RTF_ASSERT(!motion_on_sub_possible(in));
    // The cadence: its key frames no further apart than main's (give or take half a second).
    in = _motion_ok(); in.sub_key_interval_ms = 2500;           RTF_ASSERT(motion_on_sub_possible(in));
    in = _motion_ok(); in.sub_key_interval_ms = 2501;           RTF_ASSERT(!motion_on_sub_possible(in));
    in = _motion_ok(); in.sub_key_interval_ms = -1;             RTF_ASSERT(!motion_on_sub_possible(in));    // not known yet
    in = _motion_ok(); in.main_key_interval_ms = -1;            RTF_ASSERT(!motion_on_sub_possible(in));
}

void test_r_substream_recorder::test_motion_source_says_why_it_is_main()
{
    // The first thing in the way, as a short code.
    RTF_ASSERT(motion_on_sub_blocker(_motion_ok()).empty());
    auto in = _motion_ok(); in.sub_analysis = false;            RTF_ASSERT(motion_on_sub_blocker(in) == "off");
    in = _motion_ok(); in.sub_in_use = false;                   RTF_ASSERT(motion_on_sub_blocker(in) == "substream_off");
    in = _motion_ok(); in.sub_fresh = false;                    RTF_ASSERT(motion_on_sub_blocker(in) == "substream_down");
    in = _motion_ok(); in.do_motion = false;                    RTF_ASSERT(motion_on_sub_blocker(in) == "motion_off");
    in = _motion_ok(); in.tier_1 = false;                       RTF_ASSERT(motion_on_sub_blocker(in) == "camera_motion");
    in = _motion_ok(); in.main_w = 0;                           RTF_ASSERT(motion_on_sub_blocker(in) == "size_unknown");
    in = _motion_ok(); in.sub_w = 704; in.sub_h = 576; in.main_w = 2560; in.main_h = 1440;
    RTF_ASSERT(motion_on_sub_blocker(in) == "shape");
    in = _motion_ok(); in.sub_key_interval_ms = 2501;           RTF_ASSERT(motion_on_sub_blocker(in) == "key_frames");
    in = _motion_ok(); in.sub_key_interval_ms = -1;             RTF_ASSERT(motion_on_sub_blocker(in) == "key_frames");
    in = _motion_ok(); in.sub_in_use = false; in.tier_1 = false; RTF_ASSERT(motion_on_sub_blocker(in) == "substream_off");

    // A keeper pass: in the smaller stream there is no reason; in main there is one only for a camera set to it.
    auto view = motion_source_view_of(_motion_ok(), motion_source::sub);
    RTF_ASSERT(view.from_sub && view.reason.empty());
    view = motion_source_view_of(_motion_ok(), motion_source::main);       // it can, and hasn't been steady long enough
    RTF_ASSERT(!view.from_sub && view.reason == "starting");
    in = _motion_ok(); in.sub_w = 704; in.sub_h = 576; in.main_w = 2560; in.main_h = 1440;
    view = motion_source_view_of(in, motion_source::main);
    RTF_ASSERT(!view.from_sub && view.reason == "shape");
    in = _motion_ok(); in.sub_analysis = false;
    view = motion_source_view_of(in, motion_source::main);
    RTF_ASSERT(!view.from_sub && view.reason.empty());

    // As shown for the camera's setting now, which may be newer than the pass.
    motion_source_view last;
    last.from_sub = true;
    RTF_ASSERT(motion_source_shown(true, true, last).from_sub && motion_source_shown(true, true, last).reason.empty());
    RTF_ASSERT(!motion_source_shown(false, true, last).from_sub && motion_source_shown(false, true, last).reason.empty());    // just turned off
    last = motion_source_view();
    RTF_ASSERT(!motion_source_shown(true, true, last).from_sub && motion_source_shown(true, true, last).reason == "starting");  // just turned on
    last.reason = "shape";
    RTF_ASSERT(motion_source_shown(true, true, last).reason == "shape");
    RTF_ASSERT(motion_source_shown(false, true, last).reason.empty());
    // A camera that isn't being recorded never reads "starting", which would never end; whatever the last pass said.
    RTF_ASSERT(!motion_source_shown(true, false, motion_source_view()).from_sub);
    RTF_ASSERT(motion_source_shown(true, false, motion_source_view()).reason == "not_recording");
    last = motion_source_view(); last.from_sub = true;
    RTF_ASSERT(!motion_source_shown(true, false, last).from_sub && motion_source_shown(true, false, last).reason == "not_recording");
    RTF_ASSERT(motion_source_shown(false, false, last).reason.empty());
}

void test_r_substream_recorder::test_motion_source_governor()
{
    r_motion_source_governor g;
    // Possible, but not steady yet: still main's.
    RTF_ASSERT(g.pass("a", _motion_ok(), 0) == motion_source::main);
    RTF_ASSERT(g.pass("a", _motion_ok(), MOTION_SUB_STEADY_MS - 1) == motion_source::main);
    RTF_ASSERT(g.pass("a", _motion_ok(), MOTION_SUB_STEADY_MS) == motion_source::sub);
    RTF_ASSERT(g.pass("a", _motion_ok(), MOTION_SUB_STEADY_MS + 60000) == motion_source::sub);

    // Back to main the moment it isn't possible, and the wait starts over.
    auto stalled = _motion_ok(); stalled.sub_fresh = false;
    RTF_ASSERT(g.pass("a", stalled, 100000) == motion_source::main);
    RTF_ASSERT(g.pass("a", _motion_ok(), 100001) == motion_source::main);
    RTF_ASSERT(g.pass("a", _motion_ok(), 100001 + MOTION_SUB_STEADY_MS - 1) == motion_source::main);
    RTF_ASSERT(g.pass("a", _motion_ok(), 100001 + MOTION_SUB_STEADY_MS) == motion_source::sub);

    // A substream that comes and goes every few seconds never gets motion: that would reset the engine each time.
    r_motion_source_governor flicker;
    int64_t t = 0;
    for(int i = 0; i < 20; ++i)
    {
        RTF_ASSERT(flicker.pass("b", _motion_ok(), t) == motion_source::main);
        RTF_ASSERT(flicker.pass("b", stalled, t + 4000) == motion_source::main);
        t += 8000;
    }

    // Cameras are separate, and a forgotten one starts again.
    RTF_ASSERT(g.pass("other", _motion_ok(), 200000) == motion_source::main);
    g.forget("a");
    RTF_ASSERT(g.pass("a", _motion_ok(), 300000) == motion_source::main);
}

// While the motion engine is fed from the smaller stream the recorder hands each key frame on, and only then.
void test_r_substream_recorder::test_feeds_motion_key_frames_only_when_told()
{
    auto fc = _substream_camera();
    if(!fc)
        return;
    while(fc->bound_port() < 0)
        this_thread::sleep_for(milliseconds(10));

    auto ring = RING_DIR + PATH_SLASH + "front_sub.nts";
    ensure_substream_ring(ring);

    mutex lock;
    int posted = 0;
    int64_t last_ts = 0;
    string codec;
    int64_t interval = -1;
    int posted_while_off = -1;
    bool empty_frame = false;
    {
        r_substream_recorder rec(_camera(r_string_utils::format("rtsp://127.0.0.1:%d/sub", fc->bound_port())), ring, "tcp", nullptr, nullptr, nullptr,
            [&](const r_pipeline::r_gst_buffer& buffer, int64_t ts, const string& codec_name, const string&) {
                lock_guard<mutex> g(lock);
                empty_frame = empty_frame || buffer.size() == 0;
                ++posted;
                last_ts = ts;
                codec = codec_name;
            });
        RTF_ASSERT(!rec.feeds_motion());
        // Off by default: key frames pass and nothing is posted.
        auto deadline = steady_clock::now() + seconds(15);
        while(rec.frames_written() < 40 && steady_clock::now() < deadline)
            this_thread::sleep_for(milliseconds(50));
        {
            lock_guard<mutex> g(lock);
            posted_while_off = posted;
        }
        interval = rec.key_interval_ms();

        rec.set_feeds_motion(true);
        auto from = rec.frames_written();
        deadline = steady_clock::now() + seconds(15);
        while(rec.frames_written() < from + 40 && steady_clock::now() < deadline)    // 15 fps, a key frame every 15 frames
            this_thread::sleep_for(milliseconds(50));
    }
    fc->quit();

    lock_guard<mutex> g(lock);
    RTF_ASSERT_EQUAL(posted_while_off, 0);
    RTF_ASSERT(!empty_frame);
    RTF_ASSERT(interval >= 500 && interval <= 2500);       // about one second
    RTF_ASSERT(posted >= 2 && posted <= 5);                // ~40 frames of a 15-frame GOP: key frames, not every frame
    RTF_ASSERT(last_ts > 0);
    RTF_ASSERT(codec == "h264");
}

// A camera's substream is in use only when chosen and working, and recorded only with an address and a place for it.
void test_r_substream_recorder::test_in_use_only_when_chosen_and_working()
{
    r_camera cam;
    cam.sub_mode.set_value("on");
    cam.sub_status.set_value("ok");
    cam.sub_rtsp_url.set_value("rtsp://10.0.0.5/sub");
    cam.record_file_path.set_value("cam.nts");

    RTF_ASSERT(substream_in_use(cam));
    RTF_ASSERT(substream_wanted(cam));

    auto without = [&](function<void(r_camera&)> f){ auto c = cam; f(c); return c; };
    RTF_ASSERT(!substream_in_use(without([](r_camera& c){ c.sub_mode.set_value("off"); })));
    RTF_ASSERT(!substream_in_use(without([](r_camera& c){ c.sub_mode = r_nullable<string>(); })));
    RTF_ASSERT(!substream_in_use(without([](r_camera& c){ c.sub_status.set_value("pending"); })));
    RTF_ASSERT(!substream_in_use(without([](r_camera& c){ c.sub_status = r_nullable<string>(); })));
    // In use, but nothing to read or nowhere to keep it: not a recorder.
    RTF_ASSERT(substream_in_use(without([](r_camera& c){ c.sub_rtsp_url = r_nullable<string>(); })));
    RTF_ASSERT(!substream_wanted(without([](r_camera& c){ c.sub_rtsp_url = r_nullable<string>(); })));
    RTF_ASSERT(!substream_wanted(without([](r_camera& c){ c.record_file_path = r_nullable<string>(); })));
}

namespace
{

// A camera with a main stream and a working substream (a recording path, credentials), recording from main.
r_camera camera_with_a_substream()
{
    r_camera cam;
    cam.id = "cam-1";
    cam.rtsp_url.set_value("rtsp://10.0.0.5/main");
    cam.video_codec.set_value("h265");
    cam.video_codec_parameters.set_value("MAIN-PARAMS");
    cam.video_timebase.set_value(90000);
    cam.audio_codec.set_value("aac");
    cam.audio_codec_parameters.set_value("MAIN-AUDIO");
    cam.audio_timebase.set_value(16000);
    cam.onvif_profile_token.set_value("profile_1");
    cam.rtsp_username.set_value("admin");
    cam.rtsp_password.set_value("pw");
    cam.record_file_path.set_value("cam.nts");
    cam.sub_mode.set_value("on");
    cam.sub_status.set_value("ok");
    cam.sub_onvif_profile_token.set_value("profile_2");
    cam.sub_rtsp_url.set_value("rtsp://10.0.0.5/sub");
    cam.sub_video_codec.set_value("h264");
    cam.sub_video_codec_parameters.set_value("SUB-PARAMS");
    cam.sub_video_timebase.set_value(90000);
    cam.sub_width.set_value(640);
    cam.sub_height.set_value(480);
    return cam;
}

}

// Recording from the substream hands the recording context the substream's address and details in place of main's, so
// the one connection is the smaller stream and main is never opened, and it is a second stream no longer. It only does
// so while the substream works: otherwise main, and the setting is kept.
void test_r_substream_recorder::test_recording_from_the_substream_swaps_in_its_stream_and_only_while_it_works()
{
    const auto main_cam = camera_with_a_substream();

    // Recording from main (no setting, or "main"): the camera as it is, and the substream is a second stream.
    for(const char* choice : {"", "main"})
    {
        auto cam = main_cam;
        if(*choice)
            cam.record_from.set_value(choice);
        RTF_ASSERT(!recording_from_sub(cam));
        auto seen = recording_camera(cam);
        RTF_ASSERT(seen.rtsp_url.value() == "rtsp://10.0.0.5/main");
        RTF_ASSERT(seen.video_codec.value() == "h265" && seen.audio_codec.value() == "aac");
        RTF_ASSERT(substream_usable(cam) && substream_in_use(cam) && substream_wanted(cam));
    }

    // Set to the substream, and it works: its stream stands in for main's; everything else is the camera's own.
    auto sub_cam = main_cam;
    sub_cam.record_from.set_value("sub");
    RTF_ASSERT(recording_from_sub(sub_cam));
    auto seen = recording_camera(sub_cam);
    RTF_ASSERT(seen.rtsp_url.value() == "rtsp://10.0.0.5/sub");
    RTF_ASSERT(seen.video_codec.value() == "h264");
    RTF_ASSERT(seen.video_codec_parameters.value() == "SUB-PARAMS");
    RTF_ASSERT(seen.onvif_profile_token.value() == "profile_2");
    RTF_ASSERT(seen.audio_codec.is_null() && seen.audio_codec_parameters.is_null() && seen.audio_timebase.is_null());   // main's audio is not its
    RTF_ASSERT(seen.id == "cam-1" && seen.rtsp_username.value() == "admin" && seen.rtsp_password.value() == "pw");
    RTF_ASSERT(seen.record_file_path.value() == "cam.nts");
    RTF_ASSERT(seen.sub_rtsp_url.value() == "rtsp://10.0.0.5/sub" && seen.record_from.value() == "sub");   // kept
    // The camera that was given is not changed (it is what is stored).
    RTF_ASSERT(sub_cam.rtsp_url.value() == "rtsp://10.0.0.5/main" && sub_cam.video_codec.value() == "h265");
    // No second stream: no recorder for it, and nothing reads a second stream.
    RTF_ASSERT(substream_usable(sub_cam));
    RTF_ASSERT(!substream_in_use(sub_cam));
    RTF_ASSERT(!substream_wanted(sub_cam));

    // The substream is away, for any reason: main, with the setting kept, and the substream not in use either.
    auto away = [&](function<void(r_camera&)> f){ auto c = sub_cam; f(c); return c; };
    for(auto c : {away([](r_camera& c){ c.sub_mode.set_value("off"); }),
                  away([](r_camera& c){ c.sub_mode = r_nullable<string>(); }),
                  away([](r_camera& c){ c.sub_status.set_value("none:camera allows one stream at a time"); }),
                  away([](r_camera& c){ c.sub_status.set_value("pending"); }),
                  away([](r_camera& c){ c.sub_status = r_nullable<string>(); }),
                  away([](r_camera& c){ c.sub_rtsp_url = r_nullable<string>(); }),
                  away([](r_camera& c){ c.sub_rtsp_url.set_value(""); })})
    {
        RTF_ASSERT(!recording_from_sub(c));
        auto s = recording_camera(c);
        RTF_ASSERT(s.rtsp_url.value() == "rtsp://10.0.0.5/main");
        RTF_ASSERT(s.video_codec.value() == "h265");
        RTF_ASSERT(s.record_from.value() == "sub");     // the choice stays, so it applies again when the substream does
        RTF_ASSERT(!substream_wanted(c));         // and nothing records the substream as a second stream
    }
    // A substream that does not work is not in use. One that works but has no address is as it was before the setting
    // existed: in use, and nothing to read, so not wanted.
    RTF_ASSERT(!substream_in_use(away([](r_camera& c){ c.sub_status.set_value("pending"); })));
    RTF_ASSERT(!substream_in_use(away([](r_camera& c){ c.sub_mode.set_value("off"); })));
    RTF_ASSERT(substream_in_use(away([](r_camera& c){ c.sub_rtsp_url = r_nullable<string>(); })));
}

// What a camera that keeps falling behind is told: use the setting when there is a substream that works and isn't
// recording, a wired link when it is already what records, the plain message otherwise.
void test_r_substream_recorder::test_the_lag_message_points_at_the_setting()
{
    auto cam = camera_with_a_substream();
    RTF_ASSERT(lag_flag_message(cam).find("record from the substream in the camera's properties") != string::npos);
    cam.sub_status.set_value("none:no smaller stream");
    RTF_ASSERT(lag_flag_message(cam) == LAG_FLAG_MESSAGE);                        // no substream to point at
    cam = camera_with_a_substream();
    cam.record_from.set_value("sub");
    RTF_ASSERT(lag_flag_message(cam) == "network can't keep up with this stream: use a wired link");
    cam.sub_status.set_value("pending");                                                 // set to it, but away: not recording from it
    RTF_ASSERT(lag_flag_message(cam) == LAG_FLAG_MESSAGE);
}

// The running cameras that change streams: set to the smaller stream but started on main (it was away), or started on
// the smaller stream that has gone away. Not-running cameras
// and cameras that are where they should be are left alone.
void test_r_substream_recorder::test_a_camera_changes_streams_when_its_substream_goes_or_comes()
{
    auto sub_cam = camera_with_a_substream();
    sub_cam.record_from.set_value("sub");
    auto main_cam = camera_with_a_substream();
    main_cam.id = "cam-2";
    auto gone = [](r_camera c, const char* id){ c.id = id; c.sub_status.set_value("none:no smaller stream"); return c; };

    // Running on the smaller stream, still works: stays. Running on main, set to main: stays.
    RTF_ASSERT(cameras_on_the_wrong_stream({{"cam-1", true}, {"cam-2", false}}, {sub_cam, main_cam}).empty());
    // Started on the smaller stream, which has gone away: changes (to main).
    RTF_ASSERT(cameras_on_the_wrong_stream({{"cam-1", true}}, {gone(sub_cam, "cam-1")}) == vector<string>({"cam-1"}));
    // Started on main while the smaller stream was away, which has come back: changes (to the smaller stream).
    RTF_ASSERT(cameras_on_the_wrong_stream({{"cam-1", false}}, {sub_cam}) == vector<string>({"cam-1"}));
    // Set to the smaller stream and it stays away: stays on main, nothing to restart.
    RTF_ASSERT(cameras_on_the_wrong_stream({{"cam-1", false}}, {gone(sub_cam, "cam-1")}).empty());
    // The choice itself changed: main to the smaller stream, and back.
    RTF_ASSERT(cameras_on_the_wrong_stream({{"cam-2", false}}, {[&]{ auto c = main_cam; c.record_from.set_value("sub"); return c; }()}) == vector<string>({"cam-2"}));
    RTF_ASSERT(cameras_on_the_wrong_stream({{"cam-1", true}}, {[&]{ auto c = sub_cam; c.record_from.set_value("main"); return c; }()}) == vector<string>({"cam-1"}));
    // Smaller streams switched off (or on) for this computer.
    // Not running, or not known: left alone.
    RTF_ASSERT(cameras_on_the_wrong_stream({}, {sub_cam, main_cam}).empty());
    RTF_ASSERT(cameras_on_the_wrong_stream({{"cam-9", true}}, {sub_cam}).empty());
}

// A camera set to the smaller stream that stops getting video from it while main would work: after a couple of minutes
// with none it is away (on main), the smaller stream is tried again later, and each failed try waits twice as long.
// Delivering video clears all that.
void test_r_substream_recorder::test_a_smaller_stream_that_stops_delivering_is_left_for_main_and_tried_again()
{
    const int64_t SEC = 1000, MIN = 60 * SEC;
    r_sub_record_governor g;
    int64_t t = 1000 * MIN;

    // Delivering: stays, for as long as it does.
    for(int i = 0; i < 10; ++i, t += 30 * SEC)
        RTF_ASSERT(g.pass("cam", true, true, t));
    RTF_ASSERT(!g.away("cam", t));
    t -= 30 * SEC;     // the last pass that had video

    // It stops. Not yet away until SUB_RECORD_FAIL_MS has passed with no video.
    RTF_ASSERT(g.pass("cam", true, false, t));
    RTF_ASSERT(g.pass("cam", true, false, t + SUB_RECORD_FAIL_MS - 1));
    RTF_ASSERT(!g.away("cam", t + SUB_RECORD_FAIL_MS - 1));
    auto failed_at = t + SUB_RECORD_FAIL_MS;
    RTF_ASSERT(!g.pass("cam", true, false, failed_at));         // away now: main
    RTF_ASSERT(g.away("cam", failed_at));
    RTF_ASSERT(g.away_cameras(failed_at).count("cam") == 1);
    RTF_ASSERT_EQUAL(g.retry_in_ms("cam", failed_at), SUB_RECORD_RETRY_FIRST_MS);
    // The wrong-stream decision follows it: a camera running on the smaller stream goes to main.
    auto cam = camera_with_a_substream();
    cam.record_from.set_value("sub");
    RTF_ASSERT(cameras_on_the_wrong_stream({{"cam-1", true}}, {cam}, {"cam-1"}) == vector<string>({"cam-1"}));
    RTF_ASSERT(cameras_on_the_wrong_stream({{"cam-1", false}}, {cam}, {"cam-1"}).empty());       // on main already
    RTF_ASSERT(!recording_from_sub(cam, true) && recording_camera(cam, true).rtsp_url.value() == "rtsp://10.0.0.5/main");
    RTF_ASSERT(recording_from_sub(cam, false));

    // While away it stays away until the retry time (even though main, which now records, "delivers").
    RTF_ASSERT(!g.pass("cam", false, false, failed_at + SUB_RECORD_RETRY_FIRST_MS - 1));
    // Then the smaller stream is tried again. What the keeper reads without a pass (a context being built, /cameras)
    // says so from the retry time on.
    auto retry_at = failed_at + SUB_RECORD_RETRY_FIRST_MS;
    RTF_ASSERT(g.away("cam", retry_at - 1) && g.away_cameras(retry_at - 1).count("cam") == 1 && g.retry_in_ms("cam", retry_at - 1) == 1);
    RTF_ASSERT(!g.away("cam", retry_at) && g.away_cameras(retry_at).empty() && g.retry_in_ms("cam", retry_at) == 0 && g.retry_in_ms("cam", retry_at + 5) == 0);
    RTF_ASSERT(g.pass("cam", false, false, retry_at));
    RTF_ASSERT(!g.away("cam", retry_at));
    // It fails again: away for twice as long, then four times, up to the cap.
    int64_t wait = SUB_RECORD_RETRY_FIRST_MS;
    auto now = retry_at;
    for(int i = 0; i < 8; ++i)
    {
        RTF_ASSERT(g.pass("cam", true, false, now + SUB_RECORD_FAIL_MS - 1));
        now += SUB_RECORD_FAIL_MS;
        RTF_ASSERT(!g.pass("cam", true, false, now));
        wait = std::min<int64_t>(wait * 2, SUB_RECORD_RETRY_MAX_MS);
        RTF_ASSERT_EQUAL(g.retry_in_ms("cam", now), wait);
        now += wait;
        RTF_ASSERT(g.pass("cam", false, false, now));        // tried again
    }
    RTF_ASSERT_EQUAL(wait, SUB_RECORD_RETRY_MAX_MS);

    // Delivering for SUB_RECORD_OK_MS forgets the failures: the next failure waits the first time again.
    for(int64_t d = 0; d <= SUB_RECORD_OK_MS; d += 10 * SEC)
        RTF_ASSERT(g.pass("cam", true, true, now + d));
    now += SUB_RECORD_OK_MS + 10 * SEC;
    RTF_ASSERT(g.pass("cam", true, false, now));
    RTF_ASSERT(!g.pass("cam", true, false, now + SUB_RECORD_FAIL_MS));
    RTF_ASSERT_EQUAL(g.retry_in_ms("cam", now + SUB_RECORD_FAIL_MS), SUB_RECORD_RETRY_FIRST_MS);

    // A context that is not there at all (starting, or waiting out its restart backoff) counts as no video too.
    r_sub_record_governor h;
    RTF_ASSERT(h.pass("cam", false, false, 5 * MIN));
    RTF_ASSERT(!h.pass("cam", false, false, 5 * MIN + SUB_RECORD_FAIL_MS));
    // A camera taken off the smaller stream is forgotten.
    h.forget("cam");
    RTF_ASSERT(!h.away("cam", 5 * MIN + SUB_RECORD_FAIL_MS));
    RTF_ASSERT(h.pass("cam", false, false, 6 * MIN));
}

// The Wi-Fi doorbell's case: the smaller stream connects, gives a frame or two, and stalls, over and over, so the
// recording is seconds a minute. A frame lately must not keep clearing the "no video" clock.
void test_r_substream_recorder::test_a_smaller_stream_that_gives_a_frame_per_connect_is_left_for_main()
{
    const int64_t SEC = 1000;
    r_sub_record_governor g;
    int64_t t = 5000 * SEC;
    bool away = false;
    // A pass every 2 s; each 30 s cycle the stream is up for the first 4 s (a recent frame), then silent until the
    // next connect.
    for(int64_t s = 0; s < 10 * 60 && !away; s += 2, t += 2 * SEC)
    {
        const bool recent_frame = (s % 30) < 4;
        if(!g.pass("cam", true, recent_frame, t))
            away = true;
    }
    RTF_ASSERT(away);
    // About two minutes after the stream last gave a steady picture (never, here), not at once and not never.
    RTF_ASSERT(g.away("cam", t - 2 * SEC));
    RTF_ASSERT(t - 5000 * SEC <= 3 * 60 * SEC);

    // The same stream is fine when it does deliver without a gap: one stretch of frames, as a good camera gives.
    r_sub_record_governor ok;
    int64_t u = 9000 * SEC;
    for(int i = 0; i < 600; ++i, u += 2 * SEC)
        RTF_ASSERT(ok.pass("cam", true, true, u));
    RTF_ASSERT(!ok.away("cam", u));

    // And one that gaps for a moment (a hiccup) while it has been steady stays.
    for(int i = 0; i < 30; ++i, u += 2 * SEC)
        RTF_ASSERT(ok.pass("cam", true, i % 15 != 0, u));
    RTF_ASSERT(!ok.away("cam", u));
}

// Said once a smaller stream that is wanted hasn't been recorded for a while, and only while the main one is recorded.
void test_r_substream_recorder::test_a_missing_smaller_stream_is_said()
{
    const int64_t wait = SUBSTREAM_MISSING_MS;
    r_substream_absence a;
    RTF_ASSERT(a.note("gate", 0).empty());

    // From the first pass it was missing on, however many follow.
    a.pass("gate", true, true, false, 1000);
    a.pass("gate", true, true, false, 1000 + wait / 2);
    RTF_ASSERT(a.note("gate", 1000 + wait - 1).empty());
    RTF_ASSERT(a.note("gate", 1000 + wait).find("smaller stream isn't being recorded") != string::npos);
    RTF_ASSERT(a.note("door", 1000 + wait).empty());

    // Recorded again: nothing to say, and the next gap counts from its own start.
    a.pass("gate", true, true, true, 1000 + wait);
    RTF_ASSERT(a.note("gate", 1000 + 2 * wait).empty());
    a.pass("gate", true, true, false, 1000 + 2 * wait);
    RTF_ASSERT(a.note("gate", 1000 + 3 * wait - 1).empty());
    RTF_ASSERT(!a.note("gate", 1000 + 3 * wait).empty());

    // Not while the camera itself is away, which its own status says, nor once the smaller stream isn't wanted.
    a.pass("gate", true, false, false, 1000 + 3 * wait);
    RTF_ASSERT(a.note("gate", 1000 + 5 * wait).empty());
    a.pass("gate", true, true, false, 1000 + 5 * wait);
    a.pass("gate", false, true, false, 1000 + 5 * wait);
    RTF_ASSERT(a.note("gate", 1000 + 7 * wait).empty());

    // A camera that's no longer recorded is forgotten; the others aren't.
    a.pass("gate", true, true, false, 0);
    a.pass("door", true, true, false, 0);
    a.keep({"door"});
    RTF_ASSERT(a.note("gate", wait).empty() && !a.note("door", wait).empty());
}
