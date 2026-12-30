#include "test_r_reolink.h"
#include "r_cameras/r_camera_events_chain.h"
#include "r_cameras/reolink/r_reolink_api.h"
#include "r_cameras/reolink/r_reolink_events.h"
#include "r_cameras/r_camera_events.h"
#include "r_utils/r_socket.h"
#include <thread>
#include <chrono>
#include <atomic>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

using namespace r_cameras;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_reolink);

// Windows needs WSAStartup before any socket call.
void test_r_reolink::setup()
{
    r_utils::r_raw_socket::socket_startup();
}

void test_r_reolink::teardown()
{
    r_utils::r_raw_socket::socket_cleanup();
}

// Shaped like Driveway's responses (2026-10-20, RLC-810A, ONVIF down at the time).
static const char* MD_QUIET = "[ { \"cmd\" : \"GetMdState\", \"code\" : 0, \"value\" : { \"state\" : 0 } } ]";
static const char* MD_MOTION = "[ { \"cmd\" : \"GetMdState\", \"code\" : 0, \"value\" : { \"state\" : 1 } } ]";
static const char* AI_QUIET =
    "[ { \"cmd\" : \"GetAiState\", \"code\" : 0, \"value\" : { \"channel\" : 0,"
    "      \"dog_cat\" : { \"alarm_state\" : 0, \"support\" : 1 },"
    "      \"face\" : { \"alarm_state\" : 0, \"support\" : 0 },"
    "      \"people\" : { \"alarm_state\" : 0, \"support\" : 1 },"
    "      \"vehicle\" : { \"alarm_state\" : 0, \"support\" : 1 } } } ]";
static const char* AI_PERSON =
    "[ { \"cmd\" : \"GetAiState\", \"code\" : 0, \"value\" : { \"channel\" : 0,"
    "      \"dog_cat\" : { \"alarm_state\" : 0, \"support\" : 1 },"
    "      \"people\" : { \"alarm_state\" : 1, \"support\" : 1 },"
    "      \"vehicle\" : { \"alarm_state\" : 0, \"support\" : 1 } } } ]";
// What a wrong password gets.
static const char* NOT_LOGGED_IN =
    "[ { \"cmd\" : \"GetMdState\", \"code\" : 1, \"error\" : { \"detail\" : \"please login first\", \"rspCode\" : -6 } } ]";

void test_r_reolink::test_parse_state()
{
    auto quiet = reolink_parse_state(MD_QUIET, AI_QUIET);
    RTF_ASSERT(!quiet.motion);
    RTF_ASSERT_EQUAL(quiet.ai.size(), (size_t)3);   // face isn't supported: left out
    RTF_ASSERT(quiet.ai.count("people") && !quiet.ai["people"]);
    RTF_ASSERT(!quiet.ai.count("face"));

    auto person = reolink_parse_state(MD_MOTION, AI_PERSON);
    RTF_ASSERT(person.motion);
    RTF_ASSERT(person.ai["people"]);
    RTF_ASSERT(!person.ai["vehicle"]);

    bool threw = false;
    try { reolink_parse_state(NOT_LOGGED_IN, AI_QUIET); }
    catch (const runtime_error& e) { threw = string(e.what()).find("please login first") != string::npos; }
    RTF_ASSERT(threw);

    threw = false;
    try { reolink_parse_state("<html>not the API</html>", AI_QUIET); }
    catch (const runtime_error&) { threw = true; }
    RTF_ASSERT(threw);
}

