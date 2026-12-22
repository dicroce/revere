#include "test_r_tier_controller.h"
#include "r_vss/r_tier_controller.h"
#include <string>

using namespace r_vss;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_tier_controller);

typedef r_tier_controller T;

static const int64_t MIN = 60 * 1000;

// One motion event at t (10 s long): MOG2 saw it; the camera reported motion
// if `camera`, YOLO found a person if `person` (else a car, unless not
// `confirmed`: YOLO found nothing), the camera said person if `camera_person`.
static void _event(T& t, const string& id, int64_t at, bool camera, bool person = false, bool camera_person = false, bool confirmed = true)
{
    if (camera)
    {
        t.camera_motion(id, true, at + 500);
        t.camera_motion(id, false, at + 9000);
    }
    if (camera_person)
    {
        t.camera_class(id, "person", true, at + 1500);
        t.camera_class(id, "person", false, at + 8000);
    }
    t.mog2_event(id, at, at + 10000);
    if (person)
        t.yolo_detection(id, "person", at + 4000);
    else if (confirmed)
        t.yolo_detection(id, "car", at + 4000);
}

// n events a minute apart from `from`, all matching, then ticks to settle.
static int64_t _events(T& t, const string& id, int64_t from, int n, bool person = false, bool camera_person = false)
{
    int64_t at = from;
    for (int i = 0; i < n; ++i, at += MIN)
    {
        _event(t, id, at, true, person, camera_person);
        t.tick(at + 10000);
    }
    t.tick(at + T::VERIFY_DELAY_MS);
    return at + T::VERIFY_DELAY_MS;
}

void test_r_tier_controller::test_no_subscription_stays_tier_1()
{
    T t;
    _events(t, "a", 10 * MIN, 10);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    RTF_ASSERT_EQUAL(t.tier("unknown"), (int)motion_tier_1);
}

void test_r_tier_controller::test_matching_motion_moves_to_tier_3()
{
    T t;
    t.subscription("a", true, 0);
    t.tick(0);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);

    auto now = _events(t, "a", 10 * MIN, (int)T::MIN_EVENTS - 1);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);  // one short

    now = _events(t, "a", now + MIN, 1);
    auto changed = t.tick(now);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_3);
    auto st = t.status("a");
    RTF_ASSERT_EQUAL(st.checked, (int)T::MIN_EVENTS);
    RTF_ASSERT_EQUAL(st.matched, (int)T::MIN_EVENTS);
    RTF_ASSERT(st.automatic);
}

void test_r_tier_controller::test_matching_person_moves_to_tier_2()
{
    T t;
    t.subscription("a", true, 0);
    _events(t, "a", 10 * MIN, 4);
    _events(t, "a", 20 * MIN, 4, true, true);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);
    RTF_ASSERT_EQUAL(t.status("a").person_checked, 4);
    RTF_ASSERT_EQUAL(t.status("a").person_matched, 4);

    // People YOLO found but the camera didn't report: tier 3.
    T u;
    u.subscription("b", true, 0);
    _events(u, "b", 10 * MIN, 4);
    _events(u, "b", 20 * MIN, 4, true, false);
    RTF_ASSERT_EQUAL(u.tier("b"), (int)motion_tier_3);
}

void test_r_tier_controller::test_missed_events_stay_tier_1()
{
    T t;
    t.subscription("a", true, 0);
    int64_t at = 10 * MIN;
    for (int i = 0; i < 10; ++i, at += MIN)
    {
        _event(t, "a", at, i % 3 != 0);   // misses 4 of 10
        t.tick(at + 10000);
    }
    t.tick(at + T::VERIFY_DELAY_MS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    auto st = t.status("a");
    RTF_ASSERT_EQUAL(st.checked, 10);
    RTF_ASSERT_EQUAL(st.matched, 6);
    RTF_ASSERT(st.reason.find("detection zones") != string::npos);
}

void test_r_tier_controller::test_waits_for_stable_subscription()
{
    T t;
    t.subscription("a", true, 0);
    auto now = _events(t, "a", 10 * MIN, (int)T::MIN_EVENTS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_3);

    // Down briefly (less than DOWN_MS): stays; then back up.
    t.subscription("a", false, now);
    t.tick(now + T::DOWN_MS - 1);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_3);
    t.subscription("a", true, now + T::DOWN_MS - 1);
    t.tick(now + T::DOWN_MS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_3);
}

