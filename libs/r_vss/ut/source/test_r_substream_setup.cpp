#include "test_r_substream_setup.h"
#include "r_vss/r_substream_setup.h"
#include "r_vss/r_substream_recorder.h"
#include "r_disco/r_substream.h"
#include <chrono>
#include <condition_variable>
#include <thread>
#include <map>
#include <mutex>
#include <algorithm>
#include <stdexcept>
#include <vector>

using namespace r_vss;
using namespace r_disco;
using namespace r_utils;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_substream_setup);

namespace
{

// A camera found by ONVIF, with no smaller stream chosen.
r_camera _camera(const string& id = "cam-1")
{
    r_camera c;
    c.id = id;
    c.ipv4.set_value("10.0.0.5");
    c.xaddrs.set_value("http://10.0.0.5/onvif/device_service");
    return c;
}

// The same with a smaller stream that works.
r_camera _camera_with_sub(const string& id = "cam-1")
{
    auto c = _camera(id);
    c.sub_mode.set_value("on");
    c.sub_status.set_value("ok");
    c.sub_onvif_profile_token.set_value("profile_2");
    c.sub_rtsp_url.set_value("rtsp://10.0.0.5/stream2");
    return c;
}

substream_change _change(const char* sub_mode, const char* record_from)
{
    substream_change c;
    if(sub_mode)
        c.sub_mode.set_value(sub_mode);
    if(record_from)
        c.record_from.set_value(record_from);
    return c;
}

substream_change _motion(bool in_sub, const char* sub_mode = nullptr)
{
    auto c = _change(sub_mode, nullptr);
    c.sub_analysis.set_value(in_sub);
    return c;
}

bool _motion_in_sub(const r_camera& c) { return !c.sub_analysis.is_null() && c.sub_analysis.value() != 0; }

string _from(const r_camera& c) { return c.record_from.is_null() ? string("(unset)") : c.record_from.value(); }
string _status(const r_camera& c) { return c.sub_status.is_null() ? string("(unset)") : c.sub_status.value(); }

// A recorder with one camera store, a search that waits to be let go, and a list of what was started again.
struct recorder
{
    mutex m;
    condition_variable cv;
    map<string, r_camera> cameras;
    vector<string> restarted;
    int saves {0};
    int searches {0};
    bool hold {false};
    bool searching {false};
    // What the search finds: a stream that works, none, or it throws.
    string outcome {"found"};

    substream_setup_hooks hooks()
    {
        substream_setup_hooks h;
        h.get_camera = [this](const string& id) {
            lock_guard<mutex> g(m);
            r_nullable<r_camera> c;
            auto found = cameras.find(id);
            if(found != cameras.end())
                c.set_value(found->second);
            return c;
        };
        h.find = [this](r_camera& camera) {
            unique_lock<mutex> g(m);
            ++searches;
            searching = true;
            cv.notify_all();
            cv.wait(g, [this]{ return !hold; });
            if(outcome == "throws")
                throw runtime_error("the camera didn't answer");
            if(outcome == "none")
            {
                substream_clear(camera, "no smaller stream");
                return;
            }
            camera.sub_mode.set_value("on");
            camera.sub_status.set_value("ok");
            camera.sub_onvif_profile_token.set_value("profile_2");
            camera.sub_rtsp_url.set_value("rtsp://10.0.0.5/stream2");
        };
        h.save_camera = [this](const r_camera& camera) {
            lock_guard<mutex> g(m);
            cameras[camera.id] = camera;
            ++saves;
        };
        h.changed = [this](const string& id) {
            lock_guard<mutex> g(m);
            restarted.push_back(id);
        };
        return h;
    }

    r_camera stored(const string& id = "cam-1")
    {
        lock_guard<mutex> g(m);
        return cameras.at(id);
    }
    // Whether a search began: a setup that never starts one fails the test, and doesn't hang it.
    bool wait_for_search()
    {
        unique_lock<mutex> g(m);
        return cv.wait_for(g, chrono::seconds(10), [this]{ return searching; });
    }
    void let_go()
    {
        lock_guard<mutex> g(m);
        hold = false;
        cv.notify_all();
    }
};

}

