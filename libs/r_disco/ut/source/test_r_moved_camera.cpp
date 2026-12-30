#include <string>
#include <vector>
#include "test_r_moved_camera.h"
#include "r_disco/r_agent.h"
#include "r_disco/r_devices.h"
#include "r_disco/r_camera_move.h"
#include "r_disco/r_substream.h"
#include "r_utils/r_file.h"
#include "r_utils/r_socket.h"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <stdexcept>
#include <thread>

using namespace std;
using namespace r_utils;
using namespace r_disco;

REGISTER_TEST_FIXTURE(test_r_moved_camera);

namespace
{
const string OWN_MAC = "aa:bb:cc:00:00:01";
const string OTHER_MAC = "0c:cd:d0:03:7b:d9";

r_nullable<string> _s(const string& v) { r_nullable<string> n; n.set_value(v); return n; }

r_stream_config _heard(const string& ipv4)
{
    r_stream_config sc;
    sc.id = "garage";
    sc.ipv4.set_value(ipv4);
    sc.port.set_value(80);
    sc.xaddrs.set_value("/onvif/device_service");
    return sc;
}

// An agent with one added camera, "garage", at 10.0.0.101; a host that writes what the agent passes on, as r_devices
// does; and a network of which it's said what MAC is at each address, and whether the camera answers when asked.
struct moved_fixture
{
    string dir;
    mutable mutex m;                    // the agent asks a camera on a thread of its own
    r_camera camera;
    map<string, string> macs;
    vector<string> alerts;
    vector<string> asked;               // the address of each question
    vector<string> profiles;            // ... and the profile asked for
    r_nullable<string> recorded {"main"};   // the profile it is recorded from, when that isn't stored; null: not clear
    int looked_for {0};                 // times that was looked for
    function<void(r_stream_config&)> answer;
    int64_t now_ms {1'800'000'000'000LL};
    r_agent agent;

    static string _make_dir()
    {
        static int n = 0;
        auto d = (filesystem::temp_directory_path() / ("r_disco_moved_camera_" + to_string(++n))).string();
        filesystem::remove_all(d);
        return d;
    }

    moved_fixture() : dir(_make_dir()), agent(dir)
    {
        camera.id = "garage";
        camera.state = "assigned";
        camera.ipv4.set_value("10.0.0.101");
        camera.onvif_port.set_value(80);
        camera.xaddrs.set_value("/onvif/device_service");
        camera.rtsp_url.set_value("rtsp://10.0.0.101:554/stream1");
        camera.sub_rtsp_url.set_value("rtsp://10.0.0.101:554/stream2");
        camera.video_codec.set_value("H264");
        camera.mac.set_value(OWN_MAC);

        agent.set_camera_lookup_cb([this](const string& id){
            lock_guard<mutex> g(m);
            r_nullable<r_camera> c;
            if(id == camera.id)
                c.set_value(camera);
            return c;
        });
        agent.set_stream_change_cb([this](const vector<pair<r_stream_config, string>>& changed){
            lock_guard<mutex> g(m);
            for(auto& [sc, hash] : changed)
            {
                camera.ipv4 = sc.ipv4;
                camera.onvif_port = sc.port;
                camera.xaddrs = sc.xaddrs;
                if(!sc.rtsp_url.is_null())
                    camera.rtsp_url = sc.rtsp_url;
                camera.stream_config_hash = hash;
            }
        });
        agent.set_save_camera_cb([this](const r_camera& c){ lock_guard<mutex> g(m); camera = c; });
        agent.set_camera_alert_cb([this](const string&, const string& message){ lock_guard<mutex> g(m); alerts.push_back(message); });
        agent.set_assigned_cameras_cb([this](){ lock_guard<mutex> g(m); return camera.state == "assigned" ? vector<r_camera>{camera} : vector<r_camera>(); });
        agent.set_mac_lookup([this](const string& ipv4, int){ lock_guard<mutex> g(m); auto it = macs.find(ipv4); return it == macs.end() ? r_nullable<string>() : _s(it->second); });
        agent.set_clock_ms([this](){ return now_ms; });
        agent.set_find_profile([this](const r_camera&){ lock_guard<mutex> g(m); ++looked_for; return recorded; });
        agent.set_interrogate([this](r_stream_config& sc, const r_nullable<string>&, const r_nullable<string>&, const string& profile){
            function<void(r_stream_config&)> a;
            {
                lock_guard<mutex> g(m);
                asked.push_back(sc.ipv4.value());
                profiles.push_back(profile);
                a = answer;
            }
            if(!a)
                throw runtime_error("the camera doesn't answer");
            a(sc);
        });
    }

    ~moved_fixture() { agent.stop(); filesystem::remove_all(dir); }

    int questions() const { lock_guard<mutex> g(m); return (int)asked.size(); }
    r_camera stored() const { lock_guard<mutex> g(m); return camera; }
    void answers_with(function<void(r_stream_config&)> a) { lock_guard<mutex> g(m); answer = std::move(a); }

