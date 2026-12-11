#include "test_r_tier_outputs.h"
#include "r_vss/r_tier_outputs.h"
#include "r_vss/r_camera_stats.h"
#include "r_vss/r_system_plugin_host.h"
#include "r_vss/r_detection_planner.h"
#include "r_utils/3rdparty/json/json.h"
#include <algorithm>
#include <functional>
#include <string>
#include <map>
#include <tuple>
#include <vector>

using namespace r_vss;
using namespace std;
using json = nlohmann::json;

REGISTER_TEST_FIXTURE(test_r_tier_outputs);

static const int64_t T0 = 1767225600000LL;   // 2026-01-01T00:00:00Z

// The camera says "animal", not which: it stays "animal" (it used to become
// "dog"), "vehicle" stays "vehicle" (it used to become "car"). Classes no
// consumer acts on are left out.
void test_r_tier_outputs::test_camera_report_keeps_the_cameras_word()
{
    RTF_ASSERT_EQUAL(camera_report_class("person"), string("person"));
    RTF_ASSERT_EQUAL(camera_report_class("vehicle"), string("vehicle"));
    RTF_ASSERT_EQUAL(camera_report_class("animal"), string("animal"));
    RTF_ASSERT_EQUAL(camera_report_class("package"), string());
    RTF_ASSERT_EQUAL(camera_report_class("visitor"), string());
    RTF_ASSERT_EQUAL(camera_report_class("face"), string());
    RTF_ASSERT_EQUAL(camera_report_class("motion"), string());
    // The stats and the tier controller group them as their own group.
    RTF_ASSERT_EQUAL(detection_group("animal"), string("animal"));
    RTF_ASSERT_EQUAL(detection_group("vehicle"), string("vehicle"));
    RTF_ASSERT(reported_class("animal") && reported_class("vehicle") && reported_class("person"));

    // What the pass reports: people, the vehicles a home camera sees (a motorcycle under either of the detector's
    // names) and animals, whichever way the switch is.
    for(bool keep : {true, false})
    {
        for(auto c : {"person", "car", "truck", "bus", "bicycle", "motorcycle", "motorbike", "dog", "cat", "bird"})
            RTF_ASSERT(reported_class(c, keep));
        for(auto c : {"bowl", "toilet", "frisbee", "traffic light", ""})
            RTF_ASSERT(!reported_class(c, keep));
    }

    // A train, an airplane or a boat: never a vehicle, and in the record only while the switch keeps them. Both
    // ways of finding objects ask the same switch: the pass (reported_class) and the YOLO plugin (recorded_class).
    for(auto c : {"train", "airplane", "aeroplane", "boat"})
    {
        RTF_ASSERT(unlikely_class(c));
        RTF_ASSERT(detection_group(c) != "vehicle");
        RTF_ASSERT(reported_class(c, true));
        RTF_ASSERT(!reported_class(c, false));
        RTF_ASSERT(recorded_class(c, true));
        RTF_ASSERT(!recorded_class(c, false));
        // As built.
        RTF_ASSERT_EQUAL(reported_class(c), RECORD_UNLIKELY_CLASSES);
        RTF_ASSERT_EQUAL(recorded_class(c), RECORD_UNLIKELY_CLASSES);
    }
    // The plugin's record keeps every other class either way: the switch is only for those.
    for(auto c : {"person", "car", "motorbike", "dog", "bowl", "toilet", "frisbee"})
    {
        RTF_ASSERT(!unlikely_class(c));
        RTF_ASSERT(recorded_class(c, true) && recorded_class(c, false));
    }
    // They are kept as built: leaving them out is a decision still to make.
    RTF_ASSERT(RECORD_UNLIKELY_CLASSES);
}

void test_r_tier_outputs::test_camera_report_has_no_box()
{
    auto d = camera_report("cam-1", "animal", T0);
    RTF_ASSERT(is_camera_report(d));
    RTF_ASSERT_EQUAL(d.source, string("camera"));
    RTF_ASSERT_EQUAL(d.camera_id, string("cam-1"));
    RTF_ASSERT_EQUAL(d.class_name, string("animal"));
    RTF_ASSERT(d.ts == T0);
    RTF_ASSERT(d.confidence == 0.0f);
    RTF_ASSERT(d.x1 == 0.0f && d.y1 == 0.0f && d.x2 == 0.0f && d.y2 == 0.0f);
    r_detection yolo {"cam-1", T0, "cat", 0.8f, 1, 2, 3, 4};
    RTF_ASSERT(!is_camera_report(yolo));
}

// A camera report is written with no confidence and no box (the whole frame at
// confidence 1 claimed a place and a certainty no one measured); a YOLO
// detection keeps both, normalised from 640x640.
void test_r_tier_outputs::test_analytics_json_leaves_out_a_reports_box()
{
    auto j = json::parse(analytics_json(T0, T0 + 5000, {camera_report("cam-1", "animal", T0)}, "camera"));
    auto& a = j["analytics"];
    RTF_ASSERT_EQUAL(a["source"].get<string>(), string("camera"));
    RTF_ASSERT_EQUAL(a["total_detections"].get<int>(), 1);
    auto& d = a["detections"][0];
    RTF_ASSERT_EQUAL(d["class_name"].get<string>(), string("animal"));
    RTF_ASSERT(d.contains("timestamp"));
    for(auto key : {"confidence", "x1", "y1", "x2", "y2"})
        RTF_ASSERT(!d.contains(key));

    r_detection yolo {"cam-1", T0 + 1000, "cat", 0.75f, 64, 128, 320, 640};
    auto k = json::parse(analytics_json(T0, T0 + 5000, {yolo}, "detection_pass"));
    auto& e = k["analytics"]["detections"][0];
    RTF_ASSERT_EQUAL(e["class_name"].get<string>(), string("cat"));
    RTF_ASSERT(e["confidence"].get<float>() == 0.75f);
    RTF_ASSERT(e["x1"].get<float>() == 0.1f && e["y1"].get<float>() == 0.2f && e["x2"].get<float>() == 0.5f && e["y2"].get<float>() == 1.0f);
}