void test_r_substream_setup::test_a_change_asks_for_something_it_can_do()
{
    const auto c = _camera();
    RTF_ASSERT(plan_substream_change(c, _change(nullptr, nullptr), false).code == "invalid");
    RTF_ASSERT(plan_substream_change(c, _change("auto", nullptr), false).code == "invalid");
    RTF_ASSERT(plan_substream_change(c, _change("", nullptr), false).code == "invalid");
    RTF_ASSERT(plan_substream_change(c, _change(nullptr, "smaller"), false).code == "invalid");
    // A camera can't record from a stream that is being turned off.
    RTF_ASSERT(plan_substream_change(c, _change("off", "sub"), false).code == "invalid");
    RTF_ASSERT(!plan_substream_change(c, _change("off", "sub"), false).ok);
    // What can't be asked is said before that a setup is under way.
    RTF_ASSERT(plan_substream_change(c, _change("auto", nullptr), true).code == "invalid");
    RTF_ASSERT(plan_substream_change(c, _change("on", nullptr), true).code == "busy");
    RTF_ASSERT(plan_substream_change(c, _change("off", nullptr), true).code == "busy");
}

void test_r_substream_setup::test_turning_it_off_goes_back_to_the_main_stream()
{
    auto c = _camera_with_sub();
    c.record_from.set_value("sub");
    auto plan = plan_substream_change(c, _change("off", nullptr), false);
    RTF_ASSERT(plan.ok && plan.turn_off && !plan.set_up);
    RTF_ASSERT(!plan.record_from.is_null() && plan.record_from.value() == "main");
    RTF_ASSERT(apply_substream_change(c, plan));
    RTF_ASSERT(!substream_on(c));
    RTF_ASSERT(_from(c) == "main");
    // What was found stays, as it does when it is turned off in the camera's properties.
    RTF_ASSERT(_status(c) == "ok");
    RTF_ASSERT(c.sub_onvif_profile_token.value() == "profile_2");

    // Recording from main already: only the stream is turned off, and record_from is left as it was (unset).
    auto d = _camera_with_sub();
    plan = plan_substream_change(d, _change("off", nullptr), false);
    RTF_ASSERT(plan.record_from.is_null());
    RTF_ASSERT(apply_substream_change(d, plan));
    RTF_ASSERT(!substream_on(d) && d.record_from.is_null());

    // Already off: nothing to store.
    RTF_ASSERT(!apply_substream_change(d, plan_substream_change(d, _change("off", nullptr), false)));
    RTF_ASSERT(!apply_substream_change(d, plan_substream_change(d, _change("off", "main"), false)));
    RTF_ASSERT(d.record_from.is_null());
}

void test_r_substream_setup::test_turning_it_on_sets_it_up_unless_it_works()
{
    auto c = _camera();
    auto plan = plan_substream_change(c, _change("on", nullptr), false);
    RTF_ASSERT(plan.ok && plan.set_up && !plan.turn_off && plan.record_from.is_null());
    // Nothing is stored until the setup has looked.
    RTF_ASSERT(!apply_substream_change(c, plan));
    RTF_ASSERT(c.sub_mode.is_null() && c.sub_status.is_null());

    // One that was turned off is looked for and tested again, whatever was found before.
    auto off = _camera_with_sub();
    off.sub_mode.set_value("off");
    RTF_ASSERT(plan_substream_change(off, _change("on", nullptr), false).set_up);
    // One that didn't work last time too.
    auto none = _camera();
    substream_clear(none, "no smaller stream");
    RTF_ASSERT(plan_substream_change(none, _change("on", nullptr), false).set_up);

    // One that works has nothing to set up.
    auto works = _camera_with_sub();
    plan = plan_substream_change(works, _change("on", nullptr), false);
    RTF_ASSERT(plan.ok && !plan.set_up);
    RTF_ASSERT(!apply_substream_change(works, plan));

    // On, and recording from main: main is stored at once (once it was ever set), the stream after the setup.
    auto sub = _camera();
    sub.record_from.set_value("sub");
    plan = plan_substream_change(sub, _change("on", "main"), false);
    RTF_ASSERT(plan.set_up && plan.record_from.value() == "main");
    RTF_ASSERT(apply_substream_change(sub, plan));
    RTF_ASSERT(_from(sub) == "main");
}