    // One discovery pass that hears the camera at ipv4, and what it asked in the background.
    void pass(const string& ipv4)
    {
        agent.take_pass({_heard(ipv4)});
        agent.wait_for_questions();
    }
    // The next pass is this much later.
    void later(int seconds = 60) { now_ms += (int64_t)seconds * 1000; }
};

// Whether someone connects within ten seconds.
bool _connected(const r_raw_socket& listening)
{
    uint64_t millis = 10000;
    return listening.wait_till_recv_wont_block(millis);
}

void _stream_at(r_stream_config& sc, const string& url)
{
    sc.rtsp_url.set_value(url);
    sc.video_codec.set_value("H264");
}
}

// Windows needs WSAStartup before any socket call.
void test_r_moved_camera::setup()
{
    r_raw_socket::socket_startup();
    if(r_fs::file_exists("top_dir"))
        filesystem::remove_all("top_dir");
    r_fs::mkdir("top_dir");
    r_fs::mkdir("top_dir" + PATH_SLASH + "config");
    r_fs::mkdir("top_dir" + PATH_SLASH + "db");
}

void test_r_moved_camera::teardown()
{
    r_raw_socket::socket_cleanup();
    filesystem::remove_all("top_dir");
}

// The camera records at its new address at once, whether or not it can be asked for its stream there: nothing is left
// that names the old address, which another device may have by now.
void test_r_moved_camera::test_the_stream_addresses_move_with_the_camera()
{
    for(const string to : {"10.0.0.50", "10.0.0.10"})        // the second is how the old address begins
    {
        moved_fixture f;
        f.macs = {{to, OWN_MAC}};
        f.pass(to);
        auto c = f.stored();
        RTF_ASSERT(c.ipv4.value() == to);
        RTF_ASSERT(c.rtsp_url.value() == "rtsp://" + to + ":554/stream1");
        RTF_ASSERT(c.sub_rtsp_url.value() == "rtsp://" + to + ":554/stream2");
        // And the camera is asked all the same: its stream may have another path now.
        RTF_ASSERT(f.questions() == 1);
    }
    // Only the host moves: the login, the port and the rest stay. One that names another host is left as it is.
    {
        moved_fixture f;
        f.camera.rtsp_url.set_value("rtsp://admin:p@ss@10.0.0.101:8554/live?channel=1&ip=10.0.0.101");
        f.camera.sub_rtsp_url.set_value("rtsp://recorder.local:8554/garage");
        f.macs = {{"10.0.0.50", OWN_MAC}};
        f.pass("10.0.0.50");
        RTF_ASSERT(f.stored().rtsp_url.value() == "rtsp://admin:p@ss@10.0.0.50:8554/live?channel=1&ip=10.0.0.101");
        RTF_ASSERT(f.stored().sub_rtsp_url.value() == "rtsp://recorder.local:8554/garage");
    }
    // A move that waits for a person changes nothing.
    {
        moved_fixture f;
        f.macs = {{"10.0.0.50", OTHER_MAC}};
        f.pass("10.0.0.50");
        RTF_ASSERT(f.stored().ipv4.value() == "10.0.0.101" && f.stored().rtsp_url.value() == "rtsp://10.0.0.101:554/stream1");
        RTF_ASSERT(f.questions() == 0);
    }
}

// A camera that is still starting when it's found: later passes ask again, until it has answered, and then no more.
void test_r_moved_camera::test_a_camera_that_does_not_answer_yet_is_asked_again()
{
    moved_fixture f;
    f.macs = {{"10.0.0.50", OWN_MAC}};
    f.pass("10.0.0.50");
    RTF_ASSERT(f.questions() == 1);
    f.pass("10.0.0.50");
    RTF_ASSERT(f.questions() == 1);          // not at once: a second later at the earliest
    // Nor always a second later: 2 s, then 4 s.
    f.later(1);
    f.pass("10.0.0.50");
    RTF_ASSERT(f.questions() == 2);
    f.later(1);
    f.pass("10.0.0.50");
    RTF_ASSERT(f.questions() == 2);
    f.later(1);
    f.pass("10.0.0.50");
    RTF_ASSERT(f.questions() == 3);
    f.later();
    f.pass("10.0.0.50");
    RTF_ASSERT(f.questions() == 4);
    // Four times without an answer, and it records all the same: no alert, which would stop it.
    RTF_ASSERT(f.alerts.empty());

    f.answers_with([](r_stream_config& sc){ _stream_at(sc, "rtsp://10.0.0.50:554/new_path"); });
    f.later();
    f.pass("10.0.0.50");
    RTF_ASSERT(f.questions() == 5);
    RTF_ASSERT(f.stored().rtsp_url.value() == "rtsp://10.0.0.50:554/new_path");

    f.later();
    f.pass("10.0.0.50");
    RTF_ASSERT(f.questions() == 5);
    for(auto& a : f.alerts)
        RTF_ASSERT(a.empty());
}

