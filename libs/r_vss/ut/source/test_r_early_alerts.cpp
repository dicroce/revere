
#include "test_r_early_alerts.h"
#include "r_vss/r_early_alerts.h"
#include <cmath>
#include <string>
#include <vector>

using namespace r_vss;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_early_alerts);

typedef r_early_alerts E;

static const int64_t MIN = 60 * 1000;
static const int64_t HOUR = 60 * MIN;
static const int64_t T0 = 1760000000000LL;

static r_box box(float x, float y, float w, float h) { return {x, y, x + w, y + h}; }
static r_box shift(const r_box& b, float dx, float dy) { return {b.x1 + dx, b.y1 + dy, b.x2 + dx, b.y2 + dy}; }

// The parked car and the "person" that is leaves, where YOLO puts them.
static const r_box PARKED_CAR = box(400, 300, 160, 90);
static const r_box LEAVES = box(60, 120, 40, 90);

// One event on camera "c" at ts: its start and end frames saw these.
static bool _event(E& e, int64_t ts, const vector<E::r_seen>& start, const vector<E::r_seen>& end)
{
    e.event_started("c");
    return e.event_ended("c", ts, start, end);
}

void test_r_early_alerts::test_box_iou()
{
    RTF_ASSERT(fabs(box_iou(PARKED_CAR, PARKED_CAR) - 1.0f) < 1e-6);
    RTF_ASSERT(box_iou(PARKED_CAR, LEAVES) == 0.0f);
    // Half overlapping along x: 1/3.
    RTF_ASSERT(fabs(box_iou(box(0, 0, 10, 10), box(5, 0, 10, 10)) - 1.0f / 3) < 1e-6);
    RTF_ASSERT(box_iou(box(0, 0, 0, 0), box(0, 0, 0, 0)) == 0.0f);
    RTF_ASSERT(alert_group_of("person") == "person");
    RTF_ASSERT(alert_group_of("truck") == "vehicle");
    RTF_ASSERT(alert_group_of("dog") == "animal");
    RTF_ASSERT(alert_group_of("pottedplant").empty());
}

void test_r_early_alerts::test_floor_and_once_per_class()
{
    E e;
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.59f, LEAVES, T0).verdict, (int)E::early_below_floor);
    RTF_ASSERT_EQUAL((int)e.consider("c", "pottedplant", 0.95f, LEAVES, T0).verdict, (int)E::early_not_alerting);
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.60f, LEAVES, T0 + 1000).verdict, (int)E::early_sent);
    // Once per class per event; another class goes on its own.
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.95f, LEAVES, T0 + 2000).verdict, (int)E::early_already_sent);
    RTF_ASSERT_EQUAL((int)e.consider("c", "car", 0.8f, PARKED_CAR, T0 + 2000).verdict, (int)E::early_sent);
    RTF_ASSERT_EQUAL((int)e.consider("c", "truck", 0.8f, PARKED_CAR, T0 + 2000).verdict, (int)E::early_sent);
    // Another camera is its own event.
    e.event_started("d");
    RTF_ASSERT_EQUAL((int)e.consider("d", "person", 0.7f, LEAVES, T0).verdict, (int)E::early_sent);

    // What went early, by class and frame time, for the end of the event.
    RTF_ASSERT(e.sent_early("c", "person", T0 + 1000));
    RTF_ASSERT(!e.sent_early("c", "person", T0 + 2000));
    RTF_ASSERT(!e.sent_early("c", "person", T0));
    RTF_ASSERT(e.sent_early("c", "car", T0 + 2000));

    // The next event sends again.
    e.event_ended("c", T0 + 5000, {}, {});
    RTF_ASSERT(!e.sent_early("c", "person", T0 + 1000));
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.7f, LEAVES, T0 + 9000).verdict, (int)E::early_sent);
}

void test_r_early_alerts::test_look_interval()
{
    E e;
    RTF_ASSERT_EQUAL(e.look_interval_ms("c"), (int64_t)E::FAST_LOOK_MS);
    e.event_started("c");
    e.consider("c", "person", 0.4f, LEAVES, T0);
    e.consider("c", "pottedplant", 0.9f, LEAVES, T0);
    RTF_ASSERT_EQUAL(e.look_interval_ms("c"), (int64_t)E::FAST_LOOK_MS);
    e.consider("c", "person", 0.9f, LEAVES, T0);
    RTF_ASSERT_EQUAL(e.look_interval_ms("c"), (int64_t)E::SLOW_LOOK_MS);
    RTF_ASSERT_EQUAL(e.look_interval_ms("d"), (int64_t)E::FAST_LOOK_MS);
    e.event_started("c");
    RTF_ASSERT_EQUAL(e.look_interval_ms("c"), (int64_t)E::FAST_LOOK_MS);
}

void test_r_early_alerts::test_parked_car_anchor()
{
    E e;
    // A moving shadow beside a parked car: in both endpoint frames, still.
    RTF_ASSERT(_event(e, T0, {{"car", PARKED_CAR}}, {{"car", shift(PARKED_CAR, 2, 1)}}));
    RTF_ASSERT_EQUAL(e.anchor_count("c", T0), (size_t)1);

    // Next time, YOLO's parked car box (a little off) isn't sent early...
    e.event_started("c");
    auto d = e.consider("c", "car", 0.92f, shift(PARKED_CAR, -6, 4), T0 + HOUR);
    RTF_ASSERT_EQUAL((int)d.verdict, (int)E::early_anchored);
    RTF_ASSERT(d.strong_anchor);
    RTF_ASSERT(d.anchor_iou > 0.8f);
    // ...but a car driving past elsewhere is, and so is a person by the parked car.
    RTF_ASSERT_EQUAL((int)e.consider("c", "car", 0.92f, box(20, 330, 150, 80), T0 + HOUR).verdict, (int)E::early_sent);
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.8f, box(380, 260, 40, 110), T0 + HOUR).verdict, (int)E::early_sent);
    // A person on the car's own box isn't held by the car's anchor.
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.8f, PARKED_CAR, T0 + HOUR).verdict, (int)E::early_sent);
    // A car on half of the parked car's spot (pulling in beside it) isn't held.
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "car", 0.9f, shift(PARKED_CAR, 90, 0), T0 + HOUR).verdict, (int)E::early_sent);
}

void test_r_early_alerts::test_parked_vehicle_left_out_of_the_record()
{
    // The event's start frame: the car already on its spot, or a cat or person at theirs.
    const vector<E::r_seen> ON_SPOT = {{"car", PARKED_CAR}};
    const vector<E::r_seen> CAT_THERE = {{"cat", LEAVES}};
    const vector<E::r_seen> PERSON_THERE = {{"person", LEAVES}};
    E e;
    // Nothing learnt yet: a car is no parked vehicle.
    RTF_ASSERT(!e.is_parked_vehicle("c", "car", PARKED_CAR, T0, ON_SPOT));
    // A parked car seen in both endpoint frames of an event becomes an anchor.
    RTF_ASSERT(_event(e, T0, {{"car", PARKED_CAR}}, {{"car", shift(PARKED_CAR, 2, 1)}}));
    // Later, YOLO's box for it (a little off, any frame of the event) is left out of the record...
    RTF_ASSERT(e.is_parked_vehicle("c", "car", shift(PARKED_CAR, -6, 4), T0 + HOUR, ON_SPOT));
    // ...also under another vehicle word, no: the anchor is the class's own.
    RTF_ASSERT(!e.is_parked_vehicle("c", "truck", PARKED_CAR, T0 + HOUR, ON_SPOT));
    // A car driving past elsewhere, or pulling in beside it, is kept.
    RTF_ASSERT(!e.is_parked_vehicle("c", "car", box(20, 330, 150, 80), T0 + HOUR, ON_SPOT));
    RTF_ASSERT(!e.is_parked_vehicle("c", "car", shift(PARKED_CAR, 90, 0), T0 + HOUR, ON_SPOT));
    // Another camera's anchors aren't this one's.
    RTF_ASSERT(!e.is_parked_vehicle("other", "car", PARKED_CAR, T0 + HOUR, ON_SPOT));
    // The anchor lapses a day after it was last seen.
    RTF_ASSERT(!e.is_parked_vehicle("c", "car", PARKED_CAR, T0 + 25 * HOUR, ON_SPOT));

    // Animals and persons are never left out for sitting where one sat before: a feeding station, a doorstep.
    RTF_ASSERT(_event(e, T0, {{"cat", LEAVES}}, {{"cat", shift(LEAVES, 1, 1)}}));
    RTF_ASSERT(!e.is_parked_vehicle("c", "cat", LEAVES, T0 + HOUR, CAT_THERE));
    RTF_ASSERT(_event(e, T0, {{"person", LEAVES}}, {{"person", shift(LEAVES, 1, 1)}}));
    RTF_ASSERT(!e.is_parked_vehicle("c", "person", LEAVES, T0 + HOUR, PERSON_THERE));

    // The anchor outlives the car, so a car arriving into the spot (or a visitor taking it) is kept: the start
    // frame showed the spot empty, or something else on it.
    RTF_ASSERT(e.is_parked_vehicle("c", "car", PARKED_CAR, T0 + HOUR, ON_SPOT));
    RTF_ASSERT(!e.is_parked_vehicle("c", "car", PARKED_CAR, T0 + HOUR, {}));
    RTF_ASSERT(!e.is_parked_vehicle("c", "car", PARKED_CAR, T0 + HOUR, {{"car", box(20, 330, 150, 80)}}));
    RTF_ASSERT(!e.is_parked_vehicle("c", "car", PARKED_CAR, T0 + HOUR, {{"truck", PARKED_CAR}}));
    // A start-frame car that only overlaps the spot a little (a car pulled in beside it) doesn't count either.
    RTF_ASSERT(!e.is_parked_vehicle("c", "car", PARKED_CAR, T0 + HOUR, {{"car", shift(PARKED_CAR, 90, 0)}}));
    // Nor does a truck detection take a car's anchor, even with a truck on the spot at the start.
    RTF_ASSERT(!e.is_parked_vehicle("c", "truck", PARKED_CAR, T0 + HOUR, {{"truck", PARKED_CAR}}));

    // A car seen once moving a little between the endpoint frames (a weak sighting) isn't parked yet; a second makes it so.
    E w;
    RTF_ASSERT(_event(w, T0, {{"car", PARKED_CAR}}, {{"car", shift(PARKED_CAR, 24, 0)}}));
    RTF_ASSERT(!w.is_parked_vehicle("c", "car", PARKED_CAR, T0 + HOUR, ON_SPOT));
    RTF_ASSERT(_event(w, T0 + HOUR, {{"car", PARKED_CAR}}, {{"car", shift(PARKED_CAR, 24, 0)}}));
    RTF_ASSERT(w.is_parked_vehicle("c", "car", PARKED_CAR, T0 + 2 * HOUR, ON_SPOT));
}