namespace
{
struct posted { int n {0}; string class_name; float confidence {-1}, x1 {-1}, y1 {-1}, x2 {-1}, y2 {-1}; } got;
void v2_fn(r_system_plugin_handle, const char*, int64_t, const char* class_name, float confidence,
           float x1, float y1, float x2, float y2, int64_t)
{
    ++got.n;
    got.class_name = class_name;
    got.confidence = confidence;
    got.x1 = x1; got.y1 = y1; got.x2 = x2; got.y2 = y2;
}
}

// Over the plugin ABI a report keeps the camera's word, with the box and
// confidence all 0: the documented "no box".
void test_r_tier_outputs::test_plugins_get_a_report_with_no_box()
{
    auto d = camera_report("cam-1", "vehicle", T0);
    got = posted();
    post_detection_to_plugin(reinterpret_cast<r_system_plugin_handle>(&d), nullptr, v2_fn, d, T0 + 100);
    RTF_ASSERT(got.n == 1);
    RTF_ASSERT_EQUAL(got.class_name, string("vehicle"));
    RTF_ASSERT(got.confidence == 0.0f && got.x1 == 0.0f && got.y1 == 0.0f && got.x2 == 0.0f && got.y2 == 0.0f);
}

// A camera that leaves tier 1 mid MOG2 window never gets MOG2's end event: the plugin is told the window closed.
void test_r_tier_outputs::test_leaving_tier_1_closes_an_open_mog2_window()
{
    std::map<string, int64_t> starts {{"cam-1", T0}, {"cam-2", T0}};
    vector<tuple<string, bool, int64_t>> told;
    auto notify = [&](const string& id, bool started, int64_t ts) { told.push_back({id, started, ts}); };

    RTF_ASSERT(close_open_mog2_window(starts, "cam-1", T0 + 500, notify));
    RTF_ASSERT_EQUAL(told.size(), (size_t)1);
    RTF_ASSERT(told[0] == make_tuple(string("cam-1"), false, T0 + 500));
    RTF_ASSERT_EQUAL(starts.size(), (size_t)1);   // cam-2's is left alone

    // No window open: nothing to say.
    RTF_ASSERT(!close_open_mog2_window(starts, "cam-1", T0 + 900, notify));
    RTF_ASSERT_EQUAL(told.size(), (size_t)1);

    // MOG2's end for cam-1 arriving after that close (a removal): not told again.
    RTF_ASSERT(!end_mog2_window(starts, "cam-1", T0 + 300, notify));
    RTF_ASSERT_EQUAL(told.size(), (size_t)1);

    // An open window's end: told once, with when it opened, and a second end says nothing.
    auto opened = end_mog2_window(starts, "cam-2", T0 + 700, notify);
    RTF_ASSERT(opened && *opened == T0);
    RTF_ASSERT_EQUAL(told.size(), (size_t)2);
    RTF_ASSERT(told[1] == make_tuple(string("cam-2"), false, T0 + 700));
    RTF_ASSERT(starts.empty());
    RTF_ASSERT(!end_mog2_window(starts, "cam-2", T0 + 800, notify));
    RTF_ASSERT_EQUAL(told.size(), (size_t)2);
}

static r_detection _pd(const string& cls, float x, float y, float w, float h, int64_t ts, float conf = 0.9f)
{
    r_detection d;
    d.camera_id = "cats";
    d.ts = ts;
    d.class_name = cls;
    d.confidence = conf;
    d.x1 = x; d.y1 = y; d.x2 = x + w; d.y2 = y + h;
    return d;
}

static r_detection_session _ps(int64_t start, const vector<r_detection>& pre_roll, const vector<r_detection>& first,
                               const vector<r_detection>& last, const vector<r_detection>& kept)
{
    r_detection_session s;
    s.camera_id = "cats";
    s.start_ms = start;
    s.end_ms = start + 80000;
    s.pre_roll = pre_roll;
    s.first_frame = first;
    s.last_frame = last;
    s.detections = kept;
    return s;
}