// One that moved before this, and whose stream address still names where it was.
void test_r_moved_camera::test_a_stream_address_that_names_another_host_is_asked_for()
{
    {
        moved_fixture f;
        f.camera.ipv4.set_value("10.0.0.10");       // how the address in the stream's begins
        f.answers_with([](r_stream_config& sc){ _stream_at(sc, "rtsp://10.0.0.10:554/stream1"); });
        f.pass("10.0.0.10");
        RTF_ASSERT(f.questions() == 1 && f.stored().rtsp_url.value() == "rtsp://10.0.0.10:554/stream1");
    }
    // A camera whose stream really is at another host is asked once, not at every pass.
    {
        moved_fixture f;
        f.camera.rtsp_url.set_value("rtsp://recorder.local:554/garage");
        f.answers_with([](r_stream_config& sc){ _stream_at(sc, "rtsp://recorder.local:554/garage"); });
        f.pass("10.0.0.101");
        RTF_ASSERT(f.questions() == 1);
        f.later();
        f.pass("10.0.0.101");
        f.later();
        f.pass("10.0.0.101");
        RTF_ASSERT(f.questions() == 1);
    }
    // And one whose stream is where the camera is, never.
    {
        moved_fixture f;
        f.pass("10.0.0.101");
        RTF_ASSERT(f.questions() == 0);
    }
}

// Asked only where the camera is stored, only when it was heard there, and not while a different device answers there.
void test_r_moved_camera::test_only_a_camera_at_its_own_address_is_asked()
{
    moved_fixture f;
    f.camera.rtsp_url.set_value("rtsp://10.0.0.7:554/stream1");
    f.agent.ask_for_stream_addresses({});
    f.agent.ask_for_stream_addresses({_heard("10.0.0.50")});
    // At its address, but at a port or a path that waits for a person's answer.
    for(const bool port : {true, false})
    {
        auto sc = _heard("10.0.0.101");
        if(port)
            sc.port.set_value(8000);
        else
            sc.xaddrs.set_value("/other/service");
        f.agent.ask_for_stream_addresses({sc});
    }
    f.agent.wait_for_questions();
    RTF_ASSERT(f.questions() == 0);

    f.macs = {{"10.0.0.101", OTHER_MAC}};
    f.agent.check_stored_addresses();
    RTF_ASSERT(f.agent.is_address_held("garage"));
    f.agent.ask_for_stream_addresses({_heard("10.0.0.101")});
    f.agent.wait_for_questions();
    RTF_ASSERT(f.questions() == 0);

    // The camera is back: asked at the same pass.
    f.macs = {{"10.0.0.101", OWN_MAC}};
    f.now_ms += 2 * 60 * 1000;
    f.agent.check_stored_addresses();
    f.agent.ask_for_stream_addresses({_heard("10.0.0.101")});
    f.agent.wait_for_questions();
    RTF_ASSERT(f.questions() == 1 && f.asked[0] == "10.0.0.101");
}

// Asking takes a while. What a person changed meanwhile stays, and a camera removed meanwhile stays removed.
void test_r_moved_camera::test_an_answer_keeps_what_was_changed_meanwhile()
{
    {
        moved_fixture f;
        f.camera.rtsp_url.set_value("rtsp://10.0.0.7:554/stream1");
        f.answers_with([&f](r_stream_config& sc){
            lock_guard<mutex> g(f.m);
            f.camera.friendly_name.set_value("Side gate");
            _stream_at(sc, "rtsp://10.0.0.101:554/stream1");
        });
        f.pass("10.0.0.101");
        RTF_ASSERT(f.stored().rtsp_url.value() == "rtsp://10.0.0.101:554/stream1");
        RTF_ASSERT(!f.stored().friendly_name.is_null() && f.stored().friendly_name.value() == "Side gate");
    }
    {
        moved_fixture f;
        f.camera.rtsp_url.set_value("rtsp://10.0.0.7:554/stream1");
        f.answers_with([&f](r_stream_config& sc){
            lock_guard<mutex> g(f.m);
            f.camera.state = "discovered";
            _stream_at(sc, "rtsp://10.0.0.101:554/stream1");
        });
        f.pass("10.0.0.101");
        RTF_ASSERT(f.questions() == 1 && f.stored().state == "discovered");
        RTF_ASSERT(f.stored().rtsp_url.value() == "rtsp://10.0.0.7:554/stream1");
    }
    // Another smaller stream chosen meanwhile, or another use of the same one.
    {
        moved_fixture f;
        f.camera.rtsp_url.set_value("rtsp://10.0.0.7:554/stream1");
        f.answers_with([&f](r_stream_config& sc){
            lock_guard<mutex> g(f.m);
            f.camera.sub_mode.set_value("off");
            f.camera.sub_rtsp_url.clear();
            _stream_at(sc, "rtsp://10.0.0.101:554/stream1");
        });
        f.pass("10.0.0.101");
        RTF_ASSERT(f.stored().rtsp_url.value() == "rtsp://10.0.0.101:554/stream1");
        RTF_ASSERT(f.stored().sub_mode.value() == "off" && f.stored().sub_rtsp_url.is_null());
    }
    {
        moved_fixture f;
        f.camera.rtsp_url.set_value("rtsp://10.0.0.7:554/stream1");
        f.camera.sub_mode.set_value("on");
        f.camera.sub_status.set_value("ok");
        RTF_ASSERT(substream_on(f.camera));
        f.answers_with([&f](r_stream_config& sc){
            lock_guard<mutex> g(f.m);
            f.camera.sub_analysis.set_value(1);
            _stream_at(sc, "rtsp://10.0.0.101:554/stream1");
        });
        f.pass("10.0.0.101");
        RTF_ASSERT(f.stored().rtsp_url.value() == "rtsp://10.0.0.101:554/stream1");
        RTF_ASSERT(!f.stored().sub_analysis.is_null() && f.stored().sub_analysis.value() == 1);
    }
}