void test_r_early_alerts::test_jittery_leaf()
{
    E e;
    // Leaves YOLO calls a person, jumping around between the start and end
    // frames (IoU ~0.6): a sighting each event, not yet an anchor.
    auto jitter = shift(LEAVES, 6, -7);
    RTF_ASSERT(box_iou(LEAVES, jitter) > E::SIGHTING_IOU);
    RTF_ASSERT(box_iou(LEAVES, jitter) < E::STATIC_IOU);
    _event(e, T0, {{"person", LEAVES}}, {{"person", jitter}});
    RTF_ASSERT_EQUAL(e.anchor_count("c", T0), (size_t)0);

    // So the next events still send it early (and the log says so)...
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.66f, shift(LEAVES, -4, 5), T0 + 10 * MIN).verdict, (int)E::early_sent);
    e.event_ended("c", T0 + 10 * MIN + 30000, {{"person", shift(LEAVES, -4, 5)}}, {{"person", shift(LEAVES, 5, 3)}});
    RTF_ASSERT_EQUAL(e.anchor_count("c", T0 + 11 * MIN), (size_t)0);
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.66f, LEAVES, T0 + 20 * MIN).verdict, (int)E::early_sent);
    // ...until the third in two hours makes it a (person) anchor.
    e.event_ended("c", T0 + 20 * MIN + 30000, {{"person", LEAVES}}, {{"person", jitter}});
    RTF_ASSERT_EQUAL(e.anchor_count("c", T0 + 21 * MIN), (size_t)1);

    // Then it's held, wherever it jitters to (IoU >= 0.5).
    e.event_started("c");
    auto d = e.consider("c", "person", 0.71f, shift(LEAVES, 3, -3), T0 + 30 * MIN);
    RTF_ASSERT_EQUAL((int)d.verdict, (int)E::early_anchored);
    RTF_ASSERT(!d.strong_anchor);
    // At 45% the floor holds it anyway.
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.45f, LEAVES, T0 + 30 * MIN).verdict, (int)E::early_below_floor);
    // A person walking up the path, away from the leaves, is sent.
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.83f, box(300, 200, 50, 140), T0 + 30 * MIN).verdict, (int)E::early_sent);

    // Two hours without the leaves: the person anchor has gone.
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.71f, LEAVES, T0 + 20 * MIN + 30000 + E::PERSON_WEAK_TTL_MS + 1).verdict, (int)E::early_sent);

    // A vehicle needs only two sightings and keeps a day.
    E v;
    auto bin = box(500, 400, 60, 70);
    _event(v, T0, {{"truck", bin}}, {{"truck", shift(bin, 8, 6)}});
    RTF_ASSERT_EQUAL(v.anchor_count("c", T0), (size_t)0);
    _event(v, T0 + 10 * MIN, {{"truck", bin}}, {{"truck", shift(bin, -8, 5)}});
    RTF_ASSERT_EQUAL(v.anchor_count("c", T0 + 10 * MIN + E::PERSON_WEAK_TTL_MS + 1), (size_t)1);
}

void test_r_early_alerts::test_doorstep_visitors()
{
    // Visitors standing on the doorstep when the event started and ended,
    // twice in a day, a little apart: no anchor, the next visitor is sent.
    E e;
    auto step = box(260, 160, 60, 170);
    _event(e, T0, {{"person", step}}, {{"person", shift(step, 10, 4)}});
    _event(e, T0 + 5 * HOUR, {{"person", shift(step, -6, 0)}}, {{"person", shift(step, 4, 8)}});
    RTF_ASSERT_EQUAL(e.anchor_count("c", T0 + 5 * HOUR), (size_t)0);
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.8f, step, T0 + 6 * HOUR).verdict, (int)E::early_sent);

    // Twice within the hour: still two sightings, not three.
    E f;
    _event(f, T0, {{"person", step}}, {{"person", shift(step, 10, 4)}});
    _event(f, T0 + 40 * MIN, {{"person", step}}, {{"person", shift(step, 4, 8)}});
    f.event_started("c");
    RTF_ASSERT_EQUAL((int)f.consider("c", "person", 0.8f, step, T0 + 50 * MIN).verdict, (int)E::early_sent);

    // Three in two hours do anchor it, but only for two hours after the last.
    _event(f, T0 + 80 * MIN, {{"person", step}}, {{"person", shift(step, 4, 8)}});
    f.event_started("c");
    RTF_ASSERT_EQUAL((int)f.consider("c", "person", 0.8f, step, T0 + 90 * MIN).verdict, (int)E::early_anchored);
    f.event_started("c");
    RTF_ASSERT_EQUAL((int)f.consider("c", "person", 0.8f, step, T0 + 80 * MIN + E::PERSON_WEAK_TTL_MS + 1).verdict, (int)E::early_sent);

    // A person who stood stock still through the start and end frames (the
    // end-of-event analysis calls that static too) is a strong anchor, kept
    // for the day like any other.
    E h;
    _event(h, T0, {{"person", step}}, {{"person", shift(step, 1, 1)}});
    h.event_started("c");
    RTF_ASSERT_EQUAL((int)h.consider("c", "person", 0.8f, step, T0 + 5 * HOUR).verdict, (int)E::early_anchored);

    // Sightings more than two hours apart don't add up.
    E g;
    for(int i = 0; i < 5; ++i)
        _event(g, T0 + i * 3 * HOUR, {{"person", step}}, {{"person", shift(step, 10, 4)}});
    RTF_ASSERT_EQUAL(g.anchor_count("c", T0 + 12 * HOUR), (size_t)0);
}

void test_r_early_alerts::test_passer_by_is_no_anchor()
{
    E e;
    // In the start frame only, or the end frame only, or somewhere else at
    // the end (they walked on): never an anchor, however often.
    auto door = box(250, 150, 60, 170);
    for(int i = 0; i < 10; ++i)
    {
        _event(e, T0 + i * MIN, {{"person", door}}, {});
        _event(e, T0 + i * MIN + 1, {}, {{"person", door}});
        _event(e, T0 + i * MIN + 2, {{"person", door}}, {{"person", shift(door, 120, 0)}});
        // Same place, different class at the end: no.
        _event(e, T0 + i * MIN + 3, {{"person", door}}, {{"dog", door}});
    }
    RTF_ASSERT_EQUAL(e.anchor_count("c", T0 + 10 * MIN), (size_t)0);
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.8f, door, T0 + 11 * MIN).verdict, (int)E::early_sent);
}