void test_r_tier_controller::test_down_falls_back_and_returns()
{
    T t;
    t.subscription("a", true, 0);
    auto now = _events(t, "a", 10 * MIN, (int)T::MIN_EVENTS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_3);

    t.subscription("a", false, now);
    auto changed = t.tick(now + T::DOWN_MS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    RTF_ASSERT_EQUAL(changed.size(), (size_t)1);

    // Back up: tier 1 until it has stayed up for STABLE_MS, then straight back
    // (the camera's events were already verified).
    int64_t up_at = now + 10 * MIN;
    t.subscription("a", true, up_at);
    t.tick(up_at + T::STABLE_MS - 1);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    t.camera_motion("a", true, up_at + 1000);  // not silent
    t.camera_motion("a", false, up_at + 5000);
    t.tick(up_at + T::STABLE_MS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_3);
}

void test_r_tier_controller::test_silence_checks_again()
{
    T t;
    t.subscription("a", true, 0);
    auto now = _events(t, "a", 10 * MIN, (int)T::MIN_EVENTS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_3);

    t.tick(now + T::SILENCE_MS - 1);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_3);
    t.tick(now + T::SILENCE_MS + T::VERIFY_DELAY_MS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    RTF_ASSERT_EQUAL(t.status("a").checked, 0);  // from scratch
}

void test_r_tier_controller::test_outage_events_not_counted()
{
    T t;
    t.subscription("a", false, 0);
    int64_t at = 10 * MIN;
    for (int i = 0; i < 10; ++i, at += MIN)
    {
        _event(t, "a", at, false);
        t.tick(at + 10000);
    }
    t.tick(at + T::VERIFY_DELAY_MS);
    RTF_ASSERT_EQUAL(t.status("a").checked, 0);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
}

// MOG2 events YOLO found nothing in (light, shadows) don't count, either way.
void test_r_tier_controller::test_unconfirmed_events_ignored()
{
    T t;
    t.subscription("a", true, 0);
    int64_t at = 10 * MIN;
    for (int i = 0; i < 10; ++i, at += MIN)
    {
        _event(t, "a", at, false, false, false, false);   // the camera ignored it, YOLO found nothing
        t.tick(at + 10000);
    }
    // Classes no one acts on don't confirm an event either.
    _event(t, "a", at, false, false, false, false);
    t.yolo_detection("a", "bowl", at + 4000);
    at += MIN;
    t.tick(at + T::VERIFY_DELAY_MS);
    RTF_ASSERT_EQUAL(t.status("a").checked, 0);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);

    // Real ones it reported: verified, the empty ones notwithstanding.
    _events(t, "a", at + MIN, (int)T::MIN_EVENTS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_3);
    RTF_ASSERT_EQUAL(t.verified_tier("a"), (int)motion_tier_3);
}

// Verified for tier 3 before meeting three people: the detection pass's
// sessions are its person checks, and matching ones earn it tier 2.
void test_r_tier_controller::test_tier_3_earns_tier_2()
{
    T t;
    t.subscription("a", true, 0);
    auto now = _events(t, "a", 10 * MIN, (int)T::MIN_EVENTS);   // cars only
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_3);

    t.pass_session("a", true, true);
    t.pass_session("a", false, false);   // no person found: not a check
    t.pass_session("a", true, true);
    t.tick(now + 1000);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_3);   // two isn't enough

    t.pass_session("a", true, true);
    t.tick(now + 2000);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);
    RTF_ASSERT_EQUAL(t.verified_tier("a"), (int)motion_tier_2);
    RTF_ASSERT_EQUAL(t.status("a").person_checked, 3);

    // A camera that misses people stays on tier 3.
    T u;
    u.subscription("b", true, 0);
    now = _events(u, "b", 10 * MIN, (int)T::MIN_EVENTS);
    for (int i = 0; i < 5; ++i)
        u.pass_session("b", true, i == 0);
    u.tick(now + 1000);
    RTF_ASSERT_EQUAL(u.tier("b"), (int)motion_tier_3);
}