// Asked after everything else a pass does: an answer that comes at once, and isn't used, would bring a second question in
// the same pass, and the check of the address may still hold the camera.
void test_r_moved_camera::test_a_followed_camera_is_asked_once_at_the_end_of_the_pass()
{
    {
        moved_fixture f;
        int looks = 0, early = 0;
        f.agent.set_mac_lookup([&](const string&, int){
            if(++looks > 1)     // the check of the address it was just followed to
            {
                this_thread::sleep_for(chrono::milliseconds(100));
                early += f.questions();
            }
            return _s(OWN_MAC);
        });
        f.answers_with([](r_stream_config& sc){ _stream_at(sc, "rtsp://10.0.0.50:554/stream1"); });
        f.pass("10.0.0.50");
        RTF_ASSERT(looks > 1 && early == 0 && f.questions() == 1);
    }
    // Its MAC address can't be read at first, so the move waits. Followed at a pass that doesn't hear it, or confirmed by a
    // person: asked too.
    for(const bool confirmed : {false, true})
    {
        moved_fixture f;
        f.answers_with([](r_stream_config& sc){ _stream_at(sc, "rtsp://10.0.0.50:554/new_path"); });
        f.pass("10.0.0.50");
        RTF_ASSERT(f.questions() == 0 && f.stored().ipv4.value() == "10.0.0.101");
        if(confirmed)
            RTF_ASSERT(f.agent.confirm_camera_move("garage"));
        else
        {
            f.macs = {{"10.0.0.50", OWN_MAC}};
            f.agent.take_pass({});
        }
        f.agent.wait_for_questions();
        RTF_ASSERT(f.questions() == 1 && f.stored().rtsp_url.value() == "rtsp://10.0.0.50:554/new_path");
    }
}

// The camera was removed, held, moved again or set to another profile while it was asked: no alert, nothing saved, and
// the question isn't over.
void test_r_moved_camera::test_an_answer_that_no_longer_applies_is_not_used()
{
    for(const string what : {"removed", "moved again", "another profile", "held"})
    {
        moved_fixture f;
        f.macs = {{"10.0.0.50", OWN_MAC}, {"10.0.0.51", OWN_MAC}};
        f.answers_with([&f, what](r_stream_config& sc){
            if(what == "held")
            {
                {
                    lock_guard<mutex> g(f.m);
                    f.macs["10.0.0.50"] = OTHER_MAC;
                }
                f.later(6 * 60);
                f.agent.check_stored_addresses();
            }
            lock_guard<mutex> g(f.m);
            if(what == "removed")
                f.camera.state = "discovered";
            if(what == "moved again")
            {
                f.camera.ipv4.set_value("10.0.0.51");
                f.camera.rtsp_url.set_value("rtsp://10.0.0.51:554/stream1");
            }
            if(what == "another profile")
                f.camera.onvif_profile_token.set_value("profile_2");
            // Not the video the camera was added with: said of a camera it still applies to, an alert stops it.
            _stream_at(sc, "rtsp://10.0.0.50:554/unused");
            sc.video_codec.set_value("H265");
        });
        f.pass("10.0.0.50");
        RTF_ASSERT(f.questions() == 1);
        RTF_ASSERT(f.agent.is_address_held("garage") == (what == "held"));
        RTF_ASSERT(f.alerts.empty());
        RTF_ASSERT(f.stored().rtsp_url.value().find("unused") == string::npos);

        // Asked again at the next pass, unless it's gone or held.
        const string at = f.stored().ipv4.value();
        f.answers_with([at](r_stream_config& sc){ _stream_at(sc, "rtsp://" + at + ":554/new_path"); });
        f.pass(at);
        const bool again = what == "moved again" || what == "another profile";
        RTF_ASSERT(f.questions() == (again ? 2 : 1));
        RTF_ASSERT((f.stored().rtsp_url.value() == "rtsp://" + at + ":554/new_path") == again);
        // Answered where it is now: that's the end of it.
        f.later();
        f.pass(at);
        RTF_ASSERT(f.questions() == (again ? 2 : 1));
    }
    // Removed or changed after it answered, before the answer is saved. (The smaller stream is asked about in between.)
    for(const string what : {"removed", "moved again"})
    {
        moved_fixture f;
        f.macs = {{"10.0.0.50", OWN_MAC}};
        int looks = -1;     // since the answer
        f.agent.set_camera_lookup_cb([&](const string&){
            lock_guard<mutex> g(f.m);
            if(looks >= 0 && ++looks == 2)
            {
                if(what == "removed")
                    f.camera.state = "discovered";
                else
                    f.camera.ipv4.set_value("10.0.0.51");
            }
            r_nullable<r_camera> c;
            c.set_value(f.camera);
            return c;
        });
        f.answers_with([&](r_stream_config& sc){ lock_guard<mutex> g(f.m); _stream_at(sc, "rtsp://10.0.0.50:554/unused"); looks = 0; });
        f.pass("10.0.0.50");
        RTF_ASSERT(f.questions() == 1 && looks == 2 && f.alerts.empty());
        RTF_ASSERT(f.stored().rtsp_url.value() == "rtsp://10.0.0.50:554/stream1");
    }
    // One it does apply to gets the alert.
    moved_fixture f;
    f.macs = {{"10.0.0.50", OWN_MAC}};
    f.answers_with([](r_stream_config& sc){ _stream_at(sc, "rtsp://10.0.0.50:554/stream1"); sc.video_codec.set_value("H265"); });
    f.pass("10.0.0.50");
    RTF_ASSERT(f.alerts.size() == 1 && !f.alerts[0].empty());
}

