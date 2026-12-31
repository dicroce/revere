#include "test_r_reconnect_gap.h"
#include "r_vss/r_stream_keeper.h"
#include "r_vss/r_recording_context.h"
#include "r_disco/r_agent.h"
#include "r_disco/r_camera.h"
#include "r_disco/r_devices.h"
#include "r_storage/r_storage_file.h"
#include "r_fakey/r_fake_camera.h"
#include "r_utils/r_string_utils.h"
#include <gst/gst.h>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

using namespace r_vss;
using namespace std;
using namespace std::chrono;
namespace fs = std::filesystem;

REGISTER_TEST_FIXTURE(test_r_reconnect_gap);

namespace r_vss
{
struct r_stream_keeper_streams
{
    r_stream_keeper& sk;

    shared_ptr<r_recording_context> of(const string& id)
    {
        lock_guard<mutex> g(sk._streams_mutex);
        auto it = sk._streams.find(id);
        return it == sk._streams.end() ? nullptr : it->second;
    }
    // Something of the camera's that takes until `open` to close.
    void closes_when(const string& id, shared_ptr<atomic<bool>> open)
    {
        sk._teardowns.push(id, id, shared_ptr<void>(new int(0), [open](void* p) {
            while(!*open)
                this_thread::sleep_for(milliseconds(5));
            delete static_cast<int*>(p);
        }));
    }
    bool next_pass_is_soon() { return sk._restart_soon; }
};
}

namespace
{
const string TOP = "reconnect_gap";

bool _within(milliseconds limit, const function<bool()>& done)
{
    const auto until = steady_clock::now() + limit;
    while(!done())
    {
        if(steady_clock::now() > until)
            return false;
        this_thread::sleep_for(milliseconds(5));
    }
    return true;
}

// The H.264 encoder there is here, in software, with a key frame a second. Empty without one.
string _encoder()
{
    gst_init(nullptr, nullptr);
    for(const auto& e : {make_pair("x264enc", "x264enc key-int-max=15 bframes=0 speed-preset=ultrafast"), make_pair("openh264enc", "openh264enc gop-size=15")})
        if(auto f = gst_element_factory_find(e.first))
        {
            gst_object_unref(f);
            return e.second;
        }
    return string();
}

// A keeper that runs, and two simulated cameras on loopback it records.
struct recording_rig
{
    shared_ptr<r_fakey::r_fake_camera> source;
    thread serving;
    r_disco::r_devices devices {TOP};
    r_disco::r_agent agent {TOP};
    unique_ptr<r_stream_keeper> sk;
    unique_ptr<r_stream_keeper_streams> streams;

    recording_rig()
    {
        source = make_shared<r_fakey::r_fake_camera>(
            "/main",
            "( videotestsrc is-live=true pattern=ball ! video/x-raw,width=320,height=240,framerate=15/1 ! "
            + _encoder() + " ! video/x-h264,profile=constrained-baseline ! "
            "rtph264pay name=pay0 pt=96 config-interval=-1 )",
            0);
        serving = thread([s = source]() { s->start(); });
        while(source->bound_port() < 0)
            this_thread::sleep_for(milliseconds(10));
        devices.start();
        for(const string id : {"garage", "yard"})
        {
            r_disco::r_camera c;
            c.id = id;
            c.state = "assigned";
            c.camera_name.set_value(id);
            c.rtsp_url.set_value(r_utils::r_string_utils::format("rtsp://127.0.0.1:%d/main", source->bound_port()));
            c.record_file_path.set_value((fs::absolute(TOP) / (id + ".nts")).string());
            c.do_motion_detection.set_value(false);
            r_storage::r_storage_file::allocate(c.record_file_path.value(), 65536, 20);
            devices.save_camera(c);
        }
        sk = make_unique<r_stream_keeper>(devices, agent, TOP, RTF_NEXT_PORT());
        streams = make_unique<r_stream_keeper_streams>(r_stream_keeper_streams {*sk});
        sk->start();
    }
    ~recording_rig()
    {
        sk->stop();
        sk.reset();
        devices.stop();
        source->quit();
        serving.join();
    }
    bool records(const string& id)
    {
        return _within(seconds(20), [&]() { auto rc = streams->of(id); return rc && rc->receiving_video(); });
    }
    // Its stream dies, and the keeper has taken it out.
    bool dies(const string& id)
    {
        auto rc = streams->of(id);
        const auto was = rc.get();
        rc->drop();
        rc.reset();   // the queue waits for this one too
        return _within(seconds(5), [&]() { return streams->of(id).get() != was; });
    }
    bool starts_within(const string& id, milliseconds limit)
    {
        return _within(limit, [&]() { return streams->of(id) != nullptr; });
    }
};
}

