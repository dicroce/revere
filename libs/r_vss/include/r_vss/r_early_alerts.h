#ifndef __r_vss_r_early_alerts_h
#define __r_vss_r_early_alerts_h

#include "r_vss/r_motion_plugin.h"
#include "r_utils/r_macro.h"
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace r_vss
{

// A detection's box, in the 640x640 letterbox space detections use.
struct r_box
{
    float x1 {0}, y1 {0}, x2 {0}, y2 {0};
};

R_API float box_iou(const r_box& a, const r_box& b);
// A box for the log: "[x1,y1 x2,y2] WxH", whole pixels of the letterbox.
R_API std::string box_text(const r_box& b);

// Whether two boxes of a class are the same thing in the same place: IoU at
// least iou, or, for a vehicle, YOLO's jitter on a small box. A far car only
// 20x12 px in the letterbox drops under IoU 0.5 when its box moves 8 px, so
// IoU alone never saw it sit still. A vehicle's boxes also match when their
// centres are within VEHICLE_JITTER_PX (and half the box) on each axis and
// each side is within VEHICLE_JITTER_SIZE of the other's. On a big box that
// much jitter keeps a high IoU anyway; a car driving past moves further.
// Persons and animals: IoU only (a far person walking slowly moves little).
//
// A parked vehicle with something standing in front of part of it gets a shorter box: on a real camera a truck's
// box ran from x 64 to 151, 177, 199 or 257 depending on where a cat stood in front of it, its top and bottom the
// same throughout (IoU 0.41 between the narrowest and the widest). So a vehicle's boxes also match when one lies
// inside the other (CONTAINED_FRACTION of its area), their tops and their bottoms are each within VEHICLE_JITTER_PX
// (and HIDDEN_EDGE of the shorter one's height, so a far car's small box isn't matched by one half as big again
// around it), and the smaller shows at least HIDDEN_SHOWING of the larger's area. A cab doesn't reach the truck's
// bottom, a car in front doesn't reach its top, and a car driving past at another distance shares neither.
constexpr float VEHICLE_JITTER_PX = 8.0f;
constexpr float VEHICLE_JITTER_SIZE = 1.5f;
constexpr float HIDDEN_SHOWING = 1.0f / 3;
constexpr float HIDDEN_EDGE = 0.1f;
R_API bool same_place(const std::string& class_name, const r_box& a, const r_box& b, float iou);

// Whether part lies mostly inside whole: CONTAINED_FRACTION of part's area; or,
// across, CONTAINED_ACROSS of its width, with CONTAINED_DOWN of its height
// overlapping whole and none of it below whole. How a parked pickup's cab, all YOLO boxes while a person
// stands at its door, is told to be part of the pickup (its IoU with the whole
// truck's box is 0.12 to 0.16). YOLO's box for the cab reaches above the truck's
// (on a real clip: the truck [0,246 157,500], the cab [29,207 127,313], 63% of it
// inside), so the area rule alone missed it.
constexpr float CONTAINED_FRACTION = 0.8f;
constexpr float CONTAINED_ACROSS = 0.9f;
constexpr float CONTAINED_DOWN = 0.5f;
R_API bool mostly_inside(const r_box& part, const r_box& whole);

// Whether part is an upper part of whole: its bottom edge in whole's upper half
// (UPPER_PART_LINE of its height), and under UPPER_PART_AREA of whole's area. A
// parked pickup's cab, boxed apart from the whole truck with a person at its door
// (on a real clip both came in the same look), is one; a car pulling up in front
// of the truck is nearer the camera, so lower in the frame and about its size, and
// isn't.
constexpr float UPPER_PART_LINE = 0.5f;
constexpr float UPPER_PART_AREA = 0.5f;
R_API bool upper_part_of(const r_box& part, const r_box& whole);

// A part of a parked vehicle is smaller than the vehicle: at most PART_AREA of its anchor's area. A box about the
// anchor's own size lying mostly inside it is another vehicle passing over the spot, not a part of the one parked
// there (on a real clip an SUV driving by, 86x33, was 67% of a parked car's 109x39 anchor across the street and was
// held as part of it; the pickup's cab above is 26% of its truck).
constexpr float PART_AREA = 0.5f;

// A vehicle box counts as behind something that moves when at least MOVER_COVERS of it lies inside a person or
// animal box MOVER_AREA_RATIO times its area or more, in the same frame. A cat at a feeder fills the frame, and a
// truck parked across the road sits behind it: the motion over the truck is the cat's.
constexpr float MOVER_AREA_RATIO = 3.0f;
constexpr float MOVER_COVERS = 0.5f;

// "person", "vehicle" or "animal" for the classes that alert (as revere_cloud
// and belfry group them), "" for the rest.
R_API std::string alert_group_of(const std::string& class_name);

// Which detections the YOLO plugin puts on the detection bus during a motion
// event, rather than at its end. The bus feeds revere_cloud's instant alert,
// so a person at the door used to be pushed only once the whole event was
// over (on 2026-10-20 a person alert took 13 to 48 s on average from the
// detection to the push). Now the first detection of each alerting class in
// an event goes out as soon as YOLO sees it, if:
//  - it is a person, vehicle or animal, and over the motion (the plugin's
//    region filter, unchanged);
//  - its confidence is at least MIN_CONFIDENCE;
//  - it isn't on one of the camera's static anchors: a box where the same
//    class sat still through earlier events (a parked car, bins, leaves
//    YOLO takes for a person). Static scenery like that was most of the
//    false detections on our cameras.
// The end-of-event analysis is unchanged and stays the record: what it
// keeps is still written and emitted then, less what already went early.
// So a detection held back here (below the floor, on an anchor) isn't lost:
// it goes out at the end of the event as before, just not early.
//
// Anchors are learnt at the end of each event from the frames that start and
// end it (the plugin runs YOLO on both): a box of a class in both frames with
// IoU >= STATIC_IOU (today's static-object test) is an anchor at once; one
// with IoU >= SIGHTING_IOU (the box moved a little: leaves, or YOLO's own
// jitter) is a sighting, and SIGHTINGS_FOR_ANCHOR sightings in separate
// events make an anchor. A detection matches an anchor of its class at IoU
// >= ANCHOR_MATCH_IOU. An anchor lapses ANCHOR_TTL_MS after it was last seen,
// and a camera keeps at most MAX_ANCHORS (the oldest go).
//
// Persons are stricter: a visitor standing on the doorstep when two events
// start and end would otherwise anchor the doorstep and hold back every later
// visitor's early alert there, on the camera that needs it most. So a weak
// person anchor takes PERSON_SIGHTINGS_FOR_ANCHOR sightings and lapses
// PERSON_WEAK_TTL_MS after the last: leaves in the wind recur many times an
// hour and anchor; visitors rarely stand in the same place three times in two
// hours, and if they do the anchor is gone two hours later. Strong person
// anchors (still between the start and end frames) keep ANCHOR_TTL_MS: the
// end-of-event analysis already treats such a person as static. to_json and
// from_json keep them across restarts.
//
// The first and last frames miss a vehicle YOLO only finds now and then (far off, at night, or only while something
// stands in front of it), so it was never learnt and alerted in event after event. On a real camera a parked truck
// was found in about one look in three, mostly while a cat at a feeder stood in front of it, and alerted six times
// in an evening. Every look of the event is used instead:
//  - event_ended() also takes the event's looks: a vehicle in the same place in looks STILL_LOOKS_MS or more apart,
//    with no vehicle seen moving over that place, is a sighting.
//  - is_parked_vehicle() also takes them: a vehicle on an active anchor seen there within STILL_THERE_MS is parked
//    if it was in place whenever the event saw it, start frame or not.
//  - a vehicle behind something larger that moves (behind_a_mover) isn't sent early, nor while it stays where it
//    was. It still goes in the event's record unless it is parked.
//
// Until an event has sent something early, the plugin looks every
// FAST_LOOK_MS rather than SLOW_LOOK_MS, so someone walking into motion
// that's already going is seen within a second.
//
// Thread-safe.
class r_early_alerts
{
public:
    static constexpr float MIN_CONFIDENCE = 0.6f;
    static constexpr float STATIC_IOU = 0.85f;
    static constexpr float SIGHTING_IOU = 0.5f;
    static constexpr float ANCHOR_MATCH_IOU = 0.5f;
    enum
    {
        SIGHTINGS_FOR_ANCHOR = 2,
        PERSON_SIGHTINGS_FOR_ANCHOR = 3,
        MAX_ANCHORS = 32,
        FAST_LOOK_MS = 1000,
        SLOW_LOOK_MS = 5000
    };
    static constexpr int64_t ANCHOR_TTL_MS = 24LL * 60 * 60 * 1000;
    static constexpr int64_t PERSON_WEAK_TTL_MS = 2LL * 60 * 60 * 1000;

    enum r_verdict
    {
        early_sent,        // emit it now
        early_not_alerting, // not a person, vehicle or animal: at the end only
        early_below_floor, // under MIN_CONFIDENCE
        early_anchored,    // on a static anchor
        early_already_sent, // this event already sent this class
        early_behind_mover // a vehicle sitting behind a larger person or animal that moves (behind_a_mover)
    };

    struct r_decision
    {
        r_verdict verdict {early_not_alerting};
        float anchor_iou {0}; // the anchor's IoU, for early_anchored
        bool strong_anchor {false};
        bool part_of_vehicle {false}; // early_anchored as part of a parked vehicle (part_of_parked_vehicle)
        bool whole_in_frame {false};  // ... an upper part of it, the whole vehicle in the same frame too
    };

    struct r_seen
    {
        std::string class_name;
        r_box box;
    };
    // One look of an event: when, and what it showed.
    struct r_look
    {
        int64_t ts {0};
        std::vector<r_seen> seen;
    };
    static constexpr int64_t STILL_LOOKS_MS = 5000;
    // An event's end is learnt from once the motion is known to be over: the camera's next event says so. At a stop there
    // is no next one, and an end that has only just come may be the stop's own: the motion engine ends the events still
    // open as it stops, mid-motion, and someone standing still then would become an anchor. So at a stop only an end this
    // old is learnt from. Longer than a stop may take (a quit is killed after 10 s).
    static constexpr int64_t SETTLED_END_MS = 10000;
    // Both by the same clock.
    static bool settled_end(int64_t ended_at_ms, int64_t now_ms) { return now_ms - ended_at_ms >= SETTLED_END_MS; }
    // Whether an event ends on the frame it started on, so there is no end frame to tell what sat still by: started by one
    // frame (object detection saw someone in it) and ended before the next, as by a stop. `looked_since`: a later frame of
    // it was looked at. With one, an end at or before the start is the clock having been set back, not the same frame.
    static bool ends_on_start_frame(int64_t start_ts, int64_t end_ts, bool looked_since) { return end_ts <= start_ts && !looked_since; }
    // How long after an anchor was last seen sitting there a vehicle on it, missed in the start frame, is still
    // taken to be the parked one. Longer ago than this it may have left and come back: it needs the start frame.
    static constexpr int64_t STILL_THERE_MS = 2 * 60 * 60 * 1000;
    // Stored looks per event; later ones are not kept. A list this long may be missing the event's later looks, where
    // a vehicle could have moved unseen, so it is read as no looks at all (whole_event): nothing is learnt from it and
    // no vehicle is taken as parked on it.
    enum { MAX_LOOKS = 512 };
    R_API static bool whole_event(const std::vector<r_look>* looks);

    // Whether a vehicle box is behind a larger person or animal in the same frame (same_frame: the frame's
    // detections over the motion; box itself may be among them).
    R_API static bool behind_a_mover(const std::string& class_name, const r_box& box, const std::vector<r_seen>& same_frame);
    // Whether a vehicle sat at place through the looks (whole frames, unfiltered): some look shows a vehicle in that
    // place, the first and last that do are min_span_ms or more apart, and no look shows a vehicle over the place
    // that isn't in it (one that only covers it, or lies inside it, isn't counted: something driving past, or a
    // part of what is parked there). A vehicle arriving into the place is seen short of it first, so it didn't sit.
    R_API static bool in_place_through(const std::string& class_name, const r_box& place, const std::vector<r_look>& looks, int64_t min_span_ms);

    // An event started. `continues`: it carries straight on from the camera's previous one (motion_event_continue:
    // the same motion, cut at the max event length), so the classes that chain already sent early stay sent. A
    // person in motion that goes on for an hour is pushed once, not every five minutes; a vehicle that turns up later
    // in it is still new.
    R_API void event_started(const std::string& camera_id, bool continues = false);
    // Decides for one detection YOLO found over the motion at ts, and
    // records it as sent if it is.
    // With same_frame (the look's detections over the motion), a vehicle behind a mover is held
    // (early_behind_mover), and so is one seen later in the place where it was held.
    R_API r_decision consider(const std::string& camera_id, const std::string& class_name, float confidence, const r_box& box, int64_t ts,
                              const std::vector<r_seen>* same_frame = nullptr);
    // Whether a detection is on one of the camera's active anchors of its
    // class, as consider() holds it (early_anchored or early_not_alerting),
    // with no floor and nothing recorded: for the detection pass on tier 3,
    // which sends once per session itself.
    // With same_frame (the frame's other detections), a vehicle box that is only part of a parked vehicle
    // (part_of_parked_vehicle) is anchored too.
    R_API r_decision anchored(const std::string& camera_id, const std::string& class_name, const r_box& box, int64_t ts,
                              const std::vector<r_seen>* same_frame = nullptr) const;
    // Whether a vehicle box is only part of the vehicle on one of the camera's strong vehicle anchors: mostly inside
    // the anchor (mostly_inside), while nothing else in the same frame (same_frame) is at the anchor itself, so the
    // whole vehicle isn't seen there, only that part (a person at the cab's door hides the rest); or, with the whole
    // vehicle in the frame too, while it is an upper part of the anchor (upper_part_of: YOLO may box the cab as well
    // as the truck). Any vehicle class either side: YOLO may call a pickup's cab a car. A car pulling up in front of a
    // parked truck is seen with the truck and reaches its lower half, so it isn't part of it.
    R_API bool part_of_parked_vehicle(const std::string& camera_id, const std::string& class_name, const r_box& box, int64_t ts,
                                      const std::vector<r_seen>& same_frame) const;
    // Whether a detection (class at ts) went out early this event.
    R_API bool sent_early(const std::string& camera_id, const std::string& class_name, int64_t ts) const;
    // A person in a look, for frame_people().
    struct r_scored
    {
        std::string class_name;
        r_box box;
        float confidence {0};
    };
    // The other people in the frame a person just went out early from (consider() gave early_sent for frame[sent] at
    // ts): each person at MIN_CONFIDENCE or more that isn't on an anchor, by index into frame. They go out with it, so
    // whoever counts the people in an alert's frame sees them all before the alert leaves. sent_early() already
    // covers them (by class and time), so the event's end never sends them; without this they would not be sent at
    // all. Persons only, and only for a frame whose person went out early this event; nothing is recorded.
    R_API std::vector<size_t> frame_people(const std::string& camera_id, int64_t ts, const std::vector<r_scored>& frame, size_t sent) const;
    // Whether a vehicle at box (at ts) sits on one of the camera's learnt anchors: a parked car seen in an event
    // that was about something else. The event's record leaves such a detection out, so it doesn't colour a
    // raccoon's event as a vehicle's. Vehicles only: animals and persons come and go, and an animal anchor is a
    // feeding station or a favourite chair, where the record should keep every sighting.
    // An anchor stays active for a day and is not cleared when the car leaves, so the car must also have been on
    // the anchor in the event's start frame (start_frame): parked before the event began. A car arriving into
    // the spot during the event, or a visitor taking it, is kept.
    // With same_frame, a box that is only part of a parked vehicle (part_of_parked_vehicle) is parked too, if the
    // whole vehicle was there in start_frame.
    // why, if given, gets the reason when it is, for the log: "on its anchor (IoU 0.91)", "part of a parked vehicle
    // (inside its anchor, IoU 0.14)" or "part of a parked vehicle (upper part, whole vehicle in frame, IoU 0.14)".
    // With looks (the event's whole frames), a vehicle on an anchor seen sitting there within STILL_THERE_MS is also
    // parked when it was in place whenever the event saw it (in_place_through): one YOLO missed in the start frame.
    // why: "on its anchor (IoU 0.91), in place all event".
    R_API bool is_parked_vehicle(const std::string& camera_id, const std::string& class_name, const r_box& box, int64_t ts, const std::vector<r_seen>& start_frame,
                                 const std::vector<r_seen>* same_frame = nullptr, std::string* why = nullptr, const std::vector<r_look>* looks = nullptr) const;
    // How long to wait between looks during this camera's event.
    R_API int64_t look_interval_ms(const std::string& camera_id) const;
    // Learns anchors from the detections (unfiltered) in the frames that
    // started and ended the event; true if the camera's anchors changed.
    // notes, if given, gets a line for each person, vehicle or animal in the
    // start frame: its best match in the end frame and what that did to the
    // anchors (nothing, a new one, or one seen again), for the log.
    // With looks (the event's whole frames), a vehicle that sat in one place through them (in_place_through,
    // STILL_LOOKS_MS) is a sighting too, whatever the start and end frames showed.
    R_API bool event_ended(const std::string& camera_id, int64_t ts, const std::vector<r_seen>& start_frame, const std::vector<r_seen>& end_frame,
                           std::vector<std::string>* notes = nullptr, const std::vector<r_look>* looks = nullptr);
    // For the log, when a detection wasn't held or left out: the camera's
    // anchor of its class that best overlaps box, active or not, as
    // "nearest car anchor [..] WxH: IoU 0.31, 1 sighting, weak, not active",
    // or "no car anchor".
    R_API std::string nearest_anchor(const std::string& camera_id, const std::string& class_name, const r_box& box, int64_t ts) const;

    R_API size_t anchor_count(const std::string& camera_id, int64_t now) const;
    R_API std::string to_json() const;
    // Replaces the anchors with those in json; ignores what it can't read.
    R_API void from_json(const std::string& json);

private:
    struct anchor
    {
        std::string class_name;
        r_box box;
        int sightings {0};
        bool strong {false};
        int64_t last_seen {0};

        int64_t ttl_ms() const { return (class_name == "person" && !strong) ? PERSON_WEAK_TTL_MS : ANCHOR_TTL_MS; }
        bool lapsed(int64_t now) const { return now - last_seen > ttl_ms(); }
        bool active(int64_t now) const
        {
            return !lapsed(now) && (strong || sightings >= (class_name == "person" ? (int)PERSON_SIGHTINGS_FOR_ANCHOR : (int)SIGHTINGS_FOR_ANCHOR));
        }
    };
    struct event_state
    {
        std::set<std::string> classes_sent;
        std::set<std::pair<std::string, int64_t>> sent;
        std::vector<r_seen> held_behind;   // vehicles held behind a mover this event: where each was
    };

    // consider()'s anchor test. PRECONDITION: _mtx held.
    r_decision _anchored_locked(const std::string& camera_id, const std::string& class_name, const r_box& box, int64_t ts) const;
    // The strong vehicle anchor box is part of (part_of_parked_vehicle), or null. PRECONDITION: _mtx held.
    // whole_in_frame, if given: whether it was taken as an upper part with the whole vehicle in the frame.
    const anchor* _containing_anchor_locked(const std::string& camera_id, const std::string& class_name, const r_box& box, int64_t ts,
                                            const std::vector<r_seen>& same_frame, bool* whole_in_frame = nullptr) const;

    mutable std::mutex _mtx;
    std::map<std::string, std::vector<anchor>> _anchors;
    std::map<std::string, event_state> _events;
};

// Whether the motion engine's YOLO probe confirms a camera's first
// significant key frame as an event on its own (see r_motion_engine): a
// person at MIN_CONFIDENCE or more whose box centre is on the motion.
// Persons only: a parked car or bins beside a moving shadow would otherwise
// start an event on one frame. Vehicles and animals still need MOG2's
// confirmation.
struct r_probe_detection
{
    std::string class_name;
    float confidence {0};
    r_box box;
};
R_API bool probe_confirms(const std::vector<r_probe_detection>& detections, const motion_region& motion_bbox, const std::vector<motion_region>& motion_regions);

}

#endif