// Followed to an address where it hasn't answered, then removed, and added again where it is by then: nothing is left to
// ask it.
void test_r_moved_camera::test_a_removed_camera_isnt_asked_for_its_last_move()
{
    moved_fixture f;
    f.macs = {{"10.0.0.50", OWN_MAC}};
    f.pass("10.0.0.50");
    RTF_ASSERT(f.questions() == 1);     // no answer
    f.agent.forget("garage");
    f.camera.ipv4.set_value("10.0.0.51");
    f.camera.rtsp_url.set_value("rtsp://10.0.0.51:554/stream1");
    f.answers_with([](r_stream_config& sc){ _stream_at(sc, "rtsp://10.0.0.51:554/stream1"); });
    for(int i = 0; i < 3; ++i)
    {
        f.later();
        f.pass("10.0.0.51");
    }
    RTF_ASSERT(f.questions() == 1);
}

// A camera added through the web page or the app before its profile was stored: it's asked for the stream it is recorded
// from, not for the largest, and that is stored from then on.
void test_r_moved_camera::test_a_camera_is_asked_for_the_stream_it_is_recorded_from()
{
    {
        moved_fixture f;
        f.macs = {{"10.0.0.50", OWN_MAC}, {"10.0.0.51", OWN_MAC}};
        f.recorded = _s("mid");
        f.answers_with([](r_stream_config& sc){ _stream_at(sc, "rtsp://" + sc.ipv4.value() + ":554/mid"); });
        f.pass("10.0.0.50");
        RTF_ASSERT(f.profiles == vector<string>{"mid"});
        RTF_ASSERT(f.stored().rtsp_url.value() == "rtsp://10.0.0.50:554/mid" && f.stored().onvif_profile_token.value() == "mid");
        // Stored now: not looked for again.
        f.later();
        f.pass("10.0.0.51");
        RTF_ASSERT(f.looked_for == 1 && (f.profiles == vector<string>{"mid", "mid"}));
    }
    // Not clear which: it stays as it is, without a notice when its video arrives, and isn't asked at every pass.
    for(const bool arrives : {true, false})
    {
        moved_fixture f;
        f.macs = {{"10.0.0.50", OWN_MAC}};
        f.agent.set_receiving_video_cb([arrives](const string&){ return arrives; });
        f.recorded.clear();
        f.answers_with([](r_stream_config& sc){ _stream_at(sc, "rtsp://10.0.0.50:554/largest"); sc.video_codec.set_value("H265"); });
        f.pass("10.0.0.50");
        RTF_ASSERT(f.looked_for == 1 && f.alerts.empty());
        for(int i = 0; i < 7; ++i)
        {
            f.later();
            f.pass("10.0.0.50");
        }
        RTF_ASSERT(f.looked_for == (arrives ? 2 : 6) && f.questions() == 0 && f.alerts.size() == (arrives ? 0 : 1));
        RTF_ASSERT(f.stored().rtsp_url.value() == "rtsp://10.0.0.50:554/stream1" && f.stored().onvif_profile_token.is_null());
    }
    // The stored one is gone from the camera, which gave another one's stream.
    for(const bool arrives : {true, false})
    {
        moved_fixture f;
        f.macs = {{"10.0.0.50", OWN_MAC}};
        f.agent.set_receiving_video_cb([arrives](const string&){ return arrives; });
        f.camera.onvif_profile_token.set_value("deleted");
        f.answers_with([](r_stream_config& sc){ _stream_at(sc, "rtsp://10.0.0.50:554/first"); sc.onvif_profile_token.set_value("first"); });
        f.pass("10.0.0.50");
        RTF_ASSERT(f.alerts.empty());
        f.later(5 * 60);
        f.pass("10.0.0.50");
        RTF_ASSERT((f.profiles == vector<string>{"deleted", "deleted"}) && f.looked_for == 0 && f.alerts.size() == (arrives ? 0 : 1));
        RTF_ASSERT(f.stored().rtsp_url.value() == "rtsp://10.0.0.50:554/stream1" && f.stored().onvif_profile_token.value() == "deleted");
    }
}