void test_r_substream_setup::test_recording_from_it_sets_it_up_first()
{
    // It works: choosing it is all there is to do.
    auto works = _camera_with_sub();
    auto plan = plan_substream_change(works, _change(nullptr, "sub"), false);
    RTF_ASSERT(plan.ok && !plan.set_up);
    RTF_ASSERT(apply_substream_change(works, plan));
    RTF_ASSERT(_from(works) == "sub");
    // And back.
    RTF_ASSERT(apply_substream_change(works, plan_substream_change(works, _change(nullptr, "main"), false)));
    RTF_ASSERT(_from(works) == "main");
    RTF_ASSERT(substream_on(works));
    // The same again changes nothing.
    RTF_ASSERT(!apply_substream_change(works, plan_substream_change(works, _change(nullptr, "main"), false)));

    // It doesn't: the setup comes first, and "sub" is stored only when that found a stream that works.
    auto c = _camera();
    plan = plan_substream_change(c, _change(nullptr, "sub"), false);
    RTF_ASSERT(plan.ok && plan.set_up && plan.record_from.value() == "sub");
    RTF_ASSERT(!apply_substream_change(c, plan));
    RTF_ASSERT(c.record_from.is_null());

    auto probed = c;
    probed.sub_mode.set_value("on");
    probed.sub_status.set_value("ok");
    auto found = c;
    finish_substream_setup(found, probed, plan);
    RTF_ASSERT(substream_usable(found) && _from(found) == "sub");

    substream_clear(probed, "no smaller stream");
    auto not_found = c;
    finish_substream_setup(not_found, probed, plan);
    RTF_ASSERT(!substream_on(not_found) && _status(not_found) == "none: no smaller stream");
    RTF_ASSERT(not_found.record_from.is_null());

    // Main, on a camera that never chose a stream, is not a change: record_from stays unset.
    auto unset = _camera();
    RTF_ASSERT(!apply_substream_change(unset, plan_substream_change(unset, _change(nullptr, "main"), false)));
    RTF_ASSERT(unset.record_from.is_null());

    // While it is set up the camera reads as pending, set to what was asked.
    auto view = substream_pending_view(c, plan);
    RTF_ASSERT(substream_on(view) && _status(view) == "pending" && _from(view) == "sub");
    RTF_ASSERT(!substream_usable(view) && !recording_from_sub(view));
    RTF_ASSERT(c.sub_mode.is_null());
}

void test_r_substream_setup::test_a_camera_added_by_address_has_none_to_set_up()
{
    r_camera c;
    c.id = "cam-1";
    c.ipv4.set_value("10.0.0.5");
    c.rtsp_url.set_value("rtsp://10.0.0.5/stream1");
    RTF_ASSERT(plan_substream_change(c, _change("on", nullptr), false).code == "no_substream");
    RTF_ASSERT(plan_substream_change(c, _change(nullptr, "sub"), false).code == "no_substream");
    // Off and main are still fine.
    RTF_ASSERT(plan_substream_change(c, _change("off", nullptr), false).ok);
    RTF_ASSERT(plan_substream_change(c, _change(nullptr, "main"), false).ok);
    // So is a camera found by ONVIF whose address isn't known now.
    auto d = _camera();
    d.ipv4.clear();
    RTF_ASSERT(plan_substream_change(d, _change("on", nullptr), false).code == "no_substream");
}