void test_r_early_alerts::test_anchor_lapses()
{
    E e;
    _event(e, T0, {{"car", PARKED_CAR}}, {{"car", PARKED_CAR}});
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "car", 0.9f, PARKED_CAR, T0 + E::ANCHOR_TTL_MS).verdict, (int)E::early_anchored);
    // A day without seeing it: the parked car has gone; a car there is sent.
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "car", 0.9f, PARKED_CAR, T0 + E::ANCHOR_TTL_MS + 1).verdict, (int)E::early_sent);
    RTF_ASSERT_EQUAL(e.anchor_count("c", T0 + E::ANCHOR_TTL_MS + 1), (size_t)0);

    // Seen again within the day, it stays.
    E k;
    for(int64_t t = T0; t < T0 + 3 * E::ANCHOR_TTL_MS; t += 12 * HOUR)
        _event(k, t, {{"car", PARKED_CAR}}, {{"car", PARKED_CAR}});
    RTF_ASSERT_EQUAL(k.anchor_count("c", T0 + 3 * E::ANCHOR_TTL_MS), (size_t)1);

    // Two sightings more than a day apart are lapsed, not an anchor.
    E s;
    auto jitter = shift(LEAVES, 6, -7);
    _event(s, T0, {{"person", LEAVES}}, {{"person", jitter}});
    _event(s, T0 + E::ANCHOR_TTL_MS + 1, {{"person", LEAVES}}, {{"person", jitter}});
    RTF_ASSERT_EQUAL(s.anchor_count("c", T0 + E::ANCHOR_TTL_MS + 1), (size_t)0);
}

void test_r_early_alerts::test_anchor_cap()
{
    E e;
    // 40 parked cars in a row of separate spots, the newest last.
    for(int i = 0; i < 40; ++i)
    {
        auto b = box((float)(i % 8) * 80, (float)(i / 8) * 120, 60, 50);
        _event(e, T0 + i * MIN, {{"car", b}}, {{"car", b}});
    }
    RTF_ASSERT_EQUAL(e.anchor_count("c", T0 + 40 * MIN), (size_t)E::MAX_ANCHORS);
    // The oldest went; the newest stayed.
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "car", 0.9f, box(0, 0, 60, 50), T0 + 41 * MIN).verdict, (int)E::early_sent);
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "car", 0.9f, box(7 * 80, 4 * 120, 60, 50), T0 + 41 * MIN).verdict, (int)E::early_anchored);
}

void test_r_early_alerts::test_json_round_trip()
{
    E e;
    _event(e, T0, {{"car", PARKED_CAR}}, {{"car", PARKED_CAR}});
    auto jitter = shift(LEAVES, 6, -7);
    _event(e, T0 + MIN, {{"person", LEAVES}}, {{"person", jitter}});
    _event(e, T0 + 2 * MIN, {{"person", LEAVES}}, {{"person", jitter}});
    _event(e, T0 + 3 * MIN, {{"person", LEAVES}}, {{"person", jitter}});

    // A restart: the anchors come back from the file.
    E r;
    r.from_json(e.to_json());
    RTF_ASSERT_EQUAL(r.anchor_count("c", T0 + 4 * MIN), (size_t)2);
    r.event_started("c");
    RTF_ASSERT_EQUAL((int)r.consider("c", "car", 0.9f, PARKED_CAR, T0 + 4 * MIN).verdict, (int)E::early_anchored);
    RTF_ASSERT_EQUAL((int)r.consider("c", "person", 0.9f, LEAVES, T0 + 4 * MIN).verdict, (int)E::early_anchored);

    // A file it can't read changes nothing; bad entries are skipped.
    r.from_json("not json");
    RTF_ASSERT_EQUAL(r.anchor_count("c", T0 + 4 * MIN), (size_t)2);
    r.from_json("[1, 2]");
    RTF_ASSERT_EQUAL(r.anchor_count("c", T0 + 4 * MIN), (size_t)2);
    r.from_json(R"({"c": [{"class": "car", "x1": 1}], "d": "x", "e": [{"class": "car", "x1": 400, "y1": 300, "x2": 560, "y2": 390, "sightings": 1, "strong": true, "last_seen": )" + to_string(T0) + "}]}");
    RTF_ASSERT_EQUAL(r.anchor_count("c", T0), (size_t)0);
    RTF_ASSERT_EQUAL(r.anchor_count("e", T0), (size_t)1);
}

void test_r_early_alerts::test_probe_confirms()
{
    motion_region bbox {200, 100, 200, 300, true};
    vector<motion_region> regions {{200, 100, 100, 300, true}};
    auto on_motion = box(220, 150, 50, 150);   // centre (245, 225): on the motion
    auto off_motion = box(500, 150, 50, 150);  // centre (525, 225): not

    RTF_ASSERT(probe_confirms({{"person", 0.7f, on_motion}}, bbox, regions));
    RTF_ASSERT(probe_confirms({{"car", 0.9f, on_motion}, {"person", 0.6f, on_motion}}, bbox, regions));
    RTF_ASSERT(!probe_confirms({{"person", 0.59f, on_motion}}, bbox, regions));
    RTF_ASSERT(!probe_confirms({{"person", 0.9f, off_motion}}, bbox, regions));
    // Vehicles and animals need MOG2's confirmation.
    RTF_ASSERT(!probe_confirms({{"car", 0.95f, on_motion}, {"dog", 0.95f, on_motion}}, bbox, regions));
    RTF_ASSERT(!probe_confirms({}, bbox, regions));
    // No motion evidence at all: no.
    RTF_ASSERT(!probe_confirms({{"person", 0.9f, on_motion}}, {0, 0, 0, 0, false}, {}));
}

void test_r_early_alerts::test_once_per_class_across_a_chain()
{
    // Motion that goes on past the max event length is a chain of events (motion_event_continue): a class the chain
    // already sent early isn't sent again in a later event of it, and a class new to the chain still is. A new
    // chain (a plain start) sends again.
    E e;
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.9f, LEAVES, T0).verdict, (int)E::early_sent);
    e.event_started("c", true);
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.9f, LEAVES, T0 + 5 * MIN).verdict, (int)E::early_already_sent);
    RTF_ASSERT(!e.sent_early("c", "person", T0 + 5 * MIN));
    RTF_ASSERT_EQUAL((int)e.consider("c", "car", 0.8f, PARKED_CAR, T0 + 6 * MIN).verdict, (int)E::early_sent);
    RTF_ASSERT(e.sent_early("c", "car", T0 + 6 * MIN));
    e.event_started("c", true);
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.9f, LEAVES, T0 + 10 * MIN).verdict, (int)E::early_already_sent);
    RTF_ASSERT_EQUAL((int)e.consider("c", "car", 0.8f, PARKED_CAR, T0 + 10 * MIN).verdict, (int)E::early_already_sent);
    // The detections themselves are per event: the first event's person isn't "sent early" in the third.
    RTF_ASSERT(!e.sent_early("c", "person", T0));

    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.9f, LEAVES, T0 + 20 * MIN).verdict, (int)E::early_sent);

    // A continue on a camera with no event before it is a plain start.
    e.event_started("d", true);
    RTF_ASSERT_EQUAL((int)e.consider("d", "person", 0.9f, LEAVES, T0).verdict, (int)E::early_sent);
}