// A notice stops a camera. One whose answer doesn't fit what's stored gets it only when its video hasn't arrived within
// five minutes either.
void test_r_moved_camera::test_a_camera_whose_video_arrives_gets_no_notice()
{
    // Minutes until its video arrives, at the look of that minute; 0: at once, 9: too late.
    for(const int arrives : {0, 1, 2, 4, 9})
    {
        moved_fixture f;
        f.macs = {{"10.0.0.50", OWN_MAC}};
        int minute = 0;
        f.agent.set_receiving_video_cb([&](const string&){ return minute >= arrives; });
        f.answers_with([](r_stream_config& sc){ _stream_at(sc, "rtsp://10.0.0.50:554/stream1"); sc.audio_codec.set_value("AAC"); });
        f.pass("10.0.0.50");
        RTF_ASSERT(f.questions() == 1 && f.alerts.empty());     // just moved: that may be the last of the old address
        for(minute = 1; minute <= 7; ++minute)
        {
            f.later();
            f.pass("10.0.0.50");
            RTF_ASSERT(f.alerts.size() == (arrives == 9 && minute >= 5 ? 1 : 0));
        }
        // Asked until its video arrived or the notice came, and not again.
        RTF_ASSERT(f.questions() == 1 + (arrives == 9 ? 5 : max(1, arrives)));
        RTF_ASSERT(f.stored().audio_codec.is_null());
    }
    // It moved again meanwhile: it gets its time at the new address too.
    moved_fixture f;
    f.macs = {{"10.0.0.50", OWN_MAC}, {"10.0.0.51", OWN_MAC}};
    f.agent.set_receiving_video_cb([](const string&){ return false; });
    f.answers_with([](r_stream_config& sc){ _stream_at(sc, "rtsp://" + sc.ipv4.value() + ":554/stream1"); sc.audio_codec.set_value("AAC"); });
    for(const char* at : {"10.0.0.50", "10.0.0.51"})
        for(int i = 0; i < 4; ++i)
        {
            f.pass(at);
            f.later();
            RTF_ASSERT(f.stored().ipv4.value() == at && f.alerts.empty());
        }
    f.later();
    f.pass("10.0.0.51");
    RTF_ASSERT(f.questions() == 9 && f.alerts.size() == 1);
}

// What a camera is asked when it's added goes into its row together, the profile with the stream's address. What a
// discovery hears later names neither, and changes neither.
void test_r_moved_camera::test_the_profile_is_stored_with_its_stream_address()
{
    r_devices devices("top_dir");
    devices.start();
    auto sc = _heard("10.0.0.5");
    sc.rtsp_url.set_value("rtsp://10.0.0.5:554/mid");
    sc.onvif_profile_token.set_value("mid");
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    RTF_ASSERT(devices.get_camera_by_id("garage").value().onvif_profile_token.value() == "mid");
    auto heard = _heard("10.0.0.6");
    devices.insert_or_update_devices({{heard, hash_stream_config(heard)}});
    auto camera = devices.get_camera_by_id("garage").value();
    RTF_ASSERT(camera.ipv4.value() == "10.0.0.6" && camera.onvif_profile_token.value() == "mid" && camera.rtsp_url.value() == "rtsp://10.0.0.5:554/mid");
    // Another one chosen before it's added.
    sc.rtsp_url.set_value("rtsp://10.0.0.5:554/large");
    sc.onvif_profile_token.set_value("large");
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    RTF_ASSERT(devices.get_camera_by_id("garage").value().onvif_profile_token.value() == "large");
    // Which profile it is doesn't make a device a changed one: the address of its stream does.
    auto same = sc;
    same.onvif_profile_token.clear();
    RTF_ASSERT(hash_stream_config(sc) == hash_stream_config(same));
    devices.stop();
}

