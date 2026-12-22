
#ifndef __r_vss_r_tier_controller_h
#define __r_vss_r_tier_controller_h

#include "r_utils/r_macro.h"
#include <cstdint>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace r_vss
{

// Where a camera's motion and object classes come from:
//  1: Revere's own: MOG2 motion, YOLO on it (today).
//  2: the camera's: its motion events and its own person/vehicle/animal events.
//  3: the camera's motion events, with Revere's YOLO detection pass on them.
enum r_motion_tier
{
    motion_tier_1 = 1,
    motion_tier_2 = 2,
    motion_tier_3 = 3
};

struct r_tier_status
{
    int tier {motion_tier_1};
    bool automatic {true};      // false: forced by the user
    std::string reason;         // why it is on this tier, for the UI and logs
    int checked {0};            // MOG2 events YOLO found something in, compared with the camera's events
    int matched {0};            // of those, ones the camera also reported
    int person_checked {0};     // events where YOLO found a person (MOG2's, or the detection pass's on tier 3)
    int person_matched {0};     // of those, ones where the camera reported a person too
};

// The status as shown when no object detection plugin is loaded: a camera on
// tier 3 then gets no detections, only its own motion, and its reason says so.
// Other tiers are unchanged.
R_API r_tier_status tier_status_without_detector(const r_tier_status& status);

// Chooses each camera's tier (milestone 5), by verifying the camera's events
// rather than trusting what it advertises (Driveway advertised motion and
// people while a no-alarm area kept it silent). No threads and no clock: the
// caller reports what happened and when, and calls tick() regularly.
//
// Automatic (the default):
//  - Every camera starts on tier 1. Each finished MOG2 event in which YOLO
//    found a person, vehicle or animal is checked VERIFY_DELAY_MS after it
//    ends (YOLO's result comes after the event): did the camera report motion
//    within MATCH_SLACK_MS of it, and, when YOLO found a person, did the
//    camera report a person? MOG2 events YOLO found nothing in (light, shadows,
//    a screen) don't count either way: a camera is right to ignore them, and
//    on 2026-10-19 they were half of desk's events, which held it on tier 1
//    all day although it reported every real one.
//  - Once at least MIN_EVENTS of the last WINDOW events were checked, at least
//    MATCH_RATE of them matched, and the subscription has been up for
//    STABLE_MS, the camera moves up: to tier 2 if at least MIN_PERSON_EVENTS
//    had a person and the camera reported MATCH_RATE of them, else tier 3.
//  - It drops back to tier 1 when its subscription has been down for
//    DOWN_MS (MOG2 takes over: motion never stops), or when the camera has
//    reported no motion for SILENCE_MS (it may have gone quiet the way
//    Driveway did; tier 1 checks it again from scratch).
//  - A camera verified for tier 3 moves to tier 2 once its person reports
//    are shown to match: on tier 3 the detection pass runs YOLO on the
//    camera's motion, and each of its sessions with a person in it is a
//    person check (pass_session). Five events can verify a camera before it
//    has met three people, and with MOG2 off there'd be no other way up.
//  - A doorbell isn't moved to tier 2 automatically: verified for it, it runs on tier 3, so Revere's YOLO looks at
//    every motion the camera reports. A person the camera misses at a doorbell is a visitor missed, and a doorbell's
//    own person events can miss one (it sent only motion while someone stood at the door). Its verification is kept
//    as it is, so a camera that stops being a doorbell goes to tier 2 then. Forced tiers are unchanged.
//  - The verified tier outlives a restart: the caller saves verified_tier()
//    and gives it back with restore(); the camera returns to it, without
//    checking again, as soon as this run's subscription is up and has
//    answered (a pull came back, even empty: an ONVIF subscription counts as
//    up as soon as the camera accepts it, and pulls that then fail can take two
//    25 s timeouts to bring it down, with MOG2 stopped meanwhile). Waiting
//    STABLE_MS there would leave it on tier 1 just when MOG2 has only started
//    (its first frames build its picture of the scene and find nothing), and
//    the camera's own reports aren't used on tier 1: an event in the first
//    minutes after a restart was lost. Until the subscription has stayed up
//    for STABLE_MS it is on trial: if it drops, the camera is back on tier 1
//    at once rather than after DOWN_MS, and it returns as any camera does.
//  - STABLE_MS otherwise guards against a subscription that comes up and
//    fails again (a camera can accept the subscription and then fail its
//    first pull): off tier 1 MOG2 is stopped, so each such failure would
//    leave the camera without motion detection until DOWN_MS passed and MOG2
//    had started again.
//  - A camera doesn't change tier in the middle of motion: while the camera
//    has a motion or class report open, or MOG2 has a window open
//    (mog2_window), a change waits for it to end, so one source sees the
//    whole event (a camera whose first answer after a restart is an event
//    would otherwise lose it: tier 1 doesn't use the camera's report of it,
//    and the switch stops MOG2 part way through). It waits at most HOLD_MS
//    (a busy street is never quiet); then the change goes ahead, and the
//    event going on is cut there. A fall back to tier 1 because the camera's
//    events are down doesn't wait (they ended the camera's open reports as
//    they went down, and nothing else would see the motion).
// A forced tier 2 or 3 also falls back to tier 1 while the subscription is
// down; forced tier 1 stays.
class r_tier_controller
{
public:
    enum
    {
        WINDOW = 20,
        MIN_EVENTS = 5,
        MIN_PERSON_EVENTS = 3,
        MATCH_SLACK_MS = 3000,
        VERIFY_DELAY_MS = 30000,
        STABLE_MS = 5 * 60 * 1000,
        DOWN_MS = 60 * 1000,
        HOLD_MS = 60 * 1000,
        SILENCE_MS = 12 * 60 * 60 * 1000
    };
    static constexpr double MATCH_RATE = 0.8;

    // "auto" (or empty) or "1", "2", "3"; anything else counts as auto.
    R_API void set_setting(const std::string& camera_id, const std::string& setting);
    // Whether the camera is a doorbell (r_disco::camera_kind): automatic, it goes no further than tier 3.
    R_API void set_doorbell(const std::string& camera_id, bool doorbell);

    // The camera has a working event subscription (state "subscribed") or not.
    // A camera never reported on (no subscription at all) stays on tier 1.
    // answered: the subscription has delivered something (a pull came back, even empty; a notification arrived). Only
    // the return after a restart waits for it.
    R_API void subscription(const std::string& camera_id, bool up, int64_t now_ms, bool answered = true);

    R_API void camera_motion(const std::string& camera_id, bool active, int64_t now_ms);
    // Whether MOG2 has a motion window open for the camera now (tier 1).
    R_API void mog2_window(const std::string& camera_id, bool open);
    R_API void camera_class(const std::string& camera_id, const std::string& what, bool active, int64_t now_ms);

    // A finished MOG2 event (only tier 1 cameras run MOG2).
    R_API void mog2_event(const std::string& camera_id, int64_t start_ms, int64_t end_ms);

    // A detection put on the bus (tier 1: from the motion plugin), with its
    // source (r_detection::source). A camera's own report ("camera") is ignored:
    // it is what YOLO's finds are checked against, not one of them.
    R_API void yolo_detection(const std::string& camera_id, const std::string& class_name, int64_t ts, const std::string& source = std::string());

    // A detection pass session (tier 3): whether YOLO found a person in it, and
    // whether the camera reported one.
    R_API void pass_session(const std::string& camera_id, bool yolo_person, bool camera_person);

    // Automatic verification, to save across restarts: 2 or 3 once verified, 0 not.
    R_API int verified_tier(const std::string& camera_id) const;
    // A verification saved before a restart (2 or 3; anything else is ignored).
    R_API void restore(const std::string& camera_id, int verified_tier, int64_t now_ms);

    // Checks due MOG2 events and moves cameras between tiers. Returns the
    // cameras whose tier changed.
    R_API std::vector<std::string> tick(int64_t now_ms);

    R_API int tier(const std::string& camera_id) const;
    R_API r_tier_status status(const std::string& camera_id) const;

    R_API void remove(const std::string& camera_id);

private:
    struct _span { int64_t start {0}; int64_t end {0}; };  // end 0 = still going
    struct _check { bool motion {false}; bool person {false}; bool camera_person {false}; };
    struct _camera
    {
        int forced {0};                       // 0 = automatic
        bool doorbell {false};
        bool known {false};                   // a subscription has been reported
        bool up {false};
        bool answered {false};                // up, and it has delivered something
        int64_t up_since {0}, down_since {0};
        int64_t last_motion_ms {0};           // the camera's last motion start or end
        int tier {motion_tier_1};
        int verified_tier {0};                // automatic: 2 or 3 once verified, 0 until then
        int64_t verified_at {0};
        bool restored {false};                // verified before a restart, and not yet back on its tier
        bool on_trial {false};                // back on it without the STABLE_MS wait, and not yet up that long
        std::set<std::string> open_classes;   // the camera's class reports open now
        bool mog2_open {false};               // MOG2 has a window open
        bool urgent {false};                  // this tick's decision is a fall back because the events are down
        int64_t held_since {0};               // a change has waited for the motion to end since then (0: none waiting)
        std::string reason {"checking the camera's events against Revere's"};
        std::deque<_span> motion, person;     // the camera's recent spans
        std::deque<std::pair<int64_t, int64_t>> pending;  // MOG2 events waiting to be checked
        std::deque<int64_t> yolo_person;      // when YOLO found a person
        std::deque<int64_t> yolo_found;       // when YOLO found a person, vehicle or animal
        std::deque<_check> window;
        std::deque<bool> person_checks;       // for each event YOLO found a person in: did the camera report one
    };

    static r_tier_status status_of(const _camera& c);
    static bool _overlaps(const std::deque<_span>& spans, int64_t start, int64_t end, int64_t now_ms);
    void _check_pending(_camera& c, int64_t now_ms);
    void _verify(_camera& c);
    static bool _person_ok(const _camera& c);
    static bool _busy(const _camera& c);
    int _decide(_camera& c, int64_t now_ms);
    void _prune(_camera& c, int64_t now_ms);

    std::map<std::string, _camera> _cameras;
};

// What the stream keeper tells the tier controller about a camera's event subscription: -1 none (the camera has no events
// to give: it has no events service, or said it doesn't support the subscription), 0 down (expected back), 1 up. A camera
// that can't give events is not "down": it would sit at "checking the camera's events" for ever.
inline int tier_subscription_state(bool has_events, bool up, bool unavailable)
{
    if(!has_events)
        return -1;
    if(up)
        return 1;
    return unavailable ? -1 : 0;
}

}

#endif