// A car parked far off on a street (a 20x12 px box that YOLO puts a few px off in each frame) went out as a car
// alert in every session on tier 3, and was in the record of a cat's event on a porch.
void test_r_tier_outputs::test_pass_parked_car()
{
    const int64_t H = 60 * 60 * 1000;
    auto car = [](float dx, float dy, int64_t ts, float conf = 0.91f) { return _pd("car", 300 + dx, 200 + dy, 20, 12, ts, conf); };
    r_early_alerts anchors;

    // Nothing learnt: the car is sent, and the record keeps it.
    vector<string> notes;
    auto now = pass_alert_now(anchors, "cats", {car(0, 0, T0)}, &notes);
    RTF_ASSERT_EQUAL(now.size(), (size_t)1);
    RTF_ASSERT_EQUAL(notes.size(), (size_t)1);
    RTF_ASSERT_EQUAL(notes[0], string("car [300,200 320,212] 20x12 at 91%: sent, no car anchor"));

    // Two sessions with it sitting in their first and last frames (jittering): an anchor.
    RTF_ASSERT(pass_learn(anchors, _ps(T0, {}, {car(0, 0, T0)}, {car(7, 1, T0 + 80000)}, {})));
    RTF_ASSERT(anchors.anchor_count("cats", T0 + 80000) == 0);
    notes.clear();
    RTF_ASSERT(pass_learn(anchors, _ps(T0 + H, {}, {car(-3, 0, T0 + H)}, {car(4, -1, T0 + H + 80000)}, {}), &notes));
    RTF_ASSERT(anchors.anchor_count("cats", T0 + H + 80000) == 1);
    RTF_ASSERT_EQUAL(notes.size(), (size_t)1);
    RTF_ASSERT(notes[0].find("anchor seen again") != string::npos && notes[0].find("2 sightings, weak, active") != string::npos);

    // The cat's session: the car is held from the instant alert, the cat goes.
    const int64_t T = T0 + 2 * H;
    auto cat = _pd("cat", 200, 400, 90, 70, T + 2000, 0.86f);
    notes.clear();
    now = pass_alert_now(anchors, "cats", {car(5, 1, T + 2000), cat}, &notes);
    RTF_ASSERT_EQUAL(now.size(), (size_t)1);
    RTF_ASSERT_EQUAL(now[0].class_name, string("cat"));
    RTF_ASSERT_EQUAL(notes.size(), (size_t)1);
    RTF_ASSERT(notes[0].find("car [305,201 325,213] 20x12 at 91%: held, on a recurring static anchor (IoU ") == 0);

    // The record leaves the car out (it was in the pre-roll), keeps the cat.
    notes.clear();
    auto kept = pass_record(anchors, _ps(T, {car(1, 0, T - 3000)}, {car(-2, 1, T)}, {car(3, 0, T + 80000)},
                                         {car(5, 1, T + 2000), cat, car(-4, 0, T + 6000), car(2, 2, T + 10000)}), &notes);
    RTF_ASSERT_EQUAL(kept.size(), (size_t)1);
    RTF_ASSERT_EQUAL(kept[0].class_name, string("cat"));
    // The tally, then each one left out (up to three) with why.
    RTF_ASSERT_EQUAL(notes.size(), (size_t)4);
    RTF_ASSERT_EQUAL(notes[0], string("car: 0 kept, 3 left out as parked"));
    RTF_ASSERT(notes[1].find("car [305,201 325,213] 20x12 at 91%: left out, on its anchor (IoU ") == 0);
    RTF_ASSERT(notes[3].find(": left out, on its anchor (IoU ") != string::npos);
    // At most three of them listed, however many are left out.
    notes.clear();
    pass_record(anchors, _ps(T, {car(1, 0, T - 3000)}, {car(-2, 1, T)}, {}, {car(5, 1, T + 2000), car(-4, 0, T + 6000), car(2, 2, T + 10000),
                                                                               car(1, 1, T + 14000), car(0, 0, T + 18000)}), &notes);
    RTF_ASSERT_EQUAL(notes.size(), (size_t)4);
    RTF_ASSERT_EQUAL(notes[0], string("car: 0 kept, 5 left out as parked"));

    // Seen only in the first frame, not the pre-roll (YOLO missed it there): still parked before the session.
    kept = pass_record(anchors, _ps(T, {}, {car(0, 0, T)}, {}, {car(5, 1, T + 2000)}));
    RTF_ASSERT(kept.empty());
    // And only in the pre-roll (the first frame missed it): the same.
    kept = pass_record(anchors, _ps(T, {car(1, 0, T - 3000)}, {cat}, {}, {car(5, 1, T + 2000), cat}));
    RTF_ASSERT_EQUAL(kept.size(), (size_t)1);
    RTF_ASSERT_EQUAL(kept[0].class_name, string("cat"));

    // A car pulling into the spot during the session (not in the pre-roll or the first frame) is kept, and says why.
    notes.clear();
    kept = pass_record(anchors, _ps(T, {}, {cat}, {}, {cat, car(0, 0, T + 9000)}), &notes);
    RTF_ASSERT_EQUAL(kept.size(), (size_t)2);
    RTF_ASSERT_EQUAL(notes.size(), (size_t)1);
    RTF_ASSERT(notes[0].find("car: 1 kept, 0 left out as parked; first kept [300,200 320,212] 20x12, nearest car anchor ") == 0);

    // A car elsewhere is sent; another camera has no anchors; a camera's own report (no box) always goes.
    now = pass_alert_now(anchors, "cats", {_pd("car", 100, 300, 20, 12, T)}, nullptr);
    RTF_ASSERT_EQUAL(now.size(), (size_t)1);
    now = pass_alert_now(anchors, "porch", {car(5, 1, T)}, nullptr);
    RTF_ASSERT_EQUAL(now.size(), (size_t)1);
    now = pass_alert_now(anchors, "cats", {camera_report("cats", "vehicle", T)}, nullptr);
    RTF_ASSERT_EQUAL(now.size(), (size_t)1);
    kept = pass_record(anchors, _ps(T, {car(0, 0, T)}, {car(0, 0, T)}, {}, {camera_report("cats", "vehicle", T)}));
    RTF_ASSERT_EQUAL(kept.size(), (size_t)1);
    // A day after it was last seen, the anchor has lapsed: the car alerts again.
    now = pass_alert_now(anchors, "cats", {car(5, 1, T0 + H + 80000 + 25 * H)}, nullptr);
    RTF_ASSERT_EQUAL(now.size(), (size_t)1);
}