// The question runs on a thread of its own, and uses the agent and the host: a stop waits until it's over, and one that
// waits for a camera is cut short.
void test_r_moved_camera::test_a_stop_waits_for_the_question_and_cuts_it_short()
{
    // Any question: it's over when stop() returns, and no other is asked.
    {
        moved_fixture f;
        atomic<bool> begun {false}, over {false};
        f.camera.rtsp_url.set_value("rtsp://10.0.0.7:554/stream1");
        f.answers_with([&](r_stream_config& sc){
            begun = true;
            this_thread::sleep_for(chrono::milliseconds(300));
            _stream_at(sc, "rtsp://10.0.0.101:554/stream1");
            over = true;
        });
        f.agent.take_pass({_heard("10.0.0.101")});
        for(int i = 0; i < 10000 && !begun; ++i)
            this_thread::sleep_for(chrono::milliseconds(1));
        RTF_ASSERT(begun);
        f.agent.stop();
        RTF_ASSERT(over);
        RTF_ASSERT(f.stored().rtsp_url.value() == "rtsp://10.0.0.101:554/stream1");

        f.camera.rtsp_url.set_value("rtsp://10.0.0.7:554/stream1");
        f.camera.ipv4.set_value("10.0.0.102");
        f.pass("10.0.0.102");
        RTF_ASSERT(f.questions() == 1);
    }
    // A camera that takes the connection and never answers: without the stop, that's a wait of many seconds, three times.
    {
        const int port = RTF_NEXT_PORT();
        r_raw_socket silent;
        silent.bind(port, "127.0.0.1");
        silent.listen();
        moved_fixture f;
        f.agent.set_interrogate({});
        f.camera.ipv4.set_value("127.0.0.1");
        f.camera.onvif_port.set_value(port);
        auto sc = _heard("127.0.0.1");
        sc.port.set_value(port);
        f.agent.ask_for_stream_addresses({sc});
        RTF_ASSERT(_connected(silent));
        r_raw_socket asked = silent.accept();      // the question is there
        const auto t0 = chrono::steady_clock::now();
        f.agent.stop();
        RTF_ASSERT(chrono::steady_clock::now() - t0 < chrono::seconds(2));
        RTF_ASSERT(f.stored().rtsp_url.value() == "rtsp://10.0.0.101:554/stream1");
    }
    // The same while it's asked for its smaller stream: what it said of the main one is kept, and it keeps the smaller.
    {
        const int port = RTF_NEXT_PORT();
        r_raw_socket silent;
        silent.bind(port, "127.0.0.1");
        silent.listen();
        moved_fixture f;
        f.camera.ipv4.set_value("127.0.0.1");
        f.camera.onvif_port.set_value(port);
        f.camera.sub_mode.set_value("on");
        f.camera.sub_status.set_value("ok");
        f.camera.sub_onvif_profile_token.set_value("sub");
        f.camera.sub_rtsp_url.set_value("rtsp://127.0.0.1:554/stream2");
        f.answers_with([](r_stream_config& sc){ _stream_at(sc, "rtsp://127.0.0.1:554/new_path"); });
        auto sc = _heard("127.0.0.1");
        sc.port.set_value(port);
        f.agent.ask_for_stream_addresses({sc});
        RTF_ASSERT(_connected(silent));
        r_raw_socket asked = silent.accept();
        const auto t0 = chrono::steady_clock::now();
        f.agent.stop();
        RTF_ASSERT(chrono::steady_clock::now() - t0 < chrono::seconds(6));   // up to 4 s for whether ONVIF answers there
        RTF_ASSERT(f.stored().rtsp_url.value() == "rtsp://127.0.0.1:554/new_path");
        RTF_ASSERT(substream_on(f.stored()) && f.stored().sub_rtsp_url.value() == "rtsp://127.0.0.1:554/stream2");
    }
}

// A person says where the camera is while the hardware address at its old one is read: that address is no longer its own.
void test_r_moved_camera::test_an_address_confirmed_during_the_check_is_not_held()
{
    moved_fixture f;
    f.agent.set_mac_lookup([&f](const string& ipv4, int){
        lock_guard<mutex> g(f.m);
        if(ipv4 == "10.0.0.101")
            f.camera.ipv4.set_value("10.0.0.50");
        return _s(ipv4 == "10.0.0.50" ? OWN_MAC : OTHER_MAC);
    });
    f.agent.check_stored_addresses();
    RTF_ASSERT(f.stored().ipv4.value() == "10.0.0.50");
    RTF_ASSERT(!f.agent.is_address_held("garage"));
}