void test_r_early_alerts::test_log_notes()
{
    // A box for the log: corners and size, whole pixels.
    RTF_ASSERT_EQUAL(box_text(box(400, 300, 160, 90)), string("[400,300 560,390] 160x90"));
    RTF_ASSERT_EQUAL(box_text({10.4f, 20.6f, 30.5f, 41.0f}), string("[10,21 31,41] 20x20"));

    E e;
    // Nothing learnt: no anchor of the class.
    RTF_ASSERT_EQUAL(e.nearest_anchor("c", "car", PARKED_CAR, T0), string("no car anchor"));

    // Each person, vehicle or animal in the start frame gets a note; other classes don't.
    const r_box FAR_CAR = box(300, 200, 20, 12);
    vector<string> notes;
    e.event_started("c");
    const r_box TRUCK = box(100, 400, 60, 40);
    RTF_ASSERT(e.event_ended("c", T0, {{"car", PARKED_CAR}, {"car", FAR_CAR}, {"cat", LEAVES}, {"pottedplant", LEAVES}, {"dog", LEAVES}, {"truck", TRUCK}},
                             {{"car", PARKED_CAR}, {"car", shift(FAR_CAR, 8, 0)}, {"cat", shift(LEAVES, 12, 0)}, {"truck", shift(TRUCK, 30, 0)}}, &notes));
    RTF_ASSERT_EQUAL((int)notes.size(), 5);
    RTF_ASSERT_EQUAL(notes[0], string("car [400,300 560,390] 160x90: end-frame IoU 1.00: new anchor: 1 sighting, strong, active"));
    // A small far car whose box moved 8 px (of its 20): IoU 0.43, but jitter in place, so a sighting.
    RTF_ASSERT_EQUAL(notes[1], string("car [300,200 320,212] 20x12: end-frame IoU 0.43, a small box jittering in place: new anchor: 1 sighting, weak, not active"));
    RTF_ASSERT_EQUAL(notes[2], string("cat [60,120 100,210] 40x90: end-frame IoU 0.54: new anchor: 1 sighting, weak, not active"));
    RTF_ASSERT_EQUAL(notes[3], string("dog [60,120 100,210] 40x90: no dog in the end frame: not learnt"));
    // A truck that moved 30 px: neither.
    RTF_ASSERT_EQUAL(notes[4], string("truck [100,400 160,440] 60x40: end frame's best truck IoU 0.33, under 0.50: not learnt"));

    // Seen again in a later event: the anchor's count and state.
    notes.clear();
    e.event_started("c");
    e.event_ended("c", T0 + HOUR, {{"cat", LEAVES}}, {{"cat", shift(LEAVES, 12, 0)}}, &notes);
    RTF_ASSERT_EQUAL((int)notes.size(), 1);
    RTF_ASSERT_EQUAL(notes[0], string("cat [60,120 100,210] 40x90: end-frame IoU 0.54: anchor seen again (IoU 1.00): 2 sightings, weak, active"));

    // The nearest anchor of the class, active or not; another class's anchors don't count.
    RTF_ASSERT_EQUAL(e.nearest_anchor("c", "car", shift(PARKED_CAR, 16, 0), T0 + HOUR),
                     string("nearest car anchor [400,300 560,390] 160x90: IoU 0.82, 1 sighting, strong, active"));
    RTF_ASSERT_EQUAL(e.nearest_anchor("c", "car", PARKED_CAR, T0 + 25 * HOUR),
                     string("nearest car anchor [400,300 560,390] 160x90: IoU 1.00, 1 sighting, strong, not active"));
    RTF_ASSERT_EQUAL(e.nearest_anchor("c", "truck", PARKED_CAR, T0 + HOUR), string("no truck anchor"));
    RTF_ASSERT_EQUAL(e.nearest_anchor("other", "car", PARKED_CAR, T0 + HOUR), string("no car anchor"));
    // With two car anchors, the one that overlaps best, whichever was learnt first.
    const r_box SECOND_CAR = box(20, 330, 150, 80);
    e.event_started("c");
    e.event_ended("c", T0 + HOUR, {{"car", SECOND_CAR}}, {{"car", SECOND_CAR}});
    RTF_ASSERT_EQUAL(e.nearest_anchor("c", "car", shift(SECOND_CAR, 4, 0), T0 + HOUR).substr(0, 42),
                     string("nearest car anchor [20,330 170,410] 150x80"));
    // Without a notes list, learning is as before.
    RTF_ASSERT(_event(e, T0 + 2 * HOUR, {{"car", PARKED_CAR}}, {{"car", PARKED_CAR}}));
}

void test_r_early_alerts::test_small_parked_car()
{
    // YOLO's jitter on a far car's small box: the same place, though IoU says otherwise.
    const r_box FAR_CAR = box(300, 200, 20, 12);
    RTF_ASSERT(box_iou(FAR_CAR, shift(FAR_CAR, 8, 0)) < 0.5f);
    RTF_ASSERT(same_place("car", FAR_CAR, shift(FAR_CAR, 8, 0), 0.5f));
    RTF_ASSERT(same_place("truck", FAR_CAR, shift(FAR_CAR, -8, 6), 0.5f));
    RTF_ASSERT(!same_place("car", FAR_CAR, shift(FAR_CAR, 9, 0), 0.5f));
    // Half the box, on a short side: 6 px of its 12.
    RTF_ASSERT(!same_place("car", FAR_CAR, shift(FAR_CAR, 0, 7), 0.5f));
    // A box much bigger or smaller isn't the same car, even on the same centre (each of these has IoU under 0.5).
    RTF_ASSERT(!same_place("car", FAR_CAR, {294.5f, 197.5f, 325.5f, 214.5f}, 0.5f));   // 31x17: too wide
    RTF_ASSERT(!same_place("car", FAR_CAR, {295.5f, 196.5f, 324.5f, 215.5f}, 0.5f));   // 29x19: too tall
    RTF_ASSERT(!same_place("car", {294.5f, 197.5f, 325.5f, 214.5f}, FAR_CAR, 0.5f));   // either way round
    RTF_ASSERT(box_iou(FAR_CAR, box(300, 200, 30, 18)) < 0.5f);
    RTF_ASSERT(same_place("car", FAR_CAR, box(300, 200, 30, 18), 0.5f));               // 1.5 times: still the car
    // Persons and animals: IoU only.
    RTF_ASSERT(!same_place("person", FAR_CAR, shift(FAR_CAR, 8, 0), 0.5f));
    RTF_ASSERT(!same_place("cat", FAR_CAR, shift(FAR_CAR, 8, 0), 0.5f));
    RTF_ASSERT(same_place("person", PARKED_CAR, shift(PARKED_CAR, 8, 0), 0.5f));
    // A big car that drove on, and an empty box, aren't.
    RTF_ASSERT(!same_place("car", PARKED_CAR, shift(PARKED_CAR, 70, 0), 0.5f));
    RTF_ASSERT(!same_place("car", box(300, 200, 0, 12), box(300, 200, 0, 12), 0.5f));

    // Two events with the far car jittering between their start and end frames: an active (weak) anchor.
    E e;
    _event(e, T0, {{"car", FAR_CAR}}, {{"car", shift(FAR_CAR, 7, 1)}});
    RTF_ASSERT(e.anchor_count("c", T0) == 0);
    // Its start-frame box this time is 8 px from the first's (IoU 0.43): the same anchor, seen again.
    RTF_ASSERT(box_iou(FAR_CAR, shift(FAR_CAR, -8, 0)) < 0.5f);
    _event(e, T0 + HOUR, {{"car", shift(FAR_CAR, -8, 0)}}, {{"car", shift(FAR_CAR, -1, -2)}});
    RTF_ASSERT(e.anchor_count("c", T0 + HOUR) == 1);

    // Then a later sighting of it, a few px off (the anchor keeps its latest start-frame box: 8 px left), is held
    // from the early alert and left out of the record.
    const r_box LATER = shift(FAR_CAR, -4, 2);
    e.event_started("c");
    auto d = e.anchored("c", "car", LATER, T0 + 2 * HOUR);
    RTF_ASSERT_EQUAL((int)d.verdict, (int)E::early_anchored);
    RTF_ASSERT(!d.strong_anchor);
    RTF_ASSERT_EQUAL((int)e.consider("c", "car", 0.91f, LATER, T0 + 2 * HOUR).verdict, (int)E::early_anchored);
    RTF_ASSERT(e.is_parked_vehicle("c", "car", LATER, T0 + 2 * HOUR, {{"car", shift(FAR_CAR, -3, 0)}}));
    // A start frame whose box for it is 8 px off the anchor's (IoU 0.43) still shows it parked.
    RTF_ASSERT(e.is_parked_vehicle("c", "car", LATER, T0 + 2 * HOUR, {{"car", FAR_CAR}}));
    // anchored() records nothing: the car still isn't sent this event, nor marked so.
    RTF_ASSERT(!e.sent_early("c", "car", T0 + 2 * HOUR));
    // Not on it: elsewhere, another class, a class that doesn't alert, or once it has lapsed.
    RTF_ASSERT_EQUAL((int)e.anchored("c", "car", shift(FAR_CAR, 40, 0), T0 + 2 * HOUR).verdict, (int)E::early_not_alerting);
    RTF_ASSERT_EQUAL((int)e.anchored("c", "truck", LATER, T0 + 2 * HOUR).verdict, (int)E::early_not_alerting);
    RTF_ASSERT_EQUAL((int)e.anchored("c", "pottedplant", LATER, T0 + 2 * HOUR).verdict, (int)E::early_not_alerting);
    RTF_ASSERT_EQUAL((int)e.anchored("c", "car", LATER, T0 + HOUR + 25 * HOUR).verdict, (int)E::early_not_alerting);
    // Of two anchors it's on (IoU 0.56 with the first learnt, 0.73 with the second), the better one's IoU.
    _event(e, T0 + 2 * HOUR, {{"car", PARKED_CAR}}, {{"car", PARKED_CAR}});
    _event(e, T0 + 2 * HOUR, {{"car", shift(PARKED_CAR, 70, 0)}}, {{"car", shift(PARKED_CAR, 70, 0)}});
    auto two = e.anchored("c", "car", shift(PARKED_CAR, 45, 0), T0 + 2 * HOUR);
    RTF_ASSERT(two.anchor_iou > 0.7f && two.anchor_iou < 0.75f);
}