// A van waiting with its engine on, a person at the door: still across a cut (the motion went on past
// MAX_SESSION_MS), so the cut session's first and last frames both show them. Nothing is learnt at a cut, nor from
// the frame the next session starts at; the chain is learnt once, from its first frame to its final last frame.
void test_r_tier_outputs::test_pass_learns_once_per_chain()
{
    const int64_t M = 300000;
    auto van = [](int64_t ts) { return _pd("truck", 400, 220, 120, 80, ts); };
    auto person = [](int64_t ts) { return _pd("person", 100, 120, 40, 110, ts); };
    r_early_alerts anchors;
    auto chain_session = [](int64_t start, bool cut, bool continues, const vector<r_detection>& chain_first,
                            const vector<r_detection>& first, const vector<r_detection>& last) {
        auto s = _ps(start, first, first, last, {});
        s.end_ms = start + 300000;
        s.cut = cut;
        s.continues = continues;
        s.chain_first_frame = chain_first;
        return s;
    };

    // Twice, a chain that starts empty: the van and the person arrive and stand through two cuts, then leave.
    for (int64_t day = 0; day < 2; ++day)
    {
        const int64_t t = T0 + day * 3 * 60 * 60 * 1000;
        vector<string> notes;
        RTF_ASSERT(!pass_learn(anchors, chain_session(t, true, false, {}, {}, {van(t + M), person(t + M)}), &notes));
        RTF_ASSERT(notes.empty());
        RTF_ASSERT(!pass_learn(anchors, chain_session(t + M, true, true, {}, {van(t + M), person(t + M)}, {van(t + 2 * M), person(t + 2 * M)})));
        // The chain ends: its first frame had neither, so nothing.
        RTF_ASSERT(!pass_learn(anchors, chain_session(t + 2 * M, false, true, {}, {van(t + 2 * M), person(t + 2 * M)}, {van(t + 3 * M), person(t + 3 * M)})));
        RTF_ASSERT_EQUAL(anchors.anchor_count("cats", t + 3 * M), (size_t)0);
    }
    // So a van arriving at that spot later alerts at once.
    const int64_t later = T0 + 7 * 60 * 60 * 1000;
    RTF_ASSERT_EQUAL(pass_alert_now(anchors, "cats", {van(later)}, nullptr).size(), (size_t)1);

    // A car parked before the motion began and still there at the chain's end: learnt at the end, from the chain's
    // first frame, even though the final session's own first frame (at the cut) doesn't show it.
    auto car = [](int64_t ts) { return _pd("car", 300, 200, 20, 12, ts); };
    for (int64_t n = 0; n < 2; ++n)
    {
        const int64_t t = later + (n + 1) * 60 * 60 * 1000;
        RTF_ASSERT(!pass_learn(anchors, chain_session(t, true, false, {car(t)}, {car(t)}, {car(t + M)})));
        RTF_ASSERT(pass_learn(anchors, chain_session(t + M, false, true, {car(t)}, {}, {car(t + 2 * M)})));
    }
    const int64_t after = later + 4 * 60 * 60 * 1000;
    RTF_ASSERT_EQUAL(anchors.anchor_count("cats", after), (size_t)1);
    RTF_ASSERT(pass_alert_now(anchors, "cats", {car(after)}, nullptr).empty());
}

// A pickup parked in the drive, its anchor strong. While a person stands at its door, YOLO boxes only its cab (as a
// car: IoU 0.12-0.16 with the pickup's anchor), which went out as a car alert in every such session.
// Each case runs through the planner, so the lists are the ones it hands on: its finds and kept detections leave out
// what was already there (the pickup, in the pre-roll), and only the whole frames (the look's, session.seen) show it.
namespace
{
struct pass_run
{
    vector<r_detection> alerted;            // what pass_alert_now sent, from each look's finds
    vector<r_detection> held_notes_dummy;
    vector<string> notes;
    vector<r_detection> kept;               // pass_record of the session
    r_detection_session session;            // the session itself, to learn from
    bool finished {false};
};

// Motion from t to t + 20 s on camera "cats"; scene(look kind, frame ts) is what YOLO sees in each frame.
pass_run run_pass(const r_early_alerts& anchors, int64_t t, const function<vector<r_detection>(r_look_kind, int64_t)>& scene)
{
    pass_run out;
    r_detection_planner p;
    p.motion("cats", "", true, t);
    for (int64_t now = t; now <= t + 120000; now += 100)
    {
        if (now == t + 20000)
            p.motion("cats", "", false, now);
        while (true)
        {
            auto l = p.next_look(now);
            if (l.is_null())
                break;
            const int64_t frame_ts = l.value().ts ? l.value().ts : now;
            auto dets = scene(l.value().kind, frame_ts);
            for (auto& d : dets)
            {
                d.camera_id = "cats";
                d.ts = frame_ts;
            }
            auto found = p.look_done(l.value(), true, frame_ts, dets, now);
            if (!found.empty())
            {
                auto sent = pass_alert_now(anchors, "cats", found, &out.notes, &dets);
                out.alerted.insert(out.alerted.end(), sent.begin(), sent.end());
            }
        }
        for (auto& s : p.finished(now))
        {
            out.kept = pass_record(anchors, s);
            out.session = s;
            out.finished = true;
        }
    }
    return out;
}
}