void test_r_reolink::test_state_tracker()
{
    r_reolink_state_tracker t;

    // The first poll is the state as found: all quiet, nothing starts.
    auto tr = t.process(reolink_parse_state(MD_QUIET, AI_QUIET));
    RTF_ASSERT(tr.empty());
    auto classes = t.classes();
    RTF_ASSERT_EQUAL(classes.size(), (size_t)3);

    tr = t.process(reolink_parse_state(MD_MOTION, AI_PERSON));
    RTF_ASSERT_EQUAL(tr.size(), (size_t)2);
    RTF_ASSERT_EQUAL(tr[0].what, string("motion"));
    RTF_ASSERT(tr[0].active);
    RTF_ASSERT_EQUAL(tr[1].what, string("person"));   // "people" in Revere's name
    RTF_ASSERT(tr[1].active);

    // The same state again: nothing.
    RTF_ASSERT(t.process(reolink_parse_state(MD_MOTION, AI_PERSON)).empty());

    // A person while the motion state stays 0 (Driveway, 2026-10-20): still motion.
    r_reolink_state_tracker u;
    u.process(reolink_parse_state(MD_QUIET, AI_QUIET));
    auto pt = u.process(reolink_parse_state(MD_QUIET, AI_PERSON));
    RTF_ASSERT_EQUAL(pt.size(), (size_t)2);
    RTF_ASSERT_EQUAL(pt[0].what, string("motion"));
    RTF_ASSERT(pt[0].active);
    RTF_ASSERT_EQUAL(pt[1].what, string("person"));
    pt = u.process(reolink_parse_state(MD_QUIET, AI_QUIET));
    RTF_ASSERT_EQUAL(pt.size(), (size_t)2);   // both end
    for (auto& x : pt)
        RTF_ASSERT(!x.active);

    // Polling fails: everything open ends.
    tr = t.close_all();
    RTF_ASSERT_EQUAL(tr.size(), (size_t)2);
    for (auto& x : tr)
        RTF_ASSERT(!x.active);
    RTF_ASSERT(t.close_all().empty());

    RTF_ASSERT_EQUAL(r_reolink_state_tracker::class_name("dog_cat"), string("animal"));
    RTF_ASSERT_EQUAL(r_reolink_state_tracker::class_name("vehicle"), string("vehicle"));
}

// A source whose status a test sets.
struct fake_events : public r_camera_events
{
    explicit fake_events(bool* up, int* started, int* destroyed, const string& source) :
        _up(up), _started(started), _destroyed(destroyed), _source(source) {}
    ~fake_events() noexcept override { if (_destroyed) ++*_destroyed; }
    void start() override { ++*_started; }
    void request_stop() override {}
    void request_stop_silently() override { if (silent_stops) ++*silent_stops; }
    r_camera_events_status status() const override
    {
        r_camera_events_status s;
        s.source = _source;
        s.up = *_up;
        s.clock_offset_ms = clock_offset_ms;
        return s;
    }
    vector<r_camera_span> spans(int64_t) const override { return {{_source, 1, 2}}; }
    void read_clock() override { if (clock_reads) ++*clock_reads; }

    bool* _up;
    int* _started;
    int* _destroyed;
    string _source;
    r_utils::r_nullable<int64_t> clock_offset_ms;
    int* silent_stops {nullptr};
    int* clock_reads {nullptr};
};

void test_r_reolink::test_chain_falls_back_and_returns()
{
    bool onvif_up = true, reolink_up = true;
    int onvif_started = 0, reolink_started = 0, reolink_destroyed = 0, probes = 0;

    r_camera_events_chain chain(
        [&](r_camera_events::transition_fn) -> unique_ptr<r_camera_events> { return make_unique<fake_events>(&onvif_up, &onvif_started, nullptr, "onvif"); },
        [&](r_camera_events::transition_fn) -> unique_ptr<r_camera_events> { return make_unique<fake_events>(&reolink_up, &reolink_started, &reolink_destroyed, "reolink"); },
        [&]() { ++probes; return true; },
        {}, "test");
    chain.start_without_thread();
    RTF_ASSERT_EQUAL(onvif_started, 1);

    chain.tick(1000);
    RTF_ASSERT(!chain.fallback_running());
    RTF_ASSERT_EQUAL(chain.status().source, string("onvif"));

    // ONVIF goes down: nothing until it has been down FALLBACK_AFTER_MS.
    onvif_up = false;
    chain.tick(2000);
    chain.tick(2000 + r_camera_events_chain::FALLBACK_AFTER_MS - 1);
    RTF_ASSERT(!chain.fallback_running());
    RTF_ASSERT_EQUAL(probes, 0);

    chain.tick(2000 + r_camera_events_chain::FALLBACK_AFTER_MS);
    RTF_ASSERT(chain.fallback_running());
    RTF_ASSERT_EQUAL(reolink_started, 1);
    RTF_ASSERT_EQUAL(probes, 1);
    RTF_ASSERT_EQUAL(chain.status().source, string("reolink"));
    RTF_ASSERT_EQUAL(chain.spans(0).size(), (size_t)2);   // both sources'

    // Still down: the fallback carries on, no second one.
    chain.tick(100000);
    RTF_ASSERT_EQUAL(reolink_started, 1);

    // ONVIF is back: the fallback stops; its spans are kept.
    onvif_up = true;
    chain.tick(110000);
    RTF_ASSERT(!chain.fallback_running());
    RTF_ASSERT_EQUAL(reolink_destroyed, 1);
    RTF_ASSERT_EQUAL(chain.status().source, string("onvif"));
    RTF_ASSERT_EQUAL(chain.spans(0).size(), (size_t)2);

    // Down again: the probe already passed, no need to ask again.
    onvif_up = false;
    chain.tick(120000);
    chain.tick(120000 + r_camera_events_chain::FALLBACK_AFTER_MS);
    RTF_ASSERT(chain.fallback_running());
    RTF_ASSERT_EQUAL(probes, 1);
    RTF_ASSERT_EQUAL(reolink_started, 2);
}