void test_r_reconnect_gap::setup()
{
    fs::remove_all(TOP);
    fs::create_directories(TOP);
}

void test_r_reconnect_gap::teardown()
{
    fs::remove_all(TOP);
}

// Closing takes 400 ms. The keeper's usual pass comes 2 s after the one that took the stream out.
void test_r_reconnect_gap::test_a_dead_stream_starts_again_as_soon_as_it_has_closed()
{
    if(_encoder().empty())
        RTF_SKIP("no H.264 encoder");
    recording_rig rig;
    RTF_ASSERT(rig.records("garage"));
    auto open = make_shared<atomic<bool>>(false);
    rig.streams->closes_when("garage", open);
    RTF_ASSERT(rig.dies("garage"));
    this_thread::sleep_for(milliseconds(400));
    RTF_ASSERT(!rig.streams->of("garage"));   // not beside its old recording
    *open = true;
    RTF_ASSERT(rig.starts_within("garage", milliseconds(1200)));
    RTF_ASSERT(rig.records("garage"));
    RTF_ASSERT(_within(seconds(5), [&]() { return !rig.streams->next_pass_is_soon(); }));
}

// A picture being made from its last key frame holds the old recording for a moment.
void test_r_reconnect_gap::test_one_held_by_something_else_starts_again_soon_too()
{
    if(_encoder().empty())
        RTF_SKIP("no H.264 encoder");
    recording_rig rig;
    RTF_ASSERT(rig.records("garage"));
    auto held = rig.streams->of("garage");
    held->drop();
    RTF_ASSERT(_within(seconds(5), [&]() { return !rig.streams->of("garage"); }));
    this_thread::sleep_for(milliseconds(50));
    held.reset();
    RTF_ASSERT(rig.starts_within("garage", milliseconds(1500)));
    RTF_ASSERT(rig.records("garage"));
}

void test_r_reconnect_gap::test_one_that_is_stuck_holds_up_nothing()
{
    if(_encoder().empty())
        RTF_SKIP("no H.264 encoder");
    recording_rig rig;
    RTF_ASSERT(rig.records("garage") && rig.records("yard"));
    auto open = make_shared<atomic<bool>>(false);
    rig.streams->closes_when("garage", open);
    RTF_ASSERT(rig.dies("garage"));
    RTF_ASSERT(_within(seconds(3), [&]() { return rig.streams->next_pass_is_soon(); }));

    // Another camera's reconnect isn't held up.
    RTF_ASSERT(rig.dies("yard"));
    RTF_ASSERT(rig.starts_within("yard", milliseconds(1500)));

    // The quick passes end, and stay ended.
    RTF_ASSERT(_within(seconds(10), [&]() { return !rig.streams->next_pass_is_soon(); }));
    RTF_ASSERT(!_within(seconds(5), [&]() { return rig.streams->next_pass_is_soon(); }));
    RTF_ASSERT(!rig.streams->of("garage"));

    *open = true;
    RTF_ASSERT(rig.starts_within("garage", seconds(4)));
}

// A camera that streams for only seconds, twice in a row, is tried again after 2 s (r_restart_backoff), however soon the
// passes come.
void test_r_reconnect_gap::test_a_deliberate_wait_stays_as_long()
{
    if(_encoder().empty())
        RTF_SKIP("no H.264 encoder");
    recording_rig rig;
    RTF_ASSERT(rig.records("garage"));
    RTF_ASSERT(rig.dies("garage"));
    RTF_ASSERT(rig.records("garage"));

    auto open = make_shared<atomic<bool>>(false);
    rig.streams->closes_when("garage", open);
    RTF_ASSERT(rig.dies("garage"));
    const auto ended = steady_clock::now();
    this_thread::sleep_for(milliseconds(300));
    *open = true;
    RTF_ASSERT(rig.starts_within("garage", seconds(6)));
    RTF_ASSERT(steady_clock::now() - ended > milliseconds(1800));
}