void test_r_tier_outputs::test_pass_part_of_parked_vehicle()
{
    const int64_t T = T0 + 60 * 60 * 1000;
    auto pickup = [](int64_t ts, const string& cls = "car") { return _pd(cls, 200, 200, 300, 150, ts); };
    auto cab = [](int64_t ts, float dx = 0) { return _pd("car", 380 + dx, 210, 110, 110, ts); };  // inside the pickup's box
    auto person = [](int64_t ts) { return _pd("person", 470, 220, 50, 140, ts); };
    auto count = [](const vector<r_detection>& v, const string& cls) { return (size_t)count_if(v.begin(), v.end(), [&](const r_detection& d) { return d.class_name == cls; }); };
    r_early_alerts anchors;
    RTF_ASSERT(pass_learn(anchors, _ps(T0, {}, {pickup(T0)}, {pickup(T0 + 80000)}, {})));
    RTF_ASSERT(anchors.anchor_count("cats", T) == 1);
    RTF_ASSERT(box_iou({200, 200, 500, 350}, {380, 210, 490, 320}) < 0.3f);

    // In the middle of the motion (not its first or last frame, which the planner compares for things sitting still).
    auto middle = [T](int64_t ts) { return ts >= T + 3000 && ts <= T + 15000; };

    // The person at the door: the pickup whole in the pre-roll and at the start and end; while the person is there,
    // only its cab. Judged frame by frame: the pickup whole in other frames doesn't make the cab new.
    auto at_door = run_pass(anchors, T, [&](r_look_kind k, int64_t ts) {
        return (k != look_pre_roll && middle(ts)) ? vector<r_detection>{cab(ts), person(ts)} : vector<r_detection>{pickup(ts)};
    });
    RTF_ASSERT(at_door.finished);
    RTF_ASSERT_EQUAL(count(at_door.alerted, "person"), (size_t)1);
    RTF_ASSERT_EQUAL(count(at_door.alerted, "car"), (size_t)0);
    RTF_ASSERT(any_of(at_door.notes.begin(), at_door.notes.end(), [](const string& n) { return n.find(": held, part of a parked vehicle (inside its anchor, IoU ") != string::npos; }));
    RTF_ASSERT_EQUAL(count(at_door.kept, "car"), (size_t)0);
    RTF_ASSERT(count(at_door.kept, "person") > 0);

    // A car pulling up in front of the pickup: the pickup is in the pre-roll and every frame (so in neither the
    // planner's finds nor its kept detections), the car only in the middle. The car is sent and kept.
    auto arrival = run_pass(anchors, T, [&](r_look_kind k, int64_t ts) {
        if (k != look_pre_roll && middle(ts))
            return vector<r_detection>{pickup(ts), cab(ts)};
        return vector<r_detection>{pickup(ts)};
    });
    RTF_ASSERT(arrival.finished);
    RTF_ASSERT_EQUAL(count(arrival.alerted, "car"), (size_t)1);
    RTF_ASSERT(arrival.alerted[0].x1 == 380);
    RTF_ASSERT(count(arrival.kept, "car") > 0);
    RTF_ASSERT(all_of(arrival.kept.begin(), arrival.kept.end(), [](const r_detection& d) { return d.x1 == 380; }));

    // The pickup gone before the motion (not in the pre-roll or the first frame): a car in its spot is sent and kept.
    auto gone = run_pass(anchors, T, [&](r_look_kind k, int64_t ts) {
        return (k != look_pre_roll && middle(ts)) ? vector<r_detection>{cab(ts), person(ts)} : vector<r_detection>{};
    });
    RTF_ASSERT(count(gone.kept, "car") > 0);

    // Without the whole frame, no judgement: the finds alone never hold a part.
    RTF_ASSERT_EQUAL(pass_alert_now(anchors, "cats", {cab(T)}, nullptr).size(), (size_t)1);
    auto frame = [](vector<r_detection> v) { return v; };
    auto alone = frame({cab(T)});
    // Mostly outside the anchor: not part of it.
    auto outside = frame({cab(T, 60)});
    RTF_ASSERT_EQUAL(pass_alert_now(anchors, "cats", outside, nullptr, &outside).size(), (size_t)1);
    RTF_ASSERT(pass_alert_now(anchors, "cats", alone, nullptr, &alone).empty());
    // Not a vehicle: a person inside the pickup's box is never held by it.
    auto inside_person = frame({_pd("person", 400, 215, 40, 120, T)});
    RTF_ASSERT_EQUAL(pass_alert_now(anchors, "cats", inside_person, nullptr, &inside_person).size(), (size_t)1);
    // Bigger than the anchor, and mostly outside it: not part of it.
    auto big = frame({_pd("truck", 150, 150, 400, 250, T)});
    RTF_ASSERT_EQUAL(pass_alert_now(anchors, "cats", big, nullptr, &big).size(), (size_t)1);
    // Vehicle classes match each other: YOLO's "truck" for the cab is part of the pickup's "car" anchor.
    auto truck_cab = frame({_pd("truck", 380, 210, 110, 110, T)});
    RTF_ASSERT(pass_alert_now(anchors, "cats", truck_cab, nullptr, &truck_cab).empty());
    // Another camera has no anchors.
    RTF_ASSERT_EQUAL(pass_alert_now(anchors, "porch", alone, nullptr, &alone).size(), (size_t)1);

    // From a real clip: the pickup's anchor [0,246 157,500]; YOLO's cab boxes reach above it (63-65% inside by area)
    // but lie within it across and overlap it for more than half their height.
    {
        r_early_alerts real;
        auto truck = [](int64_t ts) { return _pd("car", 0, 246, 157, 254, ts); };
        RTF_ASSERT(pass_learn(real, _ps(T0, {}, {truck(T0)}, {truck(T0 + 80000)}, {})));
        const r_box anchor {0, 246, 157, 500};
        for (auto b : {r_box{29, 207, 127, 313}, r_box{16, 206, 127, 313}, r_box{24, 212, 121, 310}})
        {
            RTF_ASSERT(mostly_inside(b, anchor));
            const float inside = (b.x2 - b.x1) * (b.y2 - 246) / ((b.x2 - b.x1) * (b.y2 - b.y1));
            RTF_ASSERT(inside > 0.6f && inside < 0.66f);
            const int64_t F = T + 4000;  // the cab's frame
            auto part = _pd("car", b.x1, b.y1, b.x2 - b.x1, b.y2 - b.y1, F);
            auto at_door = frame({part, _pd("person", 140, 220, 60, 200, F)});
            auto sent = pass_alert_now(real, "cats", at_door, nullptr, &at_door);
            RTF_ASSERT(sent.size() == 1 && sent[0].class_name == "person");
            // The whole truck boxed in the same look as well (as on the real clip): still an upper part of it, held.
            auto with_truck = frame({part, truck(F)});
            vector<string> notes;
            RTF_ASSERT(pass_alert_now(real, "cats", {part}, &notes, &with_truck).empty());
            RTF_ASSERT(notes.size() == 1 && notes[0].find(": held, part of a parked vehicle (upper part, whole vehicle in frame, IoU ") != string::npos);
            // And the record leaves it out, the truck in its frame or not (the truck was there before), and says why.
            auto s = _ps(T, {truck(T - 3000)}, {truck(T)}, {truck(T + 80000)}, {part});
            s.seen = {part, truck(T + 80000), truck(T)};
            vector<string> rec;
            RTF_ASSERT(pass_record(real, s, &rec).empty());
            RTF_ASSERT(rec.size() == 2 && rec[0] == "car: 0 kept, 1 left out as parked");
            RTF_ASSERT(rec[1].find(box_text(b) + " at 90%: left out, part of a parked vehicle (inside its anchor, IoU ") == 4);
            s.seen.push_back(truck(F));
            rec.clear();
            RTF_ASSERT(pass_record(real, s, &rec).empty());
            RTF_ASSERT(rec.size() == 2 && rec[1].find(": left out, part of a parked vehicle (upper part, whole vehicle in frame, IoU ") != string::npos);
        }
        // A car pulling up in front of the truck, with the truck in every look: lower in the frame, about its size. Sent
        // and kept. The cab with the truck in every look: held and left out. Both through the planner.
        // (IoU 0.43 with the anchor: under ANCHOR_MATCH_IOU, so only the part rule decides it; mostly inside across.)
        auto in_front = [](int64_t ts) { return _pd("car", 30, 330, 120, 230, ts); };
        auto pulled_up = run_pass(real, T, [&](r_look_kind k, int64_t ts) {
            if (k != look_pre_roll && ts >= T + 3000 && ts <= T + 15000)
                return vector<r_detection>{truck(ts), in_front(ts)};
            return vector<r_detection>{truck(ts)};
        });
        RTF_ASSERT(pulled_up.finished);
        RTF_ASSERT(box_iou({30, 330, 150, 560}, anchor) < 0.5f);
        // It sticks out below the truck, so it's never part of it: not even in a look where it hides the truck and
        // YOLO boxes only the car.
        RTF_ASSERT(!mostly_inside({30, 330, 150, 560}, anchor));
        // At the bottom edge (63% inside by area, so only the across rule decides): ending at the truck's bottom is
        // part of it, 5 px below it is not.
        RTF_ASSERT(mostly_inside({29, 95, 127, 500}, anchor));
        RTF_ASSERT(!mostly_inside({29, 100, 127, 505}, anchor));
        auto hides_it = run_pass(real, T, [&](r_look_kind k, int64_t ts) {
            if (k != look_pre_roll && ts >= T + 3000 && ts <= T + 15000)
                return vector<r_detection>{in_front(ts)};
            return vector<r_detection>{truck(ts)};
        });
        RTF_ASSERT(hides_it.finished);
        RTF_ASSERT(hides_it.alerted.size() == 1 && hides_it.alerted[0].y1 == 330);
        RTF_ASSERT(!hides_it.kept.empty() && all_of(hides_it.kept.begin(), hides_it.kept.end(), [](const r_detection& d) { return d.y1 == 330; }));
        RTF_ASSERT(pulled_up.alerted.size() == 1 && pulled_up.alerted[0].y1 == 330);
        RTF_ASSERT(!pulled_up.kept.empty() && all_of(pulled_up.kept.begin(), pulled_up.kept.end(), [](const r_detection& d) { return d.y1 == 330; }));
        auto cab_too = run_pass(real, T, [&](r_look_kind k, int64_t ts) {
            if (k != look_pre_roll && ts >= T + 3000 && ts <= T + 15000)
                return vector<r_detection>{truck(ts), _pd("car", 29, 207, 98, 106, ts), _pd("person", 140, 220, 60, 200, ts)};
            return vector<r_detection>{truck(ts)};
        });
        RTF_ASSERT(cab_too.finished);
        RTF_ASSERT(cab_too.alerted.size() == 1 && cab_too.alerted[0].class_name == "person");
        RTF_ASSERT(none_of(cab_too.kept.begin(), cab_too.kept.end(), [](const r_detection& d) { return d.class_name == "car"; }));
        RTF_ASSERT(any_of(cab_too.kept.begin(), cab_too.kept.end(), [](const r_detection& d) { return d.class_name == "person"; }));

        // The upper half's line (373 here) and the area cap (19939 here): either side of each.
        RTF_ASSERT(upper_part_of({29, 207, 127, 373}, anchor));
        RTF_ASSERT(!upper_part_of({29, 207, 127, 374}, anchor));
        RTF_ASSERT(upper_part_of({20, 207, 140, 373}, anchor));    // 120 x 166 = 19920
        RTF_ASSERT(!upper_part_of({20, 207, 141, 373}, anchor));   // 121 x 166 = 20086
        // So with the truck in its look, a box just below the line is new (sent), just above it held.
        auto below = frame({_pd("car", 29, 207, 98, 167, T), truck(T)});
        RTF_ASSERT_EQUAL(pass_alert_now(real, "cats", {below[0]}, nullptr, &below).size(), (size_t)1);
        auto above = frame({_pd("car", 29, 207, 98, 166, T), truck(T)});
        RTF_ASSERT(pass_alert_now(real, "cats", {above[0]}, nullptr, &above).empty());

        // Not within it across (a car off to the side, overlapping), or under half its height in it: not part of it.
        RTF_ASSERT(!mostly_inside({120, 207, 220, 313}, anchor));
        RTF_ASSERT(!mostly_inside({45, 207, 170, 313}, anchor));  // 89.6% across: just under
        RTF_ASSERT(!mostly_inside({29, 150, 127, 290}, anchor));
        RTF_ASSERT(mostly_inside({29, 196, 127, 300}, anchor));   // just over half
    }

    // Only a strong anchor: a weak one (two jittering sightings) never takes a part as its vehicle.
    r_early_alerts weak;
    auto distant = [](float dx, int64_t ts) { return _pd("car", 300 + dx, 200, 40, 24, ts); };
    RTF_ASSERT(pass_learn(weak, _ps(T0, {}, {distant(0, T0)}, {distant(7, T0 + 80000)}, {})));
    RTF_ASSERT(pass_learn(weak, _ps(T0 + 1000, {}, {distant(-3, T0 + 1000)}, {distant(4, T0 + 81000)}, {})));
    RTF_ASSERT(weak.anchor_count("cats", T) == 1);
    auto small_car = frame({_pd("car", 310, 205, 15, 12, T)});
    RTF_ASSERT_EQUAL(pass_alert_now(weak, "cats", small_car, nullptr, &small_car).size(), (size_t)1);
}

