#include "test_r_camera_events_keeper.h"
#include "r_vss/r_camera_events_keeper.h"
#include "r_vss/r_stream_keeper.h"
#include "r_disco/r_agent.h"
#include "r_disco/r_devices.h"
#include "r_vss/r_system_plugin.h"
#include <chrono>
#include <filesystem>
#include <memory>
#include <set>
#include <string>
#include <vector>

using namespace r_vss;
using namespace r_cameras;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_camera_events_keeper);

namespace
{

// Events a test drives by hand: what it emits goes to the keeper's callback, as a real subscription's would.
struct fake_events : public r_camera_events
{
    transition_fn fn;
    bool started {false};
    bool stop_asked {false};
    bool silently {false};
    bool* destroyed;
    explicit fake_events(transition_fn f, bool* d) : fn(std::move(f)), destroyed(d) {}
    ~fake_events() noexcept override { if (destroyed) *destroyed = true; }
    void start() override { started = true; }
    void request_stop() override { stop_asked = true; }
    void request_stop_silently() override { silently = true; stop_asked = true; }
    r_camera_events_status status() const override { r_camera_events_status s; s.up = started && !stop_asked; s.state = "subscribed"; return s; }
    vector<r_camera_span> spans(int64_t) const override { return {}; }
};

struct rig
{
    vector<fake_events*> made;          // every subscription made, newest last (owned by the keeper)
    vector<unique_ptr<bool>> destroyed; // whether each was destroyed
    vector<string> always;              // "<camera> <what> on|off", everything
    set<string> not_there;              // "<camera> <address>" where the camera may not be contacted
    unique_ptr<r_camera_events_keeper> keeper;

    rig()
    {
        keeper = make_unique<r_camera_events_keeper>(
            [this](const r_disco::r_camera& camera, r_camera_events::transition_fn t) -> unique_ptr<r_camera_events> {
                if (camera.ipv4.is_null())
                    return nullptr;
                destroyed.push_back(make_unique<bool>(false));
                auto e = make_unique<fake_events>(std::move(t), destroyed.back().get());
                made.push_back(e.get());
                return e;
            },
            [this](const string& id, const r_camera_transition& t) { always.push_back(id + " " + t.what + (t.active ? " on" : " off")); },
            [this](const string& id, const string& ipv4) { return not_there.count(id + " " + ipv4) == 0; });
    }
    void emit(const string& what, bool active, const string& source = "")
    {
        r_camera_transition t;
        t.what = what;
        t.active = active;
        t.source = source;
        made.back()->fn(t);
    }
};

r_disco::r_camera camera(const string& password = "pw")
{
    r_disco::r_camera c;
    c.id = "cam";
    c.ipv4 = string("10.0.0.5");
    c.xaddrs = string("http://10.0.0.5/onvif/device_service");
    c.rtsp_username = string("admin");
    c.rtsp_password = password;
    return c;
}

// A recording context's view: what it was told, in order.
struct sink
{
    vector<string> got;
    r_camera_events_keeper::sink_fn fn()
    {
        return [this](const r_camera_transition& t) { got.push_back(t.what + (t.source.empty() ? "" : "/" + t.source) + (t.active ? " on" : " off")); };
    }
};

}

void test_r_camera_events_keeper::test_a_reconnect_keeps_the_subscription()
{
    // The stream reconnects: the old context detaches, a new one attaches. The camera's subscription is the same one.
    // Before the rig: its keeper, destroyed first, may still tell an attached sink its events ended.
    sink first, second;
    rig r;
    RTF_ASSERT(r.keeper->ensure(camera()).empty());
    r.keeper->attach("cam", &first, first.fn());
    r.keeper->detach("cam", &first);
    RTF_ASSERT(r.keeper->ensure(camera()).empty());
    r.keeper->attach("cam", &second, second.fn());
    RTF_ASSERT_EQUAL(r.made.size(), (size_t)1);
    RTF_ASSERT(r.made[0]->started);
    RTF_ASSERT(!r.made[0]->stop_asked);
    RTF_ASSERT(r.keeper->has("cam"));
    RTF_ASSERT(r.keeper->status("cam").up);
}