void test_r_substream_setup::test_a_setup_reads_as_pending_then_as_what_it_found()
{
    recorder r;
    r.cameras["cam-1"] = _camera();
    r.hold = true;
    r_substream_setups setups(r.hooks());

    auto plan = setups.request("cam-1", _change(nullptr, "sub"));
    RTF_ASSERT(plan.ok && plan.set_up);
    RTF_ASSERT(r.wait_for_search());
    RTF_ASSERT(setups.busy("cam-1"));
    // Nothing is stored yet; the camera reads as pending, set to record from the smaller stream.
    RTF_ASSERT(r.saves == 0 && r.restarted.empty());
    auto view = setups.view(r.stored());
    RTF_ASSERT(substream_on(view) && _status(view) == "pending" && _from(view) == "sub");
    // Another camera reads as it is.
    RTF_ASSERT(setups.view(_camera("cam-2")).sub_status.is_null());

    r.let_go();
    setups.wait();
    RTF_ASSERT(!setups.busy("cam-1"));
    auto now = r.stored();
    RTF_ASSERT(substream_usable(now) && _from(now) == "sub");
    RTF_ASSERT(now.sub_onvif_profile_token.value() == "profile_2");
    RTF_ASSERT(r.saves == 1 && r.searches == 1);
    RTF_ASSERT(r.restarted == vector<string>{"cam-1"});
    RTF_ASSERT(_status(setups.view(now)) == "ok");

    // It works now: turning it off, and recording from main again, are stored at once.
    plan = setups.request("cam-1", _change("off", nullptr));
    RTF_ASSERT(plan.ok && !plan.set_up);
    RTF_ASSERT(!setups.busy("cam-1"));
    RTF_ASSERT(!substream_on(r.stored()) && _from(r.stored()) == "main");
    RTF_ASSERT(r.saves == 2 && r.restarted.size() == 2 && r.searches == 1);
}

void test_r_substream_setup::test_a_setup_that_finds_none_leaves_the_main_stream()
{
    for(const string outcome : {"none", "throws"})
    {
        recorder r;
        r.cameras["cam-1"] = _camera();
        r.outcome = outcome;
        r_substream_setups setups(r.hooks());
        RTF_ASSERT(setups.request("cam-1", _change(nullptr, "sub")).set_up);
        setups.wait();
        auto now = r.stored();
        RTF_ASSERT(!substream_on(now));
        RTF_ASSERT(_status(now) == (outcome == "none" ? "none: no smaller stream" : "none: couldn't ask the camera"));
        RTF_ASSERT(now.record_from.is_null() && !record_from_sub(now));
        // It can be asked again.
        RTF_ASSERT(!setups.busy("cam-1"));
        r.outcome = "found";
        RTF_ASSERT(setups.request("cam-1", _change("on", nullptr)).set_up);
        setups.wait();
        RTF_ASSERT(substream_usable(r.stored()));
        // Turned on, not chosen to record from.
        RTF_ASSERT(r.stored().record_from.is_null());
    }
}

void test_r_substream_setup::test_one_setup_at_a_time_for_a_camera()
{
    recorder r;
    r.cameras["cam-1"] = _camera("cam-1");
    r.cameras["cam-2"] = _camera("cam-2");
    r.hold = true;
    {
        r_substream_setups setups(r.hooks());
        RTF_ASSERT(setups.request("cam-1", _change("on", nullptr)).ok);
        RTF_ASSERT(r.wait_for_search());
        RTF_ASSERT(setups.request("cam-1", _change("on", nullptr)).code == "busy");
        RTF_ASSERT(setups.request("cam-1", _change("off", nullptr)).code == "busy");
        RTF_ASSERT(setups.request("cam-1", _change(nullptr, "main")).code == "busy");
        RTF_ASSERT(r.saves == 0);
        // Another camera's is its own.
        RTF_ASSERT(setups.request("cam-2", _change("on", nullptr)).ok);
        RTF_ASSERT(setups.busy("cam-2"));
        r.let_go();
        setups.wait();
        RTF_ASSERT(!setups.busy("cam-1") && !setups.busy("cam-2"));
    }
    RTF_ASSERT(r.searches == 2);
    RTF_ASSERT(substream_usable(r.stored("cam-1")) && substream_usable(r.stored("cam-2")));
}