void test_r_reolink::test_chain_stops_both_silently()
{
    bool onvif_up = false, reolink_up = true;
    int started = 0, silent = 0;
    auto make = [&](bool* up, const string& source) {
        auto e = make_unique<fake_events>(up, &started, nullptr, source);
        e->silent_stops = &silent;
        return e;
    };
    r_camera_events_chain chain(
        [&](r_camera_events::transition_fn) -> unique_ptr<r_camera_events> { return make(&onvif_up, "onvif"); },
        [&](r_camera_events::transition_fn) -> unique_ptr<r_camera_events> { return make(&reolink_up, "reolink"); },
        []() { return true; }, {}, "test");
    chain.start_without_thread();
    chain.tick(1000);
    chain.tick(1000 + r_camera_events_chain::FALLBACK_AFTER_MS);
    RTF_ASSERT(chain.fallback_running());
    chain.request_stop_silently();
    RTF_ASSERT_EQUAL(silent, 2);
}

void test_r_reolink::test_chain_probe_fails()
{
    bool onvif_up = false, reolink_up = true;
    int onvif_started = 0, reolink_started = 0, probes = 0;

    r_camera_events_chain chain(
        [&](r_camera_events::transition_fn) -> unique_ptr<r_camera_events> { return make_unique<fake_events>(&onvif_up, &onvif_started, nullptr, "onvif"); },
        [&](r_camera_events::transition_fn) -> unique_ptr<r_camera_events> { return make_unique<fake_events>(&reolink_up, &reolink_started, nullptr, "reolink"); },
        [&]() { ++probes; return false; },   // not a Reolink
        {}, "test");
    chain.start_without_thread();

    chain.tick(0);
    chain.tick(r_camera_events_chain::FALLBACK_AFTER_MS);
    RTF_ASSERT_EQUAL(probes, 1);
    RTF_ASSERT(!chain.fallback_running());

    // Not asked again until PROBE_EVERY_MS has passed.
    chain.tick(r_camera_events_chain::FALLBACK_AFTER_MS + 10000);
    RTF_ASSERT_EQUAL(probes, 1);
    chain.tick(r_camera_events_chain::FALLBACK_AFTER_MS + r_camera_events_chain::PROBE_EVERY_MS);
    RTF_ASSERT_EQUAL(probes, 2);
    RTF_ASSERT_EQUAL(reolink_started, 0);
    RTF_ASSERT_EQUAL(chain.status().source, string("onvif"));
}

void test_r_reolink::test_chain_keeps_the_cameras_clock()
{
    // While the Reolink fallback runs (it doesn't read the camera's clock), the status keeps ONVIF's clock offset, so a
    // doorbell's email rings stay corrected; and a request to read the clock again reaches ONVIF.
    bool onvif_up = true, reolink_up = true;
    int onvif_started = 0, reolink_started = 0, onvif_clock_reads = 0;
    r_camera_events_chain chain(
        [&](r_camera_events::transition_fn) -> unique_ptr<r_camera_events> {
            auto e = make_unique<fake_events>(&onvif_up, &onvif_started, nullptr, "onvif");
            e->clock_offset_ms = (int64_t)-9000;
            e->clock_reads = &onvif_clock_reads;
            return e;
        },
        [&](r_camera_events::transition_fn) -> unique_ptr<r_camera_events> { return make_unique<fake_events>(&reolink_up, &reolink_started, nullptr, "reolink"); },
        [&]() { return true; },
        {}, "test");
    chain.start_without_thread();
    chain.tick(1000);
    RTF_ASSERT_EQUAL(chain.status().clock_offset_ms.value(), (int64_t)-9000);

    onvif_up = false;
    chain.tick(2000);
    chain.tick(2000 + r_camera_events_chain::FALLBACK_AFTER_MS);
    RTF_ASSERT(chain.fallback_running());
    RTF_ASSERT_EQUAL(chain.status().source, string("reolink"));
    RTF_ASSERT(!chain.status().clock_offset_ms.is_null());
    RTF_ASSERT_EQUAL(chain.status().clock_offset_ms.value(), (int64_t)-9000);

    chain.read_clock();
    RTF_ASSERT_EQUAL(onvif_clock_reads, 1);
}