void test_r_camera_events_keeper::test_attach_is_told_what_is_open_and_detach_that_it_ended()
{
    // Motion opened while no context was attached (between reconnects): the next one starts with it open, and the one
    // leaving is told it ended, so each context's motion window opens and closes as when it had its own subscription.
    // Before the rig: its keeper, destroyed first, may still tell an attached sink its events ended.
    sink a;
    sink b;
    rig r;
    r.keeper->ensure(camera());
    r.emit("motion", true);
    r.emit("person", true, "1");
    r.keeper->attach("cam", &a, a.fn());
    RTF_ASSERT_EQUAL(a.got.size(), (size_t)2);
    RTF_ASSERT(a.got[0] == "motion on" && a.got[1] == "person/1 on");
    r.emit("person", false, "1");
    r.keeper->detach("cam", &a);
    RTF_ASSERT_EQUAL(a.got.size(), (size_t)4);
    RTF_ASSERT_EQUAL(a.got[2], string("person/1 off"));
    RTF_ASSERT_EQUAL(a.got[3], string("motion off"));   // still open at the camera: ended for this context only
    // Nothing reaches it after the detach.
    r.emit("motion", false);
    RTF_ASSERT_EQUAL(a.got.size(), (size_t)4);
    // The next one finds nothing open.
    r.keeper->attach("cam", &b, b.fn());
    RTF_ASSERT(b.got.empty());
}

void test_r_camera_events_keeper::test_transitions_reach_the_attached_and_always()
{
    // Before the rig: its keeper, destroyed first, may still tell an attached sink its events ended.
    sink a;
    rig r;
    r.keeper->ensure(camera());
    r.emit("motion", true);   // no context: only always
    r.keeper->attach("cam", &a, a.fn());
    r.emit("motion", false);
    RTF_ASSERT_EQUAL(r.always.size(), (size_t)2);
    RTF_ASSERT(r.always[0] == "cam motion on" && r.always[1] == "cam motion off");
    // The detach's own "off" is the context's alone: the camera's state didn't change.
    r.emit("vehicle", true);
    r.keeper->detach("cam", &a);
    RTF_ASSERT_EQUAL(r.always.size(), (size_t)3);
    RTF_ASSERT_EQUAL(a.got.back(), string("vehicle off"));
}

void test_r_camera_events_keeper::test_new_settings_make_a_new_subscription()
{
    // A new password: the old subscription is stopped and handed back to be destroyed, its context told it all ended,
    // and a new one started.
    // Before the rig: its keeper, destroyed first, may still tell an attached sink its events ended.
    sink a;
    rig r;
    r.keeper->ensure(camera("old"));
    r.emit("motion", true);
    r.keeper->attach("cam", &a, a.fn());
    auto replaced = r.keeper->ensure(camera("new"));
    RTF_ASSERT_EQUAL(replaced.size(), (size_t)1);
    RTF_ASSERT_EQUAL(r.made.size(), (size_t)2);
    RTF_ASSERT(r.made[0]->stop_asked);
    RTF_ASSERT(!*r.destroyed[0]);   // the caller destroys it, outside its locks
    replaced.clear();
    RTF_ASSERT(*r.destroyed[0]);
    RTF_ASSERT(r.made[1]->started);
    RTF_ASSERT_EQUAL(a.got.back(), string("motion off"));
    // Its transitions don't reach the old context; it attaches again to hear them.
    r.emit("motion", true);
    RTF_ASSERT_EQUAL(a.got.size(), (size_t)2);
    RTF_ASSERT(r.keeper->settings_key(camera("a")) != r.keeper->settings_key(camera("b")));
}