// From a real camera on tier 3: a truck parked across a road behind a cat feeder. YOLO misses it in the pre-roll and
// in the first and last frames, and finds it only while the cat stands in front of it, its box cut short by the cat.
// It was never learnt, and every visit of the cat wrote a truck into the record (six vehicle alerts in an evening).
void test_r_tier_outputs::test_pass_truck_behind_a_cat()
{
    const int64_t H = 60 * 60 * 1000;
    auto cat = [](int64_t ts) { return _pd("cat", 84, 152, 407, 336, ts); };
    auto narrow = [](int64_t ts) { return _pd("truck", 63, 318, 88, 90, ts, 0.71f); };    // the cat over its right half
    auto mid = [](int64_t ts) { return _pd("truck", 65, 319, 112, 91, ts, 0.75f); };
    auto wide = [](int64_t ts) { return _pd("truck", 65, 314, 192, 98, ts, 0.73f); };     // nothing in front of it
    auto count = [](const vector<r_detection>& v, const string& cls) { return (size_t)count_if(v.begin(), v.end(), [&](const r_detection& d) { return d.class_name == cls; }); };
    auto has_note = [](const vector<string>& notes, const string& text) { return any_of(notes.begin(), notes.end(), [&](const string& n) { return n.find(text) != string::npos; }); };
    // The cat's visit: nothing before the motion or in its first seconds, then the cat with the truck behind it,
    // gone again before the motion's last frame. The pass looks 2, 6 and 18 s in, then at the end.
    auto visit = [&](const function<r_detection(int64_t)>& truck, int64_t t) {
        return [&, t](r_look_kind k, int64_t ts) {
            if (k == look_pre_roll || ts < t + 3000 || ts > t + 19000)
                return vector<r_detection>{};
            return vector<r_detection>{cat(ts), truck(ts)};
        };
    };

    r_early_alerts anchors;

    // The first visit: nothing is known of the truck. Its alert is held (the motion is the cat's) and the cat's goes.
    // The record still has the truck: only a learnt parked vehicle is left out of it.
    auto first = run_pass(anchors, T0, visit(narrow, T0));
    RTF_ASSERT(first.finished);
    RTF_ASSERT_EQUAL(count(first.alerted, "truck"), (size_t)0);
    RTF_ASSERT(count(first.alerted, "cat") > 0);
    RTF_ASSERT(has_note(first.notes, "truck [63,318 151,408] 88x90 at 71%: held, behind something larger that moves"));
    RTF_ASSERT(count(first.kept, "truck") > 0);
    // Its looks are learnt from: one sighting.
    vector<string> notes;
    RTF_ASSERT(pass_learn(anchors, first.session, &notes));
    RTF_ASSERT(has_note(notes, "truck [63,318 151,408] 88x90: in one place through the event's looks: new anchor: 1 sighting, weak, not active"));
    RTF_ASSERT_EQUAL(anchors.anchor_count("cats", T0 + H), (size_t)0);

    // The second, with more of the truck showing: the same anchor, active from here.
    auto second = run_pass(anchors, T0 + H, visit(mid, T0 + H));
    RTF_ASSERT(count(second.kept, "truck") > 0);
    notes.clear();
    RTF_ASSERT(pass_learn(anchors, second.session, &notes));
    RTF_ASSERT(has_note(notes, "anchor seen again (IoU 0.73): 2 sightings, weak, active"));
    RTF_ASSERT_EQUAL(anchors.anchor_count("cats", T0 + 2 * H), (size_t)1);

    // From then on a visit is the cat's alone, however much of the truck shows, and the record says why.
    for (const auto& truck : {function<r_detection(int64_t)>(narrow), function<r_detection(int64_t)>(mid), function<r_detection(int64_t)>(wide)})
    {
        const int64_t t = T0 + H + 30 * 60 * 1000;
        auto later = run_pass(anchors, t, visit(truck, t));
        RTF_ASSERT(later.finished);
        RTF_ASSERT_EQUAL(count(later.alerted, "truck"), (size_t)0);
        RTF_ASSERT_EQUAL(count(later.kept, "truck"), (size_t)0);
        RTF_ASSERT(count(later.kept, "cat") > 0);
        vector<string> rec;
        pass_record(anchors, later.session, &rec);
        RTF_ASSERT(has_note(rec, "truck: 0 kept, "));
        RTF_ASSERT(has_note(rec, "), in place all event"));
    }

    // The truck found in the first frame with nothing in front of it (as at 01:23 on the real camera): on its
    // anchor though its box is twice as wide as the one learnt. Held, and left out.
    {
        const int64_t t = T0 + H + 40 * 60 * 1000;
        auto there = run_pass(anchors, t, [&](r_look_kind k, int64_t ts) {
            return k == look_pre_roll ? vector<r_detection>{} : vector<r_detection>{wide(ts)};
        });
        RTF_ASSERT_EQUAL(count(there.alerted, "truck"), (size_t)0);
        RTF_ASSERT_EQUAL(count(there.kept, "truck"), (size_t)0);
    }

    // A truck that pulls into the spot is seen short of it first: sent at once and kept in the record.
    {
        const int64_t t = T0 + H + 50 * 60 * 1000;
        auto arrives = run_pass(anchors, t, [&](r_look_kind k, int64_t ts) {
            if (k == look_pre_roll)
                return vector<r_detection>{};
            return vector<r_detection>{ts < t + 4000 ? _pd("truck", 0, 319, 100, 91, ts) : mid(ts)};
        });
        RTF_ASSERT(count(arrives.alerted, "truck") > 0);
        RTF_ASSERT(count(arrives.kept, "truck") > 0);
    }

    // Three hours after it was last seen sitting there, a truck in the spot that the first frame missed is kept:
    // it may have left and come back.
    {
        const int64_t t = T0 + 4 * H + 30 * 60 * 1000;
        auto much_later = run_pass(anchors, t, visit(mid, t));
        RTF_ASSERT_EQUAL(count(much_later.alerted, "truck"), (size_t)0);   // still on its anchor: nothing early
        RTF_ASSERT(count(much_later.kept, "truck") > 0);
    }

    // Looks are learnt from only for a whole motion: a session that carried on from a cut has the last part alone,
    // and a van that pulled up in an earlier part would look as if it had always sat there.
    {
        r_early_alerts fresh;
        auto part = first.session;
        part.continues = true;
        part.chain_first_frame.clear();
        RTF_ASSERT(!pass_learn(fresh, part));
        part.continues = false;
        RTF_ASSERT(pass_learn(fresh, part));
    }

    // A camera's own report (no box) in the looks is nothing to learn from.
    {
        r_early_alerts fresh;
        r_detection_session s = _ps(T0, {}, {}, {}, {});
        s.seen = {camera_report("cats", "vehicle", T0 + 1000), camera_report("cats", "vehicle", T0 + 9000)};
        RTF_ASSERT(!pass_learn(fresh, s));
    }
}