// The probe sends the camera's login in the URL over plain HTTP: only to a camera that says it is a Reolink.
void test_r_reolink::test_probe_asks_only_a_reolink()
{
    r_disco::r_camera cam;
    RTF_ASSERT(!reolink_api_worth_trying(cam));
    cam.manufacturer.set_value("Reolink");
    RTF_ASSERT(reolink_api_worth_trying(cam));
    cam.manufacturer.set_value("REOLINK Innovation Limited");
    RTF_ASSERT(reolink_api_worth_trying(cam));
    cam.manufacturer.set_value("");
    RTF_ASSERT(!reolink_api_worth_trying(cam));
    cam.manufacturer.set_value("Hikvision");
    RTF_ASSERT(!reolink_api_worth_trying(cam));
    // What our Reolinks report over ONVIF.
    cam.manufacturer.set_value("REOLINK");
    RTF_ASSERT(reolink_api_worth_trying(cam));
    // By the model alone.
    cam.manufacturer.set_value("IPC");
    cam.model.set_value("RLC-510A");
    RTF_ASSERT(reolink_api_worth_trying(cam));
    cam.model.set_value("rln-410");
    RTF_ASSERT(reolink_api_worth_trying(cam));
    cam.model.set_value("Reolink Video Doorbell");
    RTF_ASSERT(reolink_api_worth_trying(cam));
    // Not a model that merely contains the letters.
    cam.model.set_value("XRLC-510A");
    RTF_ASSERT(!reolink_api_worth_trying(cam));
    cam.model.set_value("Tapo C120");
    RTF_ASSERT(!reolink_api_worth_trying(cam));
    cam.model.set_value("");

    const int port = RTF_NEXT_PORT();
    r_utils::r_socket listener;
    listener.bind(port, "127.0.0.1");
    listener.listen();

    cam.ipv4.set_value("127.0.0.1");
    cam.rtsp_username.set_value("admin");
    cam.rtsp_password.set_value("secret");

    // Another make: false, and nothing reaches it.
    RTF_ASSERT(!reolink_probe(cam, port));
    uint64_t wait = 300;
    RTF_ASSERT(!listener.wait_till_recv_wont_block(wait));

    // A Reolink is asked (it answers nothing useful here, so the probe fails).
    cam.manufacturer.set_value("Reolink");
    bool found = true;
    thread probe([&]() { found = reolink_probe(cam, port); });
    bool connected = false;
    string request;
    try
    {
        wait = 5000;
        connected = listener.wait_till_recv_wont_block(wait);
        if(connected)
        {
            auto conn = listener.accept();
            char buf[512] = {0};
            uint64_t w = 5000;
            if(conn.wait_till_recv_wont_block(w))
            {
                auto n = conn.recv(buf, sizeof(buf) - 1);
                if(n > 0)
                    request.assign(buf, (size_t)n);
            }
            conn.close();
        }
    }
    catch(...) {}
    probe.join();
    RTF_ASSERT(connected);
    RTF_ASSERT(request.find("GET /cgi-bin/api.cgi?") == 0 && request.find("cmd=GetMdState") != string::npos);
    RTF_ASSERT(!found);
}

// A camera that says megabytes are coming and then sends none: the poll fails when the headers are in, not when the
// read times out.
void test_r_reolink::test_an_oversized_reply_is_refused_at_once()
{
    const int port = RTF_NEXT_PORT();
    r_utils::r_socket listener;
    listener.bind(port, "127.0.0.1");
    listener.listen();

    atomic<bool> done{false};
    bool threw = false;
    int64_t ms = 0;
    thread poll([&]() {
        auto started = chrono::steady_clock::now();
        try
        {
            r_reolink_client client("127.0.0.1", r_utils::r_nullable<string>(), r_utils::r_nullable<string>(), port);
            client.poll();
        }
        catch(const exception&) { threw = true; }
        ms = chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now() - started).count();
        done = true;
    });

    vector<r_utils::r_socket> held;
    while(!done)
    {
        uint64_t wait = 20;
        if(!listener.wait_till_recv_wont_block(wait))
            continue;
        held.push_back(listener.accept());
        const string reply = "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 104857600\r\n\r\n[";
        held.back().send(reply.c_str(), reply.size());
    }
    poll.join();
    for(auto& c : held)
        c.close();
    listener.close();

    RTF_ASSERT(threw);
    RTF_ASSERT(ms < 2000);
}