void test_r_camera_events_keeper::test_a_camera_that_goes_ends_its_subscription()
{
    // Before the rig: its keeper, destroyed first, may still tell an attached sink its events ended.
    sink a;
    rig r;
    r.keeper->ensure(camera());
    auto other = camera();
    other.id = "cam2";
    r.keeper->ensure(other);
    r.emit("motion", true);   // cam2's
    r.keeper->attach("cam2", &a, a.fn());
    auto gone = r.keeper->drop_except({"cam"});
    RTF_ASSERT_EQUAL(gone.size(), (size_t)1);
    RTF_ASSERT(r.made[1]->stop_asked);
    RTF_ASSERT(!r.made[0]->stop_asked);
    RTF_ASSERT_EQUAL(a.got.back(), string("motion off"));
    RTF_ASSERT(!r.keeper->has("cam2"));
    RTF_ASSERT(!r.keeper->status("cam2").up);
    auto dropped = r.keeper->drop("cam");
    RTF_ASSERT((bool)dropped);
    RTF_ASSERT(!r.keeper->drop("cam"));
    RTF_ASSERT(!r.keeper->has("cam"));
}

void test_r_camera_events_keeper::test_only_the_attached_owner_detaches()
{
    // A context torn down after its replacement attached must not take the new one's events away.
    // Before the rig: its keeper, destroyed first, may still tell an attached sink its events ended.
    sink old_one, new_one;
    rig r;
    r.keeper->ensure(camera());
    r.keeper->attach("cam", &old_one, old_one.fn());
    r.keeper->attach("cam", &new_one, new_one.fn());
    r.keeper->detach("cam", &old_one);
    r.emit("motion", true);
    RTF_ASSERT_EQUAL(new_one.got.size(), (size_t)1);
    RTF_ASSERT(old_one.got.empty());
}

void test_r_camera_events_keeper::test_a_camera_without_events_has_none()
{
    // Before the rig: its keeper, destroyed first, may still tell an attached sink its events ended.
    sink a;
    rig r;
    auto c = camera();
    c.ipv4.clear();
    RTF_ASSERT(r.keeper->ensure(c).empty());
    RTF_ASSERT(!r.keeper->has("cam"));
    r.keeper->attach("cam", &a, a.fn());   // nothing to attach to: no harm
    r.keeper->detach("cam", &a);
    RTF_ASSERT(a.got.empty());
}

void test_r_camera_events_keeper::test_new_settings_with_no_events_still_end_the_old_one()
{
    // The camera's settings change to ones with nothing to watch (here, no address): no new subscription, but the old
    // one still ends, its attached context told, and it comes back stopped, to be destroyed by the caller.
    // Before the rig: its keeper, destroyed first, may still tell an attached sink its events ended.
    sink s;
    int owner = 0;
    rig r;
    r.keeper->ensure(camera());
    r.keeper->attach("cam", &owner, s.fn());
    r.emit("motion", true);
    auto old = r.made.back();
    auto none = camera();
    none.ipv4 = r_utils::r_nullable<string>();
    auto replaced = r.keeper->ensure(none);
    RTF_ASSERT_EQUAL(replaced.size(), (size_t)1);
    RTF_ASSERT(replaced[0].get() == old);
    RTF_ASSERT(old->stop_asked);
    RTF_ASSERT(s.got == vector<string>({"motion on", "motion off"}));
    RTF_ASSERT(!r.keeper->has("cam"));
    RTF_ASSERT_EQUAL(r.made.size(), (size_t)1);
    replaced.clear();
    RTF_ASSERT(*r.destroyed[0]);
    // Nothing reaches the old sink after.
    r.keeper->detach("cam", &owner);
    RTF_ASSERT_EQUAL(s.got.size(), (size_t)2);
}