// A verification saved before a restart: back on that tier once the
// subscription has stayed up, with nothing checked again.
void test_r_tier_controller::test_restore()
{
    T t;
    t.restore("a", 2, 0);
    t.restore("b", 7, 0);   // not a tier: ignored
    t.subscription("a", true, 1000);
    t.subscription("b", true, 1000);
    // Back on its tier as soon as this run's subscription is up: no checking again, and no STABLE_MS wait.
    t.tick(1000);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);
    RTF_ASSERT_EQUAL(t.status("a").checked, 0);
    RTF_ASSERT_EQUAL(t.tier("b"), (int)motion_tier_1);
    RTF_ASSERT_EQUAL(t.verified_tier("b"), 0);

    // The silence check counts from the restore, not from long ago.
    t.tick(T::SILENCE_MS - 1);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);
    t.tick(T::SILENCE_MS + 1);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    RTF_ASSERT_EQUAL(t.verified_tier("a"), 0);   // to be saved as unverified
}

// After a restart the camera's reports are the motion as soon as its subscription is up: one switch off tier 1 (MOG2
// stops, the camera's events take over), so an event then is the camera's alone, not MOG2's too, and the camera
// doesn't flip between the two while its subscription stays up.
void test_r_tier_controller::test_restore_switches_once_when_subscribed()
{
    T t;
    t.restore("a", 2, 0);
    t.restore("c", 3, 0);
    // The first tick, before the subscriptions are reported: tier 1, MOG2.
    RTF_ASSERT(t.tick(0).empty());
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);

    t.subscription("a", true, 2000);
    t.subscription("c", true, 2000);
    auto changed = t.tick(2000);
    RTF_ASSERT_EQUAL(changed.size(), (size_t)2);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);
    RTF_ASSERT_EQUAL(t.tier("c"), (int)motion_tier_3);

    // An event ten seconds after the start, as on the camera that lost one: reported while on tier 2.
    t.camera_motion("a", true, 10000);
    t.camera_class("a", "person", true, 10500);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);
    t.camera_class("a", "person", false, 14000);
    t.camera_motion("a", false, 15000);

    // Every tick through the trial and past it: no further switch.
    for (int64_t now = 4000; now <= 2000 + T::STABLE_MS + 10 * 1000; now += 2000)
        RTF_ASSERT(t.tick(now).empty());
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);
    RTF_ASSERT_EQUAL(t.tier("c"), (int)motion_tier_3);
}

// A restored camera whose subscription doesn't come up (or isn't reported) stays with MOG2.
void test_r_tier_controller::test_restore_without_subscription_stays_tier_1()
{
    T t;
    t.restore("a", 2, 0);
    t.restore("b", 2, 0);
    t.subscription("a", false, 1000);
    for (int64_t now = 1000; now <= 1000 + T::STABLE_MS + T::DOWN_MS; now += 2000)
        RTF_ASSERT(t.tick(now).empty());
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    RTF_ASSERT(t.status("a").reason.find("down") != string::npos);
    RTF_ASSERT_EQUAL(t.tier("b"), (int)motion_tier_1);
    RTF_ASSERT_EQUAL(t.verified_tier("a"), (int)motion_tier_2);   // still verified: not checked again

    // Up at last, still the first time this run: back on its tier at once.
    int64_t up_at = 1000 + T::STABLE_MS + T::DOWN_MS + 2000;
    t.subscription("a", true, up_at);
    t.tick(up_at);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);
}

// Created, but its pulls never work: the camera accepted the subscription (so it's up), and each pull fails, two 25 s
// timeouts before it's called down. Nothing has come back, so the camera stays with MOG2 throughout, and goes to its
// tier once a later subscription answers.
void test_r_tier_controller::test_restore_waits_for_the_subscription_to_answer()
{
    T t;
    t.restore("a", 2, 0);
    for (int64_t now = 1000; now <= 52000; now += 2000)
    {
        t.subscription("a", true, now, false);
        RTF_ASSERT(t.tick(now).empty());
    }
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);

    // Called down after the second failed pull, and retried after a backoff: still tier 1.
    t.subscription("a", false, 52000);
    for (int64_t now = 52000; now <= 52000 + T::DOWN_MS + 10000; now += 2000)
        RTF_ASSERT(t.tick(now).empty());

    // A new subscription whose first pull comes back: its tier at once.
    int64_t up_at = 52000 + T::DOWN_MS + 12000;
    t.subscription("a", true, up_at, false);
    t.tick(up_at);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    t.subscription("a", true, up_at + 300, true);
    t.tick(up_at + 2000);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);
}