void test_r_substream_setup::test_a_setup_keeps_what_was_saved_meanwhile()
{
    recorder r;
    r.cameras["cam-1"] = _camera();
    r.hold = true;
    r_substream_setups setups(r.hooks());
    RTF_ASSERT(setups.request("cam-1", _change("on", nullptr)).ok);
    RTF_ASSERT(r.wait_for_search());
    {
        // The camera is renamed in its properties while the search runs.
        lock_guard<mutex> g(r.m);
        r.cameras["cam-1"].friendly_name.set_value("Driveway");
    }
    r.let_go();
    setups.wait();
    RTF_ASSERT(r.stored().friendly_name.value() == "Driveway");
    RTF_ASSERT(substream_usable(r.stored()));

    // And one removed meanwhile is not brought back.
    r.hold = true;
    r.searching = false;
    r.cameras["cam-1"].sub_mode.set_value("off");
    const int saves = r.saves;
    RTF_ASSERT(setups.request("cam-1", _change("on", nullptr)).set_up);
    RTF_ASSERT(r.wait_for_search());
    {
        lock_guard<mutex> g(r.m);
        r.cameras.erase("cam-1");
    }
    r.let_go();
    setups.wait();
    RTF_ASSERT(r.cameras.count("cam-1") == 0 && r.saves == saves);
}

void test_r_substream_setup::test_a_recorder_that_stops_saves_and_restarts_nothing()
{
    recorder r;
    r.cameras["cam-1"] = _camera("cam-1");
    r.cameras["cam-2"] = _camera_with_sub("cam-2");
    r.hold = true;
    r_substream_setups setups(r.hooks());
    RTF_ASSERT(setups.request("cam-1", _change(nullptr, "sub")).set_up);
    RTF_ASSERT(r.wait_for_search());

    // The recorder stops while the camera is still being asked: stop() waits for the search, which ends after it.
    thread stopping([&setups]{ setups.stop(); });
    // Once stopping, nothing new is taken, for any camera.
    bool refused = false;
    for(int i = 0; i < 2000 && !refused; ++i)
    {
        refused = setups.request("cam-2", _change(nullptr, "main")).code == "busy";
        if(!refused)
            this_thread::sleep_for(chrono::milliseconds(5));
    }
    RTF_ASSERT(refused);
    r.let_go();
    stopping.join();

    // The search found a stream that works, and none of it was saved; nothing was started again (in the recorder that
    // call waits on a thread that is going away). The camera is as it was.
    const int saved = r.saves;
    RTF_ASSERT(r.searches == 1);
    RTF_ASSERT(r.stored("cam-1").sub_mode.is_null() && r.stored("cam-1").record_from.is_null());
    RTF_ASSERT(find(r.restarted.begin(), r.restarted.end(), "cam-1") == r.restarted.end());
    RTF_ASSERT(!setups.busy("cam-1"));
    // And it stays stopped.
    RTF_ASSERT(setups.request("cam-1", _change("on", nullptr)).code == "busy");
    RTF_ASSERT(setups.request("cam-1", _change("auto", nullptr)).code == "invalid");
    RTF_ASSERT(r.saves == saved && r.searches == 1);
}

void test_r_substream_setup::test_a_change_is_stored_without_holding_up_the_camera_list()
{
    // While a change is being saved (a slow save, or a recording slow to start again), other cameras still read.
    recorder r;
    r.cameras["cam-1"] = _camera_with_sub("cam-1");
    r.cameras["cam-2"] = _camera("cam-2");
    r_substream_setups* inside = nullptr;
    bool read_inside = false;
    bool busy_inside = false;
    auto hooks = r.hooks();
    auto changed = hooks.changed;
    hooks.changed = [&](const string& id) {
        // From inside the hook: with the setups' lock held this would never return.
        read_inside = inside->view(_camera("cam-2")).sub_status.is_null();
        busy_inside = inside->busy(id) && inside->request(id, _change("on", nullptr)).code == "busy";
        changed(id);
    };
    r_substream_setups setups(hooks);
    inside = &setups;
    RTF_ASSERT(setups.request("cam-1", _change(nullptr, "sub")).ok);
    RTF_ASSERT(read_inside && busy_inside);
    RTF_ASSERT(_from(r.stored("cam-1")) == "sub");
    // A change that isn't a setup never reads as pending, and leaves nothing behind.
    RTF_ASSERT(!setups.busy("cam-1"));
    RTF_ASSERT(_status(setups.view(r.stored("cam-1"))) == "ok");

    // A save that throws leaves the camera free to be asked again.
    hooks.save_camera = [](const r_camera&) { throw runtime_error("disk"); };
    r_substream_setups failing(hooks);
    bool threw = false;
    try { failing.request("cam-1", _change(nullptr, "main")); } catch(const runtime_error&) { threw = true; }
    RTF_ASSERT(threw && !failing.busy("cam-1"));
}