// From a real camera: a truck parked across a road, behind a feeder where a cat stands. YOLO finds the truck in
// about one look in three, mostly while the cat is in front of it, and the cat hides more or less of its right side.
static const r_box TRUCK_NARROW = {63, 318, 151, 408};   // 23:30, the cat over its right half
static const r_box TRUCK_MID = {65, 319, 177, 410};      // 01:15
static const r_box TRUCK_WIDE = {65, 314, 257, 412};     // 01:23, nothing in front
static const r_box CAT = {84, 152, 491, 488};

static E::r_look _look(int64_t ts, const vector<E::r_seen>& seen) { return {ts, seen}; }

// One event on camera "c" ending at ts, learnt from its looks alone (its first and last frames saw no vehicle).
static bool _looks_event(E& e, int64_t ts, const vector<E::r_look>& looks, vector<string>* notes = nullptr)
{
    e.event_started("c");
    return e.event_ended("c", ts, {}, {}, notes, &looks);
}

void test_r_early_alerts::test_partly_hidden_vehicle_is_the_same_place()
{
    // The same truck, more and less of it hidden: IoU alone says no, and so does the jitter rule (the widths differ
    // by more than half).
    RTF_ASSERT(box_iou(TRUCK_NARROW, TRUCK_WIDE) < 0.45f);
    RTF_ASSERT(same_place("truck", TRUCK_NARROW, TRUCK_WIDE, 0.5f));
    RTF_ASSERT(same_place("truck", TRUCK_WIDE, TRUCK_NARROW, 0.5f));
    RTF_ASSERT(same_place("car", TRUCK_MID, TRUCK_WIDE, 0.85f));
    // Vehicles only.
    RTF_ASSERT(!same_place("cat", TRUCK_NARROW, TRUCK_WIDE, 0.5f));
    RTF_ASSERT(!same_place("person", TRUCK_NARROW, TRUCK_WIDE, 0.5f));
    // Not the same top (a car in front of the truck sits lower) or not the same bottom (a cab), 14 px off here.
    RTF_ASSERT(!same_place("truck", {63, 328, 151, 408}, TRUCK_WIDE, 0.5f));
    RTF_ASSERT(!same_place("truck", {63, 318, 151, 398}, TRUCK_WIDE, 0.5f));
    RTF_ASSERT(same_place("truck", {63, 321, 151, 405}, TRUCK_WIDE, 0.5f));
    // On a small box the edges must be closer than that: a tenth of its height.
    RTF_ASSERT(same_place("car", {300, 200, 330, 240}, {300, 197, 370, 243}, 0.5f));
    RTF_ASSERT(!same_place("car", {300, 200, 330, 240}, {300, 195, 370, 245}, 0.5f));
    // Too little of it showing (a quarter): no.
    RTF_ASSERT(!same_place("truck", {63, 316, 111, 410}, TRUCK_WIDE, 0.5f));
    // Beside it and overlapping, not inside it: no.
    RTF_ASSERT(!same_place("truck", {170, 314, 330, 412}, TRUCK_WIDE, 0.5f));
    // The pickup's cab against the whole pickup, and the SUV passing a parked car (both real): no.
    RTF_ASSERT(!same_place("car", {29, 207, 127, 313}, {0, 246, 157, 500}, 0.5f));
    RTF_ASSERT(!same_place("car", {395, 178, 481, 211}, {381, 188, 490, 227}, 0.5f));
}