// Another device may have the camera's address (it's held), or the camera moved: its subscription ends without a message
// to that address.
void test_r_camera_events_keeper::test_a_camera_that_may_not_be_contacted_is_not_told()
{
    // Dropped while held, and not held.
    {
        rig r;
        r.keeper->ensure(camera());
        auto other = camera();
        other.id = "cam2";
        r.keeper->ensure(other);
        r.not_there = {"cam 10.0.0.5"};
        auto gone = r.keeper->drop_except({});
        RTF_ASSERT_EQUAL(gone.size(), (size_t)2);
        RTF_ASSERT(r.made[0]->stop_asked && r.made[0]->silently);
        RTF_ASSERT(r.made[1]->stop_asked && !r.made[1]->silently);
    }
    // Moved: what is asked about is the address the subscription was made for, not the new one.
    {
        rig r;
        r.keeper->ensure(camera());
        r.not_there = {"cam 10.0.0.5"};
        auto moved = camera();
        moved.ipv4 = string("10.0.0.6");
        auto replaced = r.keeper->ensure(moved);
        RTF_ASSERT_EQUAL(replaced.size(), (size_t)1);
        RTF_ASSERT(r.made[0]->silently);
        auto dropped = r.keeper->drop("cam");
        RTF_ASSERT((bool)dropped && r.made[1]->stop_asked && !r.made[1]->silently);
    }
    // Revere stops while a camera is held.
    {
        rig r;
        r.keeper->ensure(camera());
        r.not_there = {"cam 10.0.0.5"};
        r.keeper->request_stop_all();
        RTF_ASSERT(r.made[0]->stop_asked && r.made[0]->silently);
    }
}

// The recorder's own rules, with real devices and a stream keeper that isn't started.
void test_r_camera_events_keeper::test_a_held_camera_has_no_events_and_no_talk()
{
    namespace fs = std::filesystem;
    const auto top = fs::temp_directory_path() / ("r_vss_held_camera_ut_" + to_string(chrono::steady_clock::now().time_since_epoch().count()));
    fs::remove_all(top);
    fs::create_directories(top / "config");
    fs::create_directories(top / "db");
    {
        gst_init(nullptr, nullptr);
        r_disco::r_devices devices(top.string());
        r_disco::r_agent agent(top.string());
        devices.start();
        for (const string id : {"cam", "cam2"})
        {
            auto c = camera();
            c.id = id;
            c.state = "assigned";
            devices.save_camera(c);
        }
        {
            r_stream_keeper sk(devices, agent, top.string(), RTF_NEXT_PORT());
            RTF_ASSERT(sk.cameras_with_events() == (set<string>{"cam", "cam2"}));

            devices.set_address_check("cam", r_disco::r_address_check());
            RTF_ASSERT(sk.cameras_with_events() == (set<string>{"cam2"}));
            // Whether it can talk isn't asked (one without a stream address can't, once it's asked) ...
            sk.talks().probe_now();
            RTF_ASSERT_EQUAL(sk.talk_capable("cam"), -1);
            RTF_ASSERT_EQUAL(sk.talk_capable("cam2"), 0);

            devices.clear_address_check("cam");
            sk.talks().probe_now();
            RTF_ASSERT_EQUAL(sk.talk_capable("cam"), 0);

            // ... and no talk is opened.
            auto c = devices.get_camera_by_id("cam").value();
            c.rtsp_url = string("rtsp://127.0.0.1:1/none");
            devices.save_camera(c);
            int error = 0;
            RTF_ASSERT_EQUAL(sk.talks().open("cam", error), (uint64_t)0);
            RTF_ASSERT_EQUAL(error, (int)R_TALK_UNSUPPORTED);
            devices.set_address_check("cam", r_disco::r_address_check());
            RTF_ASSERT_EQUAL(sk.talks().open("cam", error), (uint64_t)0);
            RTF_ASSERT_EQUAL(error, (int)R_TALK_UNAVAILABLE);
        }
        // Where a camera may be contacted: what the subscriptions ask.
        RTF_ASSERT(!devices.may_contact_at("cam", "10.0.0.5"));
        RTF_ASSERT(devices.may_contact_at("cam2", "10.0.0.5"));
        RTF_ASSERT(!devices.may_contact_at("cam2", "10.0.0.6"));
        RTF_ASSERT(devices.may_contact_at("removed", "10.0.0.5"));
        devices.stop();
    }
    fs::remove_all(top);
}