// Another device took the camera's address while it was away; then the camera is found elsewhere.
void test_r_moved_camera::test_a_followed_move_ends_the_hold_of_the_old_address()
{
    moved_fixture f;
    f.macs = {{"10.0.0.101", OTHER_MAC}};
    f.agent.check_stored_addresses();
    RTF_ASSERT(f.agent.is_address_held("garage") && load_address_holds(f.dir).size() == 1);

    // Nor is a smaller stream looked for there, and the one it has stays.
    auto camera = f.stored();
    const auto choice = f.agent.find_camera_substream(camera, _s("user"), _s("password"), 0, 0);
    RTF_ASSERT(choice.reason == "a different device answers at the camera's address");
    RTF_ASSERT(camera.sub_rtsp_url.value() == f.stored().sub_rtsp_url.value());
    RTF_ASSERT_THROWS(f.agent.list_substream_candidates(camera, _s("user"), _s("password")), std::exception);

    f.macs["10.0.0.50"] = OWN_MAC;
    f.pass("10.0.0.50");
    RTF_ASSERT(!f.agent.is_address_held("garage") && load_address_holds(f.dir).empty());
    RTF_ASSERT(f.stored().rtsp_url.value() == "rtsp://10.0.0.50:554/stream1");
    RTF_ASSERT(f.questions() == 1 && f.asked[0] == "10.0.0.50");

    // The new address is watched like the old one was.
    f.macs["10.0.0.50"] = OTHER_MAC;
    f.now_ms += 6 * 60 * 1000;
    f.agent.check_stored_addresses();
    RTF_ASSERT(f.agent.is_address_held("garage"));
}

// A camera seen elsewhere with another MAC waits for a person's answer. It stays at its old address meanwhile, so that
// address is checked like any other camera's.
void test_r_moved_camera::test_the_old_address_is_checked_while_a_move_waits()
{
    moved_fixture f;
    f.macs = {{"10.0.0.50", OTHER_MAC}, {"10.0.0.101", OWN_MAC}};
    f.pass("10.0.0.50");
    RTF_ASSERT(f.agent.camera_moves().at("garage").status == "held");
    RTF_ASSERT(!f.agent.is_address_held("garage"));

    f.macs["10.0.0.101"] = "0c:cd:d0:03:7b:ee";
    f.now_ms += 6 * 60 * 1000;
    f.agent.check_stored_addresses();
    RTF_ASSERT(f.agent.is_address_held("garage"));
    RTF_ASSERT(f.agent.camera_moves().at("garage").status == "held");

    // The person says the camera is at the new address: it records there.
    RTF_ASSERT(f.agent.answer_camera_move("garage", "10.0.0.50", true) == move_answer::ok);
    f.agent.wait_for_questions();
    RTF_ASSERT(!f.agent.is_address_held("garage"));
    RTF_ASSERT(f.stored().ipv4.value() == "10.0.0.50" && f.stored().rtsp_url.value() == "rtsp://10.0.0.50:554/stream1");
}

// What the talk, the events and the smaller stream's setup ask before they contact a camera.
void test_r_moved_camera::test_a_held_camera_is_not_one_to_contact()
{
    r_devices devices("top_dir");
    devices.start();
    for(const string id : {"garage", "door"})
    {
        r_camera c;
        c.id = id;
        c.state = "assigned";
        c.ipv4.set_value("10.0.0.5");
        devices.save_camera(c);
    }
    RTF_ASSERT(devices.get_assigned_cameras_to_contact().size() == 2 && !devices.get_camera_to_contact("garage").is_null());
    devices.set_address_check("garage", r_address_check());
    auto left = devices.get_assigned_cameras_to_contact();
    RTF_ASSERT(left.size() == 1 && left[0].id == "door");
    RTF_ASSERT(devices.get_camera_to_contact("garage").is_null() && !devices.get_camera_to_contact("door").is_null());
    RTF_ASSERT(devices.get_camera_to_contact("nobody").is_null());
    // Nor at the address it had: not while it's held, nor after it moved.
    RTF_ASSERT(!devices.may_contact_at("garage", "10.0.0.5"));
    RTF_ASSERT(devices.may_contact_at("door", "10.0.0.5") && !devices.may_contact_at("door", "10.0.0.6"));
    RTF_ASSERT(devices.may_contact_at("nobody", "10.0.0.5"));
    devices.clear_address_check("garage");
    RTF_ASSERT(devices.get_assigned_cameras_to_contact().size() == 2);
    devices.stop();
}

// "Remove + re-add" is what the alert asks for: the camera comes back under the same id, without it.
void test_r_moved_camera::test_adding_a_camera_again_clears_its_alert()
{
    r_devices devices("top_dir");
    devices.start();
    r_camera c;
    c.id = "garage";
    c.ipv4.set_value("10.0.0.5");
    devices.assign_camera(c);

    devices.set_camera_alert("garage", "Camera reconfigured.");
    // Any other change to the camera leaves it: the camera hasn't been set up again.
    c.friendly_name.set_value("Garage");
    devices.save_camera(c);
    RTF_ASSERT(!devices.get_camera_alert("garage").is_null());

    devices.unassign_camera(c);
    RTF_ASSERT(devices.get_camera_alert("garage").is_null());

    devices.set_camera_alert("garage", "Camera reconfigured.");
    devices.assign_camera(c);
    RTF_ASSERT(devices.get_camera_alert("garage").is_null());

    devices.set_camera_alert("garage", "Camera reconfigured.");
    devices.remove_camera(c);
    RTF_ASSERT(devices.get_camera_alert("garage").is_null());
    devices.stop();
}