void test_r_early_alerts::test_parked_vehicle_learnt_from_looks()
{
    const int64_t S = 1000;
    E e;
    // The truck in no first or last frame, so the frames alone never learn it.
    RTF_ASSERT(!_event(e, T0, {}, {}));

    // In the same place in looks 8 s apart: a sighting. One sighting is no anchor yet.
    vector<string> notes;
    RTF_ASSERT(_looks_event(e, T0 + MIN, {_look(T0 + 5 * S, {{"cat", CAT}}), _look(T0 + 7 * S, {{"cat", CAT}, {"truck", TRUCK_NARROW}}),
                                          _look(T0 + 15 * S, {{"cat", CAT}, {"truck", {63, 317, 165, 408}}})}, &notes));
    RTF_ASSERT_EQUAL(e.anchor_count("c", T0 + MIN), (size_t)0);
    RTF_ASSERT_EQUAL(notes.size(), (size_t)1);
    RTF_ASSERT_EQUAL(notes[0], string("truck [63,318 151,408] 88x90: in one place through the event's looks: new anchor: 1 sighting, weak, not active"));
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "truck", 0.8f, TRUCK_NARROW, T0 + 2 * MIN).verdict, (int)E::early_sent);

    // A second event, more of the truck showing: the same anchor, active now. A cat is never learnt from looks.
    notes.clear();
    RTF_ASSERT(_looks_event(e, T0 + HOUR, {_look(T0 + HOUR - 20 * S, {{"cat", CAT}, {"truck", TRUCK_MID}}),
                                           _look(T0 + HOUR - 10 * S, {{"cat", CAT}, {"truck", {63, 317, 199, 412}}})}, &notes));
    RTF_ASSERT_EQUAL(e.anchor_count("c", T0 + HOUR), (size_t)1);
    RTF_ASSERT(notes.size() == 1 && notes[0].find(": in one place through the event's looks: anchor seen again (IoU 0.7") != string::npos);
    RTF_ASSERT(notes[0].find("2 sightings, weak, active") != string::npos);
    RTF_ASSERT(e.nearest_anchor("c", "cat", CAT, T0 + HOUR) == "no cat anchor");

    // So the truck doesn't alert again, however much of it shows.
    e.event_started("c");
    for(const auto& b : {TRUCK_NARROW, TRUCK_MID, TRUCK_WIDE})
        RTF_ASSERT_EQUAL((int)e.consider("c", "truck", 0.8f, b, T0 + HOUR + MIN).verdict, (int)E::early_anchored);
    // A truck somewhere else does.
    RTF_ASSERT_EQUAL((int)e.consider("c", "truck", 0.8f, shift(TRUCK_WIDE, 250, 0), T0 + HOUR + MIN).verdict, (int)E::early_sent);

    // What is not a sighting.
    const r_box SPOT = box(300, 300, 160, 90);
    auto learnt = [&](const vector<E::r_look>& looks) {
        E f;
        f.event_started("c");
        f.event_ended("c", T0, {}, {}, nullptr, &looks);
        return f.nearest_anchor("c", "car", SPOT, T0) != "no car anchor";
    };
    RTF_ASSERT(learnt({_look(T0, {{"car", SPOT}}), _look(T0 + 5 * S, {{"car", SPOT}})}));
    // YOLO calls it a truck in one look and a car in the next: still the one vehicle sitting there.
    RTF_ASSERT(learnt({_look(T0, {{"car", SPOT}}), _look(T0 + 5 * S, {{"truck", shift(SPOT, 3, 2)}})}));
    // Looks under STILL_LOOKS_MS apart, or one look only.
    RTF_ASSERT(!learnt({_look(T0, {{"car", SPOT}}), _look(T0 + 4 * S, {{"car", SPOT}})}));
    RTF_ASSERT(!learnt({_look(T0, {{"car", SPOT}})}));
    RTF_ASSERT(!learnt({}));
    // A car that pulls up: seen short of the spot first, then in it for 10 s.
    RTF_ASSERT(!learnt({_look(T0, {{"car", shift(SPOT, -120, 0)}}), _look(T0 + 2 * S, {{"car", SPOT}}), _look(T0 + 12 * S, {{"car", SPOT}})}));
    // A car that leaves: in the spot for 10 s, then seen moving off it.
    RTF_ASSERT(!learnt({_look(T0, {{"car", SPOT}}), _look(T0 + 10 * S, {{"car", SPOT}}), _look(T0 + 12 * S, {{"car", shift(SPOT, 100, 20)}})}));
    // A car driving through, in a new place at every look.
    RTF_ASSERT(!learnt({_look(T0, {{"car", shift(SPOT, -200, 0)}}), _look(T0 + 3 * S, {{"car", SPOT}}), _look(T0 + 6 * S, {{"car", shift(SPOT, 200, 0)}})}));
    // Something small inside its box (its cab, boxed too) or something larger over it (a bus passing behind) says
    // nothing about whether it moved.
    RTF_ASSERT(learnt({_look(T0, {{"car", SPOT}}), _look(T0 + 3 * S, {{"car", box(400, 305, 50, 40)}}), _look(T0 + 6 * S, {{"car", SPOT}})}));
    RTF_ASSERT(learnt({_look(T0, {{"car", SPOT}}), _look(T0 + 3 * S, {{"bus", box(200, 150, 400, 260)}}), _look(T0 + 6 * S, {{"car", SPOT}})}));
    // There when the event began, sitting through three looks, gone when it ended: it drove off after them. Not
    // learnt, or the next two hours would take a car arriving there for it.
    {
        const vector<E::r_look> sat = {_look(T0, {{"car", SPOT}}), _look(T0 + 3 * S, {{"car", SPOT}}), _look(T0 + 6 * S, {{"car", SPOT}})};
        E f;
        vector<string> said;
        f.event_started("c");
        RTF_ASSERT(!f.event_ended("c", T0 + MIN, {{"car", SPOT}}, {}, &said, &sat));
        RTF_ASSERT(f.nearest_anchor("c", "car", SPOT, T0 + MIN) == "no car anchor");
        RTF_ASSERT_EQUAL(said.size(), (size_t)2);
        RTF_ASSERT(said[0].find("no car in the end frame: not learnt") != string::npos);
        RTF_ASSERT(said[1].find(": in one place through the event's looks, but in the start frame and not the end frame: not learnt") != string::npos);
        // The start frame called it a truck: the same vehicle, the same answer.
        E g;
        g.event_started("c");
        RTF_ASSERT(!g.event_ended("c", T0 + MIN, {{"truck", shift(SPOT, 2, 1)}}, {}, nullptr, &sat));
        // Something else in the start frame, or a vehicle somewhere else, doesn't stop it being learnt.
        E h;
        h.event_started("c");
        RTF_ASSERT(h.event_ended("c", T0 + MIN, {{"person", SPOT}, {"car", shift(SPOT, -250, 0)}}, {}, nullptr, &sat));
        RTF_ASSERT(h.nearest_anchor("c", "car", SPOT, T0 + MIN) != "no car anchor");
        // Still there at the end, under the detector's other name (so the two frames alone don't pair it): it never
        // left, and the looks learn it.
        E m;
        m.event_started("c");
        RTF_ASSERT(m.event_ended("c", T0 + MIN, {{"car", SPOT}}, {{"truck", shift(SPOT, 2, 1)}}, nullptr, &sat));
        RTF_ASSERT(m.nearest_anchor("c", "car", SPOT, T0 + MIN) != "no car anchor");
        // In neither frame (the truck behind the cat), or only in the end frame: learnt as before.
        RTF_ASSERT(learnt(sat));
        E k;
        k.event_started("c");
        RTF_ASSERT(k.event_ended("c", T0 + MIN, {}, {{"car", SPOT}}, nullptr, &sat));
        RTF_ASSERT(k.nearest_anchor("c", "car", SPOT, T0 + MIN) != "no car anchor");
    }

    // The detector's two names for one vehicle, look by look: each name gets its own sighting, so the vehicle is
    // parked whichever name the next event gives it.
    {
        E f;
        vector<E::r_look> flips;
        for(int n = 1; n <= 3; ++n)
        {
            const int64_t t = T0 + n * HOUR;
            flips = {_look(t - 20 * S, {{"truck", SPOT}}), _look(t - 15 * S, {{"car", SPOT}}), _look(t - 10 * S, {{"truck", SPOT}}),
                     _look(t - 5 * S, {{"car", SPOT}})};
            f.event_started("c");
            RTF_ASSERT(f.event_ended("c", t, {}, {}, nullptr, &flips));
        }
        const int64_t t = T0 + 3 * HOUR;
        RTF_ASSERT_EQUAL(f.anchor_count("c", t), (size_t)2);
        RTF_ASSERT(f.nearest_anchor("c", "truck", SPOT, t).find("3 sightings") != string::npos);
        RTF_ASSERT(f.nearest_anchor("c", "car", SPOT, t).find("3 sightings") != string::npos);
        RTF_ASSERT(f.is_parked_vehicle("c", "truck", SPOT, t, {}, nullptr, nullptr, &flips));
        RTF_ASSERT(f.is_parked_vehicle("c", "car", SPOT, t, {}, nullptr, nullptr, &flips));
        f.event_started("c");
        RTF_ASSERT_EQUAL((int)f.consider("c", "car", 0.8f, SPOT, t + MIN).verdict, (int)E::early_anchored);
        RTF_ASSERT_EQUAL((int)f.consider("c", "truck", 0.8f, SPOT, t + MIN).verdict, (int)E::early_anchored);
    }

    // A list of looks at its limit may be missing the later ones, where the vehicle could have moved: nothing is
    // learnt from it.
    {
        vector<E::r_look> many;
        for(int i = 0; i < E::MAX_LOOKS - 1; ++i)
            many.push_back(_look(T0 + i * S, {{"car", SPOT}}));
        RTF_ASSERT(E::whole_event(&many));
        RTF_ASSERT(learnt(many));
        many.push_back(_look(T0 + E::MAX_LOOKS * S, {{"car", SPOT}}));
        RTF_ASSERT(!E::whole_event(&many));
        RTF_ASSERT(!learnt(many));
        RTF_ASSERT(!E::whole_event(nullptr));
    }

    // A person standing still is not learnt from looks (the frames' own rule for persons is unchanged).
    {
        E f;
        f.event_started("c");
        f.event_ended("c", T0, {}, {}, nullptr, nullptr);
        vector<E::r_look> looks = {_look(T0, {{"person", LEAVES}}), _look(T0 + 10 * S, {{"person", LEAVES}})};
        f.event_started("c");
        RTF_ASSERT(!f.event_ended("c", T0, {}, {}, nullptr, &looks));
        RTF_ASSERT(f.nearest_anchor("c", "person", LEAVES, T0) == "no person anchor");
    }

    // Seen by the first and last frames and by the looks: one sighting for the event, not two.
    {
        E f;
        vector<E::r_look> looks = {_look(T0, {{"car", SPOT}}), _look(T0 + 20 * S, {{"car", shift(SPOT, 30, 0)}})};
        f.event_started("c");
        RTF_ASSERT(f.event_ended("c", T0 + MIN, {{"car", SPOT}}, {{"car", shift(SPOT, 30, 0)}}, nullptr, &looks));
        RTF_ASSERT(f.nearest_anchor("c", "car", SPOT, T0 + MIN).find("1 sighting, weak, not active") != string::npos);
        // Without looks, as before.
        f.event_started("c");
        RTF_ASSERT(f.event_ended("c", T0 + 2 * MIN, {{"car", SPOT}}, {{"car", shift(SPOT, 30, 0)}}));
        RTF_ASSERT(f.nearest_anchor("c", "car", SPOT, T0 + 2 * MIN).find("2 sightings, weak, active") != string::npos);
    }
}