// A subscription that fails soon after the restart: back to MOG2 at the next tick, not after DOWN_MS (the camera
// would have no motion detection for that minute), and then it waits for STABLE_MS like any camera.
void test_r_tier_controller::test_restore_drop_on_trial_falls_back_at_once()
{
    T t;
    t.restore("a", 2, 0);
    t.subscription("a", true, 1000);
    t.tick(1000);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);

    t.subscription("a", false, 30000);
    auto changed = t.tick(30000);
    RTF_ASSERT_EQUAL(changed.size(), (size_t)1);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    RTF_ASSERT(t.status("a").reason.find("dropped soon after the restart") != string::npos);

    int64_t up_at = 40000;
    t.subscription("a", true, up_at);
    t.tick(up_at);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    t.tick(up_at + T::STABLE_MS - 1);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    t.camera_motion("a", true, up_at + 1000);  // not silent
    t.camera_motion("a", false, up_at + 5000);
    t.tick(up_at + T::STABLE_MS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);
}

// Once the subscription has stayed up for STABLE_MS the trial is over: a short drop is ridden out as always.
void test_r_tier_controller::test_restore_after_trial_waits_out_a_drop()
{
    T t;
    t.restore("a", 2, 0);
    t.subscription("a", true, 1000);
    t.tick(1000);
    t.tick(1000 + T::STABLE_MS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);

    int64_t down_at = 1000 + T::STABLE_MS + 1000;
    t.subscription("a", false, down_at);
    t.tick(down_at);
    t.tick(down_at + T::DOWN_MS - 1);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);
    t.tick(down_at + T::DOWN_MS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
}

// The subscription's first answer is an event (a push camera's first notification, or a long pull that comes back with
// it). The camera stays on tier 1 until the event is over, so MOG2 isn't stopped part way through it, and then goes.
void test_r_tier_controller::test_restore_first_answer_is_an_event()
{
    T t;
    t.restore("a", 2, 0);
    t.subscription("a", true, 1000, false);
    t.tick(1000);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);

    t.camera_motion("a", true, 120000);
    t.camera_class("a", "vehicle", true, 120400);
    t.mog2_window("a", true);
    t.subscription("a", true, 120500, true);
    RTF_ASSERT(t.tick(121000).empty());
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    RTF_ASSERT(t.status("a").reason.find("once the motion going on now ends") != string::npos);

    // The camera's motion report ends, its vehicle and MOG2's window are still open: still waiting.
    t.camera_motion("a", false, 127000);
    RTF_ASSERT(t.tick(127500).empty());
    // MOG2's window closes; the vehicle alone is still open: still waiting.
    t.mog2_window("a", false);
    RTF_ASSERT(t.tick(128500).empty());
    t.camera_class("a", "vehicle", false, 129000);
    auto changed = t.tick(131000);
    RTF_ASSERT_EQUAL(changed.size(), (size_t)1);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);
}

// Any change waits for the motion, not only the return after a restart: here, back after an outage.
void test_r_tier_controller::test_a_change_waits_for_mog2s_window()
{
    T t;
    t.subscription("a", true, 0);
    auto now = _events(t, "a", 10 * MIN, (int)T::MIN_EVENTS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_3);
    t.subscription("a", false, now);
    t.tick(now + T::DOWN_MS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);

    int64_t up_at = now + 10 * MIN;
    t.subscription("a", true, up_at);
    t.mog2_window("a", true);
    t.tick(up_at + T::STABLE_MS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    t.mog2_window("a", false);
    t.tick(up_at + T::STABLE_MS + 2000);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_3);
}

// A busy street is never quiet: the change waits HOLD_MS from when it was due, then goes ahead.
void test_r_tier_controller::test_constant_motion_holds_a_change_for_hold_ms()
{
    T t;
    t.restore("a", 2, 0);
    t.camera_motion("a", true, 500);
    t.mog2_window("a", true);
    t.subscription("a", true, 1000);
    for (int64_t now = 1000; now < 1000 + T::HOLD_MS; now += 2000)
        RTF_ASSERT(t.tick(now).empty());
    t.tick(1000 + T::HOLD_MS - 1);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    auto changed = t.tick(1000 + T::HOLD_MS);
    RTF_ASSERT_EQUAL(changed.size(), (size_t)1);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);
}