// Motion found in the smaller stream (sub_analysis): only with a stream that is on and works. Asked alone it never
// turns one on; asked with "on" it waits for the setup.
void test_r_substream_setup::test_motion_in_it_needs_it_on()
{
    // It works: on and off again are all there is to do, and are asks by themselves.
    auto works = _camera_with_sub();
    auto plan = plan_substream_change(works, _motion(true), false);
    RTF_ASSERT(plan.ok && !plan.set_up && !plan.turn_off);
    RTF_ASSERT(apply_substream_change(works, plan));
    RTF_ASSERT(_motion_in_sub(works));
    RTF_ASSERT(!apply_substream_change(works, plan_substream_change(works, _motion(true), false)));
    RTF_ASSERT(apply_substream_change(works, plan_substream_change(works, _motion(false), false)));
    RTF_ASSERT(!_motion_in_sub(works));
    RTF_ASSERT(substream_on(works) && _from(works) == "(unset)");

    // No stream on: refused, and nothing is set up for it. Off is always allowed, and changes nothing here.
    auto none = _camera();
    plan = plan_substream_change(none, _motion(true), false);
    RTF_ASSERT(!plan.ok && plan.code == "substream_off");
    RTF_ASSERT(!apply_substream_change(none, plan));
    plan = plan_substream_change(none, _motion(false), false);
    RTF_ASSERT(plan.ok && !plan.set_up);
    RTF_ASSERT(!apply_substream_change(none, plan));
    RTF_ASSERT(none.sub_analysis.is_null());
    // One whose stream was turned off has none on either.
    auto was_on = _camera_with_sub();
    was_on.sub_mode.set_value("off");
    RTF_ASSERT(plan_substream_change(was_on, _motion(true), false).code == "substream_off");

    // Not in a stream that is being turned off; a setup under way is busy for this too.
    RTF_ASSERT(plan_substream_change(works, _motion(true, "off"), false).code == "invalid");
    RTF_ASSERT(plan_substream_change(works, _motion(true), true).code == "busy");

    // Turning the stream off leaves the choice, so it is there when the stream is turned on again; off with it is
    // stored.
    auto chosen = _camera_with_sub();
    chosen.sub_analysis.set_value(1);
    auto kept = chosen;
    RTF_ASSERT(apply_substream_change(kept, plan_substream_change(kept, _change("off", nullptr), false)));
    RTF_ASSERT(!substream_on(kept) && _motion_in_sub(kept));
    auto dropped = chosen;
    RTF_ASSERT(apply_substream_change(dropped, plan_substream_change(dropped, _motion(false, "off"), false)));
    RTF_ASSERT(!substream_on(dropped) && !_motion_in_sub(dropped));

    // Asked with "on" of a camera that has to be set up: stored only once a stream that works was found.
    auto c = _camera();
    plan = plan_substream_change(c, _motion(true, "on"), false);
    RTF_ASSERT(plan.ok && plan.set_up && plan.sub_analysis.value());
    RTF_ASSERT(!apply_substream_change(c, plan));
    RTF_ASSERT(c.sub_analysis.is_null());
    RTF_ASSERT(_motion_in_sub(substream_pending_view(c, plan)));

    auto probed = c;
    probed.sub_mode.set_value("on");
    probed.sub_status.set_value("ok");
    auto found = c;
    finish_substream_setup(found, probed, plan);
    RTF_ASSERT(substream_usable(found) && _motion_in_sub(found));

    substream_clear(probed, "no smaller stream");
    auto not_found = c;
    finish_substream_setup(not_found, probed, plan);
    RTF_ASSERT(!substream_on(not_found) && !_motion_in_sub(not_found));

    // A setup that wasn't asked about motion keeps the camera's choice when it finds a stream, and drops it when
    // there is none to find motion in.
    auto on_plan = plan_substream_change(was_on, _change("on", nullptr), false);
    auto again = was_on;
    again.sub_status.set_value("none: camera changed the stream");
    again.sub_analysis.set_value(1);
    on_plan = plan_substream_change(again, _change("on", nullptr), false);
    RTF_ASSERT(on_plan.ok && on_plan.set_up && on_plan.sub_analysis.is_null());
    auto refound = again;
    auto reprobed = _camera_with_sub();
    finish_substream_setup(refound, reprobed, on_plan);
    RTF_ASSERT(substream_usable(refound) && _motion_in_sub(refound));
    auto lost = again;
    substream_clear(reprobed, "no smaller stream");
    finish_substream_setup(lost, reprobed, on_plan);
    RTF_ASSERT(!_motion_in_sub(lost));
}