void test_r_early_alerts::test_parked_vehicle_missed_in_the_start_frame()
{
    const int64_t S = 1000;
    E e;
    for(int64_t n = 0; n < 2; ++n)
        RTF_ASSERT(_looks_event(e, T0 + n * HOUR, {_look(T0 + n * HOUR - 20 * S, {{"truck", TRUCK_MID}}), _look(T0 + n * HOUR - 10 * S, {{"truck", TRUCK_MID}})}));
    const int64_t LAST = T0 + HOUR;   // when the anchor was last seen sitting there
    const int64_t T = LAST + 20 * MIN;
    RTF_ASSERT_EQUAL(e.anchor_count("c", T), (size_t)1);

    // Twenty minutes on the cat is back. The start frame misses the truck; it shows only while the cat is in front.
    vector<E::r_look> behind_cat = {_look(T, {}), _look(T + 5 * S, {{"cat", CAT}}), _look(T + 7 * S, {{"cat", CAT}, {"truck", TRUCK_NARROW}}),
                                    _look(T + 9 * S, {{"cat", CAT}})};
    string why;
    // Without the looks, as before: not in the start frame, so kept.
    RTF_ASSERT(!e.is_parked_vehicle("c", "truck", TRUCK_NARROW, T + 7 * S, {}));
    // With them: in place whenever the event saw it.
    RTF_ASSERT(e.is_parked_vehicle("c", "truck", TRUCK_NARROW, T + 7 * S, {}, nullptr, &why, &behind_cat));
    RTF_ASSERT_EQUAL(why, string("on its anchor (IoU 0.73), in place all event"));
    // In the start frame it is parked as it always was, and says so the old way.
    RTF_ASSERT(e.is_parked_vehicle("c", "truck", TRUCK_NARROW, T + 7 * S, {{"truck", TRUCK_WIDE}}, nullptr, &why, &behind_cat));
    RTF_ASSERT_EQUAL(why, string("on its anchor (IoU 0.73)"));

    // Looks that never show a vehicle in the spot say nothing for it: not parked by them.
    vector<E::r_look> cat_only = {_look(T, {}), _look(T + 5 * S, {{"cat", CAT}})};
    RTF_ASSERT(!e.is_parked_vehicle("c", "truck", TRUCK_NARROW, T + 7 * S, {}, nullptr, nullptr, &cat_only));
    vector<E::r_look> no_looks;
    RTF_ASSERT(!e.is_parked_vehicle("c", "truck", TRUCK_NARROW, T + 7 * S, {}, nullptr, nullptr, &no_looks));
    RTF_ASSERT(!E::in_place_through("truck", TRUCK_MID, no_looks, 0));
    RTF_ASSERT(!E::in_place_through("cat", CAT, {_look(T, {{"cat", CAT}}), _look(T + 9 * S, {{"cat", CAT}})}, 0));
    // A list of looks at its limit may be missing later ones: no vehicle is parked on its word.
    vector<E::r_look> full = behind_cat;
    while(full.size() < (size_t)E::MAX_LOOKS)
        full.push_back(_look(T + 20 * S + (int64_t)full.size(), {{"truck", TRUCK_NARROW}}));
    RTF_ASSERT(!e.is_parked_vehicle("c", "truck", TRUCK_NARROW, T + 7 * S, {}, nullptr, nullptr, &full));
    full.pop_back();
    RTF_ASSERT(e.is_parked_vehicle("c", "truck", TRUCK_NARROW, T + 7 * S, {}, nullptr, nullptr, &full));

    // A truck that pulls into the spot during the event (seen short of it first) is not the parked one.
    vector<E::r_look> pulls_in = {_look(T, {}), _look(T + 2 * S, {{"truck", shift(TRUCK_MID, -60, 0)}}), _look(T + 4 * S, {{"truck", TRUCK_MID}}),
                                  _look(T + 9 * S, {{"truck", TRUCK_MID}})};
    RTF_ASSERT(!e.is_parked_vehicle("c", "truck", TRUCK_MID, T + 9 * S, {}, nullptr, nullptr, &pulls_in));
    // Nor one that drives off it.
    vector<E::r_look> drives_off = {_look(T, {}), _look(T + 2 * S, {{"truck", TRUCK_MID}}), _look(T + 4 * S, {{"truck", shift(TRUCK_MID, 90, 10)}})};
    RTF_ASSERT(!e.is_parked_vehicle("c", "truck", TRUCK_MID, T + 2 * S, {}, nullptr, nullptr, &drives_off));
    // A truck somewhere else in the frame isn't on the anchor at all.
    RTF_ASSERT(!e.is_parked_vehicle("c", "truck", shift(TRUCK_MID, 300, 0), T + 7 * S, {}, nullptr, nullptr, &behind_cat));
    // Another class has no anchor there.
    RTF_ASSERT(!e.is_parked_vehicle("c", "car", TRUCK_NARROW, T + 7 * S, {}, nullptr, nullptr, &behind_cat));

    // Longer than STILL_THERE_MS since it was last seen sitting there: it may have left and come back, so only the
    // start frame makes it parked. The anchor itself is still active (it still holds the early alert).
    auto later = [&](int64_t t) {
        vector<E::r_look> looks = {_look(t, {}), _look(t + 7 * S, {{"truck", TRUCK_NARROW}})};
        return e.is_parked_vehicle("c", "truck", TRUCK_NARROW, t + 7 * S, {}, nullptr, nullptr, &looks);
    };
    RTF_ASSERT(later(LAST + E::STILL_THERE_MS - 8 * S));
    RTF_ASSERT(!later(LAST + E::STILL_THERE_MS));
    RTF_ASSERT_EQUAL(e.anchor_count("c", LAST + E::STILL_THERE_MS + MIN), (size_t)1);
    RTF_ASSERT(e.is_parked_vehicle("c", "truck", TRUCK_NARROW, LAST + 3 * HOUR, {{"truck", TRUCK_MID}}));
}

void test_r_early_alerts::test_vehicle_behind_a_mover()
{
    const int64_t S = 1000;
    // The cat covers 76% of the narrow truck box and is 17 times its size.
    RTF_ASSERT(E::behind_a_mover("truck", TRUCK_NARROW, {{"cat", CAT}, {"truck", TRUCK_NARROW}}));
    RTF_ASSERT(E::behind_a_mover("car", TRUCK_WIDE, {{"person", CAT}}));
    // Nothing in front of it, or only itself.
    RTF_ASSERT(!E::behind_a_mover("truck", TRUCK_NARROW, {}));
    RTF_ASSERT(!E::behind_a_mover("truck", TRUCK_NARROW, {{"truck", TRUCK_NARROW}}));
    // A dog its own size, or a person walking in front of it: not much larger than it.
    RTF_ASSERT(!E::behind_a_mover("truck", TRUCK_NARROW, {{"dog", {70, 330, 150, 430}}}));
    RTF_ASSERT(!E::behind_a_mover("truck", TRUCK_WIDE, {{"person", {120, 250, 200, 440}}}));
    // A big cat that covers under half of it.
    RTF_ASSERT(!E::behind_a_mover("truck", TRUCK_WIDE, {{"cat", {170, 152, 577, 488}}}));
    RTF_ASSERT(E::behind_a_mover("truck", TRUCK_WIDE, {{"cat", {160, 152, 567, 488}}}));
    // A bus over it is not something that explains the motion away, and neither is a plant.
    RTF_ASSERT(!E::behind_a_mover("truck", TRUCK_NARROW, {{"bus", CAT}, {"pottedplant", CAT}}));
    // Only vehicles are held this way: a dog inside the cat's box is its own alert.
    RTF_ASSERT(!E::behind_a_mover("dog", TRUCK_NARROW, {{"cat", CAT}}));
    RTF_ASSERT(!E::behind_a_mover("person", TRUCK_NARROW, {{"cat", CAT}}));

    E e;
    e.event_started("c");
    const vector<E::r_seen> with_cat = {{"cat", CAT}, {"truck", TRUCK_NARROW}};
    RTF_ASSERT_EQUAL((int)e.consider("c", "cat", 0.9f, CAT, T0, &with_cat).verdict, (int)E::early_sent);
    RTF_ASSERT_EQUAL((int)e.consider("c", "truck", 0.7f, TRUCK_NARROW, T0, &with_cat).verdict, (int)E::early_behind_mover);
    RTF_ASSERT(!e.sent_early("c", "truck", T0));
    // The next looks miss the cat (it is still there): the truck where it was held stays held, more of it showing
    // or not.
    const vector<E::r_seen> alone = {{"truck", TRUCK_MID}};
    RTF_ASSERT_EQUAL((int)e.consider("c", "truck", 0.8f, TRUCK_MID, T0 + 6 * S, &alone).verdict, (int)E::early_behind_mover);
    RTF_ASSERT_EQUAL((int)e.consider("c", "truck", 0.8f, TRUCK_NARROW, T0 + 12 * S).verdict, (int)E::early_behind_mover);
    // Below the floor is still below the floor.
    RTF_ASSERT_EQUAL((int)e.consider("c", "truck", 0.5f, TRUCK_NARROW, T0 + 13 * S, &with_cat).verdict, (int)E::early_below_floor);
    // Seen somewhere else, it has moved: sent, once.
    const r_box moved = shift(TRUCK_MID, 150, 20);
    const vector<E::r_seen> moving = {{"truck", moved}};
    RTF_ASSERT_EQUAL((int)e.consider("c", "truck", 0.8f, moved, T0 + 18 * S, &moving).verdict, (int)E::early_sent);
    RTF_ASSERT(e.sent_early("c", "truck", T0 + 18 * S));
    RTF_ASSERT_EQUAL((int)e.consider("c", "truck", 0.8f, TRUCK_NARROW, T0 + 20 * S, &with_cat).verdict, (int)E::early_already_sent);

    // A new event remembers none of it.
    e.event_ended("c", T0 + MIN, {}, {});
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "truck", 0.8f, TRUCK_MID, T0 + 2 * MIN, &alone).verdict, (int)E::early_sent);

    // Without the look's other detections, as before: no judgement, sent.
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "truck", 0.8f, TRUCK_NARROW, T0 + 3 * MIN).verdict, (int)E::early_sent);

    // The recording is cut and the event goes on: the truck held behind the cat stays held. A new event holds nothing.
    {
        E c;
        c.event_started("c");
        RTF_ASSERT_EQUAL((int)c.consider("c", "truck", 0.7f, TRUCK_NARROW, T0, &with_cat).verdict, (int)E::early_behind_mover);
        c.event_started("c", true);
        RTF_ASSERT_EQUAL((int)c.consider("c", "truck", 0.8f, TRUCK_MID, T0 + 6 * S, &alone).verdict, (int)E::early_behind_mover);
        RTF_ASSERT(!c.sent_early("c", "truck", T0 + 6 * S));
        c.event_started("c", true);
        RTF_ASSERT_EQUAL((int)c.consider("c", "truck", 0.8f, TRUCK_NARROW, T0 + 12 * S).verdict, (int)E::early_behind_mover);
        c.event_started("c");
        RTF_ASSERT_EQUAL((int)c.consider("c", "truck", 0.8f, TRUCK_MID, T0 + MIN, &alone).verdict, (int)E::early_sent);
    }

    // A car driving past behind the cat is held in the look that hides it and sent in the next, where it has moved on.
    e.event_started("c");
    const r_box passing = {100, 300, 260, 390};
    const vector<E::r_seen> first = {{"cat", CAT}, {"car", passing}};
    RTF_ASSERT_EQUAL((int)e.consider("c", "car", 0.8f, passing, T0 + 4 * MIN, &first).verdict, (int)E::early_behind_mover);
    const vector<E::r_seen> second = {{"cat", CAT}, {"car", shift(passing, 330, 0)}};
    RTF_ASSERT_EQUAL((int)e.consider("c", "car", 0.8f, shift(passing, 330, 0), T0 + 4 * MIN + S, &second).verdict, (int)E::early_sent);
}