// A fall back because the camera's events are down doesn't wait for the motion: nothing else would see it.
void test_r_tier_controller::test_events_down_fall_back_mid_motion()
{
    // On trial after a restart: back to tier 1 at the next tick.
    T t;
    t.restore("a", 2, 0);
    t.subscription("a", true, 1000);
    t.tick(1000);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);
    t.camera_motion("a", true, 20000);
    t.camera_class("a", "person", true, 20500);
    t.subscription("a", false, 30000);
    t.tick(30000);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);

    // After the trial: back to tier 1 at DOWN_MS, the camera's report still open.
    T u;
    u.restore("a", 2, 0);
    u.subscription("a", true, 1000);
    u.tick(1000);
    u.tick(1000 + T::STABLE_MS);
    u.camera_motion("a", true, 1000 + T::STABLE_MS + 1000);
    int64_t down_at = 1000 + T::STABLE_MS + 2000;
    u.subscription("a", false, down_at);
    u.tick(down_at + T::DOWN_MS - 1);
    RTF_ASSERT_EQUAL(u.tier("a"), (int)motion_tier_2);
    u.tick(down_at + T::DOWN_MS);
    RTF_ASSERT_EQUAL(u.tier("a"), (int)motion_tier_1);
}

void test_r_tier_controller::test_forced_tiers()
{
    T t;
    t.set_setting("a", "2");
    t.tick(0);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);  // no subscription yet

    t.subscription("a", true, 1000);
    t.tick(1000);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_2);  // no verification needed
    RTF_ASSERT(!t.status("a").automatic);

    t.subscription("a", false, 2000);
    t.tick(2000 + T::DOWN_MS);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);  // down: MOG2 takes over

    t.set_setting("a", "1");
    t.subscription("a", true, 3 * MIN);
    t.tick(3 * MIN);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);

    t.set_setting("a", "3");
    t.tick(4 * MIN);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_3);

    t.set_setting("a", "auto");
    t.tick(5 * MIN);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);  // automatic: not verified yet
}

void test_r_tier_controller::test_status_without_detector()
{
    // Tier 3 says it gets no detections; tiers 1 and 2 don't need the plugin's
    // detection pass, so they read as before.
    r_tier_status s;
    s.tier = motion_tier_3;
    s.reason = "the camera's motion events match Revere's; Revere finds the objects";
    s.checked = 7;
    auto out = tier_status_without_detector(s);
    RTF_ASSERT(out.tier == motion_tier_3);
    RTF_ASSERT(out.reason == "the camera's motion events match Revere's; Revere finds the objects; but no object detection plugin is loaded, so its motion gets no detections");
    RTF_ASSERT_EQUAL(out.checked, 7);

    r_tier_status empty;
    empty.tier = motion_tier_3;
    RTF_ASSERT(tier_status_without_detector(empty).reason == "but no object detection plugin is loaded, so its motion gets no detections");

    for(int tier : {(int)motion_tier_1, (int)motion_tier_2})
    {
        r_tier_status other;
        other.tier = tier;
        other.reason = "why";
        RTF_ASSERT(tier_status_without_detector(other).reason == "why");
    }
}

// A camera's own report on the bus (source "camera") is what YOLO is checked
// against, not a YOLO find: it confirms no MOG2 event and is no person check.
void test_r_tier_controller::test_camera_reports_are_not_yolo()
{
    T t;
    t.subscription("a", true, 0);
    int64_t at = 10 * MIN;
    for (int i = 0; i < 10; ++i, at += MIN)
    {
        _event(t, "a", at, true, false, true, false);   // the camera reported motion and a person; YOLO found nothing
        t.yolo_detection("a", "person", at + 4000, "camera");
        t.tick(at + 10000);
    }
    t.tick(at + T::VERIFY_DELAY_MS);
    RTF_ASSERT_EQUAL(t.status("a").checked, 0);
    RTF_ASSERT_EQUAL(t.status("a").person_checked, 0);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);

    // The same from YOLO checks them.
    at += MIN;
    _event(t, "a", at, true, false, true, false);
    t.yolo_detection("a", "person", at + 4000, "");
    t.tick(at + 10000 + T::VERIFY_DELAY_MS);
    RTF_ASSERT_EQUAL(t.status("a").checked, 1);
    RTF_ASSERT_EQUAL(t.status("a").person_checked, 1);
}