// From a real camera on tier 3: an SUV driving past a car parked across the street, boxed [395,178 481,211] over the
// parked car's anchor [381,188 490,227]. Its alert was held as "part of a parked vehicle (inside its anchor, IoU
// 0.41)" until the session's end. It is about the parked car's size, so it is another vehicle.
void test_r_tier_outputs::test_pass_passing_vehicle_over_a_parked_one()
{
    const int64_t T = T0 + 60 * 60 * 1000;
    auto parked = [](int64_t ts) { return _pd("car", 381, 188, 109, 39, ts); };
    auto suv = [](int64_t ts) { return _pd("car", 395, 178, 86, 33, ts, 0.85f); };
    r_early_alerts anchors;
    RTF_ASSERT(pass_learn(anchors, _ps(T0, {}, {parked(T0)}, {parked(T0 + 80000)}, {})));
    RTF_ASSERT_EQUAL(anchors.anchor_count("cats", T), (size_t)1);

    // The look that found the SUV missed the parked car behind it.
    vector<r_detection> frame = {suv(T)};
    vector<string> notes;
    auto sent = pass_alert_now(anchors, "cats", frame, &notes, &frame);
    RTF_ASSERT_EQUAL(sent.size(), (size_t)1);
    RTF_ASSERT(notes.size() == 1 && notes[0].find("car [395,178 481,211] 86x33 at 85%: sent, nearest car anchor [381,188 490,227] 109x39: IoU 0.") == 0);

    // And the record keeps it, though the parked car was there before the motion.
    auto s = _ps(T, {parked(T - 3000)}, {parked(T)}, {parked(T + 80000)}, {suv(T + 2000)});
    s.seen = {parked(T), suv(T + 2000), parked(T + 80000)};
    RTF_ASSERT_EQUAL(pass_record(anchors, s).size(), (size_t)1);

    // The parked car itself is still held and left out, and so is a small part of it (a third of its size).
    vector<r_detection> own = {parked(T)};
    RTF_ASSERT(pass_alert_now(anchors, "cats", own, nullptr, &own).empty());
    vector<r_detection> part = {_pd("car", 400, 190, 60, 24, T)};
    notes.clear();
    RTF_ASSERT(pass_alert_now(anchors, "cats", part, &notes, &part).empty());
    RTF_ASSERT(notes.size() == 1 && notes[0].find(": held, part of a parked vehicle (inside its anchor, IoU ") != string::npos);
}

void test_r_tier_outputs::test_a_sessions_finds_are_all_kept_for_its_end()
{
    // A bird goes out at once, then a person: both are on the bus, so neither goes out again at the session's end.
    r_pass_sent sent;
    const int64_t T = 1000;
    sent.add("cats", {_pd("bird", 10, 10, 30, 30, T)});
    sent.add("cats", {_pd("person", 300, 100, 80, 200, T + 40000)});
    sent.add("door", {_pd("car", 50, 50, 100, 60, T)});
    auto cats = sent.take("cats");
    RTF_ASSERT_EQUAL(cats.size(), (size_t)2);
    RTF_ASSERT(cats[0].class_name == "bird");
    RTF_ASSERT(cats[1].class_name == "person");
    // Given once; another camera's are its own.
    RTF_ASSERT(sent.take("cats").empty());
    RTF_ASSERT_EQUAL(sent.take("door").size(), (size_t)1);
    RTF_ASSERT(sent.take("nobody").empty());
}