void test_r_early_alerts::test_passing_vehicle_over_a_parked_one()
{
    // From a real camera: a car parked across the street, its anchor [381,188 490,227], strong. An SUV driving past
    // in front of it was boxed [395,178 481,211]: IoU about 0.4 with the anchor, within it across and overlapping it
    // for most of its height, so it was held as "part of a parked vehicle" and its alert waited for the event's end.
    const r_box PARKED = {381, 188, 490, 227};
    const r_box SUV = {395, 178, 481, 211};
    E e;
    RTF_ASSERT(_event(e, T0, {{"car", PARKED}}, {{"car", PARKED}}));
    RTF_ASSERT_EQUAL(e.anchor_count("c", T0 + MIN), (size_t)1);
    RTF_ASSERT(mostly_inside(SUV, PARKED));
    RTF_ASSERT(box_iou(SUV, PARKED) > 0.35f && box_iou(SUV, PARKED) < 0.45f);

    // The SUV is two thirds of the anchor's size: another vehicle, not a part of the parked one. Sent, with the
    // frame's other detections (none: the parked car wasn't found in that look) or without them.
    const vector<E::r_seen> frame = {{"car", SUV}};
    RTF_ASSERT_EQUAL((int)e.anchored("c", "car", SUV, T0 + MIN, &frame).verdict, (int)E::early_not_alerting);
    RTF_ASSERT(!e.part_of_parked_vehicle("c", "car", SUV, T0 + MIN, {}));
    e.event_started("c");
    RTF_ASSERT_EQUAL((int)e.consider("c", "car", 0.85f, SUV, T0 + MIN, &frame).verdict, (int)E::early_sent);
    // And kept in the record, the parked car in the start frame or not.
    RTF_ASSERT(!e.is_parked_vehicle("c", "car", SUV, T0 + MIN, {{"car", PARKED}}, &frame));

    // A box half the anchor's size or less inside it is still a part (a cab, a bonnet): held.
    const r_box PART = {400, 190, 470, 214};
    RTF_ASSERT((PART.x2 - PART.x1) * (PART.y2 - PART.y1) <= PART_AREA * (PARKED.x2 - PARKED.x1) * (PARKED.y2 - PARKED.y1));
    RTF_ASSERT(e.part_of_parked_vehicle("c", "car", PART, T0 + MIN, {}));
    auto held = e.anchored("c", "car", PART, T0 + MIN, &frame);
    RTF_ASSERT(held.verdict == E::early_anchored && held.part_of_vehicle);
    // Just over half: not a part.
    const r_box OVER_HALF = {400, 190, 480, 218};
    RTF_ASSERT(mostly_inside(OVER_HALF, PARKED));
    RTF_ASSERT((OVER_HALF.x2 - OVER_HALF.x1) * (OVER_HALF.y2 - OVER_HALF.y1) > PART_AREA * (PARKED.x2 - PARKED.x1) * (PARKED.y2 - PARKED.y1));
    RTF_ASSERT(!e.part_of_parked_vehicle("c", "car", OVER_HALF, T0 + MIN, {}));
    // The parked car itself, found again a few pixels off, is still on its anchor.
    RTF_ASSERT_EQUAL((int)e.anchored("c", "car", shift(PARKED, 4, 2), T0 + MIN, &frame).verdict, (int)E::early_anchored);
}


void test_r_early_alerts::test_frame_people_go_out_together()
{
    // Two people walk up together, a third stands where people stand all day (an anchor), a fourth is too faint, and
    // there is a dog: the first person goes out early, and the second with it; not the anchored, faint one or the dog.
    E e;
    auto step = box(260, 160, 60, 170);
    _event(e, T0, {{"person", step}}, {{"person", shift(step, 10, 4)}});
    _event(e, T0 + 40 * MIN, {{"person", step}}, {{"person", shift(step, 4, 8)}});
    _event(e, T0 + 80 * MIN, {{"person", step}}, {{"person", shift(step, 4, 8)}});
    const int64_t at = T0 + 90 * MIN;
    const vector<E::r_scored> frame = {
        {"person", LEAVES, 0.9f}, {"person", box(120, 100, 50, 160), 0.8f}, {"person", step, 0.95f},
        {"person", box(500, 100, 40, 120), 0.4f}, {"dog", box(200, 300, 60, 40), 0.9f},
    };
    e.event_started("c");
    // Before anything went out early, nobody goes with it.
    RTF_ASSERT(e.frame_people("c", at, frame, 0).empty());
    RTF_ASSERT_EQUAL((int)e.consider("c", "person", 0.9f, LEAVES, at).verdict, (int)E::early_sent);
    auto with = e.frame_people("c", at, frame, 0);
    RTF_ASSERT_EQUAL(with.size(), (size_t)1);
    RTF_ASSERT_EQUAL(with[0], (size_t)1);
    // They count as sent early, so the event's end doesn't send them again.
    RTF_ASSERT(e.sent_early("c", "person", at));
    // Another frame of the event (a later time) went out with nobody: it isn't the alert's.
    RTF_ASSERT(e.frame_people("c", at + 5000, frame, 0).empty());
    // A dog that went out early brings no people, nor does a bad index.
    RTF_ASSERT(e.frame_people("c", at, frame, 4).empty());
    RTF_ASSERT(e.frame_people("c", at, frame, 9).empty());
}

void test_r_early_alerts::test_only_a_settled_end_is_learnt_from_at_a_stop()
{
    // At a stop, an event that ended a while ago is over: learnt from. One that ended just now may have been ended by the
    // stop itself, with the motion still going: not.
    RTF_ASSERT(E::settled_end(T0, T0 + 60 * 60 * 1000));
    RTF_ASSERT(E::settled_end(T0, T0 + E::SETTLED_END_MS));
    RTF_ASSERT(!E::settled_end(T0, T0 + E::SETTLED_END_MS - 1));
    RTF_ASSERT(!E::settled_end(T0, T0));
    // The clock was set back since: not known to be over.
    RTF_ASSERT(!E::settled_end(T0, T0 - 5000));
    // No shorter than a quit may take, all of which can pass between the engine ending an event and the plugin's stop.
    RTF_ASSERT(E::SETTLED_END_MS >= 10000);
}

void test_r_early_alerts::test_an_event_that_ends_on_its_start_frame()
{
    // Started by one frame and ended before the next: that frame is no end frame to compare with itself.
    RTF_ASSERT(E::ends_on_start_frame(T0, T0, false));
    // Any later frame is, looked at before the end or not.
    RTF_ASSERT(!E::ends_on_start_frame(T0, T0 + 1000, false));
    RTF_ASSERT(!E::ends_on_start_frame(T0, T0 + 1000, true));
    // The clock set back during the event: it ends "before" it started, but frames after the first were looked at, so
    // its end frame is another one, and a parked car is still told by it.
    RTF_ASSERT(!E::ends_on_start_frame(T0, T0 - 3600 * 1000, true));
    RTF_ASSERT(!E::ends_on_start_frame(T0, T0, true));
}