// A camera whose events aren't available (no service, or it said it doesn't support them) is "none", not "down": the tier
// stays Revere's own, and the status says why instead of "checking the camera's events" for ever.
void test_r_tier_controller::test_unavailable_events_say_so()
{
    // The subscription state the keeper reports.
    RTF_ASSERT_EQUAL(tier_subscription_state(false, false, false), -1);     // no events object at all
    RTF_ASSERT_EQUAL(tier_subscription_state(true, true, false), 1);        // up
    RTF_ASSERT_EQUAL(tier_subscription_state(true, false, false), 0);       // down: expected back
    RTF_ASSERT_EQUAL(tier_subscription_state(true, false, true), -1);       // no events service, or "not supported"
    RTF_ASSERT_EQUAL(tier_subscription_state(true, true, true), 1);         // up wins

    // With -1 the controller is never told of a subscription: it has none to check, and says why.
    T t;
    t.set_setting("a", "auto");
    t.tick(0);
    auto st = t.status("a");
    RTF_ASSERT_EQUAL(st.tier, (int)motion_tier_1);
    RTF_ASSERT(st.reason.find("aren't available") != string::npos);
    RTF_ASSERT(st.reason.find("Revere detects the motion itself") != string::npos);
    RTF_ASSERT(st.reason.find("checking") == string::npos);
    RTF_ASSERT_EQUAL(st.checked, 0);
    // Set to the camera's events, with none to give: Revere's own, and it says so.
    t.set_setting("a", "2");
    t.tick(MIN);
    RTF_ASSERT_EQUAL(t.tier("a"), (int)motion_tier_1);
    RTF_ASSERT(t.status("a").reason.find("aren't available") != string::npos);

    // A camera that is down (a subscription that was reported) still reads as checking.
    T d;
    d.subscription("b", false, 0);
    d.tick(MIN);
    RTF_ASSERT(d.status("b").reason.find("checking") != string::npos);
}

// A doorbell whose motion and person events match Revere's runs on tier 3, not 2: Revere's YOLO looks at its motion,
// as a doorbell's own person events can miss someone at the door. Its verification is kept, and a forced tier 2 holds.
void test_r_tier_controller::test_a_doorbell_stays_on_tier_3()
{
    T t;
    t.set_doorbell("door", true);
    t.subscription("door", true, 0);
    _events(t, "door", 10 * MIN, 4);
    auto now = _events(t, "door", 20 * MIN, 4, true, true);
    RTF_ASSERT_EQUAL(t.tier("door"), (int)motion_tier_3);
    RTF_ASSERT_EQUAL(t.verified_tier("door"), (int)motion_tier_2);   // saved as verified
    RTF_ASSERT(t.status("door").automatic);
    RTF_ASSERT(t.status("door").reason.find("a doorbell") == 0);

    // Its tier 3 person checks match too: still tier 3.
    for (int i = 0; i < 3; ++i)
        t.pass_session("door", true, true);
    t.tick(now + 1000);
    RTF_ASSERT_EQUAL(t.tier("door"), (int)motion_tier_3);

    // No longer a doorbell: tier 2, with nothing checked again.
    t.set_doorbell("door", false);
    auto changed = t.tick(now + 2000);
    RTF_ASSERT_EQUAL(t.tier("door"), (int)motion_tier_2);
    RTF_ASSERT(changed.size() == 1 && changed[0] == "door");
    RTF_ASSERT_EQUAL(t.status("door").reason, string("the camera's motion and person events match Revere's"));

    // Forced to tier 2 in its settings: honored.
    t.set_doorbell("door", true);
    t.set_setting("door", "2");
    t.tick(now + 3000);
    RTF_ASSERT_EQUAL(t.tier("door"), (int)motion_tier_2);
    RTF_ASSERT(!t.status("door").automatic);

    // Restored after a restart as verified for tier 2: tier 3, once its subscription is stable.
    T u;
    u.set_doorbell("door", true);
    u.restore("door", 2, 0);
    u.subscription("door", true, 1000);
    u.tick(1000 + T::STABLE_MS);
    RTF_ASSERT_EQUAL(u.tier("door"), (int)motion_tier_3);
    RTF_ASSERT_EQUAL(u.verified_tier("door"), (int)motion_tier_2);

    // A doorbell verified only for tier 3 (its person events not shown to match): tier 3, as any camera.
    T v;
    v.set_doorbell("door", true);
    v.subscription("door", true, 0);
    _events(v, "door", 10 * MIN, (int)T::MIN_EVENTS);
    RTF_ASSERT_EQUAL(v.tier("door"), (int)motion_tier_3);
    RTF_ASSERT_EQUAL(v.verified_tier("door"), (int)motion_tier_3);
}