// A change that is saved restarts the camera's recording: for a few seconds after, the camera is starting, not
// stopped, for whoever reads its status while it has no recording to ask.
void test_r_substream_setup::test_a_saved_change_reads_as_restarting_for_a_while()
{
    recorder r;
    r.cameras["cam-1"] = _camera_with_sub();
    r.cameras["cam-1"].id = "cam-1";
    r_substream_setups setups(r.hooks());
    const auto before = std::chrono::steady_clock::now();
    RTF_ASSERT(!setups.restarting("cam-1"));

    // Nothing saved, nothing restarted.
    RTF_ASSERT(setups.request("cam-1", _motion(false)).ok);
    RTF_ASSERT(r.restarted.empty() && !setups.restarting("cam-1"));

    RTF_ASSERT(setups.request("cam-1", _motion(true)).ok);
    RTF_ASSERT(r.restarted.size() == 1);
    RTF_ASSERT(setups.restarting("cam-1"));
    RTF_ASSERT(!setups.restarting("cam-2"));
    // Only for that long.
    RTF_ASSERT(setups.restarting("cam-1", before + SUBSTREAM_RESTART_GRACE - std::chrono::seconds(1)));
    RTF_ASSERT(!setups.restarting("cam-1", std::chrono::steady_clock::now() + SUBSTREAM_RESTART_GRACE));
}

void test_r_substream_setup::test_an_unknown_camera()
{
    recorder r;
    r_substream_setups setups(r.hooks());
    auto plan = setups.request("nope", _change("on", nullptr));
    RTF_ASSERT(!plan.ok && plan.code == "no_camera");
    RTF_ASSERT(r.saves == 0 && r.searches == 0 && !setups.busy("nope"));
}

// A camera isn't asked while a different device answers at its address. What needs no question still works.
void test_r_substream_setup::test_a_camera_whose_address_another_device_has()
{
    recorder r;
    r.cameras["cam-1"] = _camera_with_sub();
    r.cameras["cam-2"] = _camera();
    r.cameras["cam-2"].id = "cam-2";
    auto hooks = r.hooks();
    bool held = true;
    hooks.address_held = [&held](const string&) { return held; };
    r_substream_setups setups(hooks);

    auto refused = setups.request("cam-2", _change("on", nullptr));
    RTF_ASSERT(!refused.ok && refused.code == "address_held");
    RTF_ASSERT(r.saves == 0 && r.searches == 0);
    RTF_ASSERT(setups.request("cam-1", _change("off", nullptr)).ok);
    RTF_ASSERT(!substream_on(r.stored()) && r.searches == 0);

    // And once the camera is back, the same request sets it up.
    held = false;
    RTF_ASSERT(setups.request("cam-2", _change("on", nullptr)).ok);
    RTF_ASSERT(r.wait_for_search());
    setups.stop();
}
