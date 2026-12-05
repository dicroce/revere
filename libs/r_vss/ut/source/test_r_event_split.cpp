#include "test_r_event_split.h"
#include "r_vss/r_event_split.h"
#include <string>
#include <vector>

using namespace r_vss;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_event_split);

static const int64_t T0 = 1764898588900LL;
static int64_t at(double s) { return T0 + (int64_t)(s * 1000); }

static vector<string> classes(const vector<r_split_detection>& dets, const r_event_part& part)
{
    vector<string> out;
    for(auto i : part.detections)
        out.push_back(dets[i].class_name);
    return out;
}

// Motion for the whole five minutes: one person passing, then nothing seen for 85 s, then a raccoon (seen as a cat
// and as a bear) until near the end.
void test_r_event_split::test_a_person_then_an_animal_well_after_are_two_events()
{
    vector<r_split_detection> dets;
    dets.push_back({at(0.9), "person"});
    for(double s = 85.6; s <= 273.1; s += 12.5)
        dets.push_back({at(s), "cat"});
    for(double s = 94.1; s <= 293.1; s += 33.0)
        dets.push_back({at(s), "bear"});

    auto parts = split_event(at(0), at(300.9), dets);
    RTF_ASSERT(parts.size() == 2);

    // The person: from the motion's start (the person was seen within a second of it) to 5 s after.
    RTF_ASSERT(parts[0].start_ms == at(0));
    RTF_ASSERT(parts[0].end_ms == at(0.9) + EVENT_ROLL_MS);
    RTF_ASSERT(classes(dets, parts[0]) == vector<string>({"person"}));

    // The animal: from 5 s before it was first seen to the motion's end (last seen less than 30 s before it).
    RTF_ASSERT(parts[1].start_ms == at(85.6) - EVENT_ROLL_MS);
    RTF_ASSERT(parts[1].end_ms == at(300.9));
    RTF_ASSERT(parts[1].detections.size() == dets.size() - 1);
    for(auto& c : classes(dets, parts[1]))
        RTF_ASSERT(c == "cat" || c == "bear");
}

// The detection pass looks every 12 s once something is found: one animal, in view the whole time, stays one event.
void test_r_event_split::test_one_animal_seen_every_ten_to_twelve_seconds_is_one_event()
{
    vector<r_split_detection> dets;
    double s = 2;
    for(int i = 0; s < 290; ++i, s += (i % 2) ? 10 : 12)
        dets.push_back({at(s), "cat"});

    auto parts = split_event(at(0), at(300), dets);
    RTF_ASSERT(parts.size() == 1);
    RTF_ASSERT(parts[0].start_ms == at(0));
    RTF_ASSERT(parts[0].end_ms == at(300));
    RTF_ASSERT(parts[0].detections.size() == dets.size());

    // Even with a sighting missed: 22 s between two.
    dets.erase(dets.begin() + 5);
    RTF_ASSERT(split_event(at(0), at(300), dets).size() == 1);
}

// A person walking a dog: both in the same frames, and the dog alone for a moment. One event, with both.
void test_r_event_split::test_a_person_and_a_dog_together_are_one_event()
{
    vector<r_split_detection> dets;
    for(double s = 3; s <= 40; s += 4)
    {
        dets.push_back({at(s), "person"});
        dets.push_back({at(s), "dog"});
    }
    dets.push_back({at(55), "dog"});

    auto parts = split_event(at(0), at(60), dets);
    RTF_ASSERT(parts.size() == 1);
    RTF_ASSERT(parts[0].start_ms == at(0));
    RTF_ASSERT(parts[0].end_ms == at(60));
    RTF_ASSERT(parts[0].detections.size() == dets.size());
}

void test_r_event_split::test_a_short_quiet_stretch_at_either_end_is_kept()
{
    // 30 s of motion before the first sighting and after the last: kept. 31 s: trimmed to 5 s.
    vector<r_split_detection> dets = {{at(30), "person"}, {at(40), "person"}};
    auto kept = split_event(at(0), at(70), dets);
    RTF_ASSERT(kept.size() == 1);
    RTF_ASSERT(kept[0].start_ms == at(0) && kept[0].end_ms == at(70));

    auto trimmed = split_event(at(-1), at(71), dets);
    RTF_ASSERT(trimmed.size() == 1);
    RTF_ASSERT(trimmed[0].start_ms == at(25) && trimmed[0].end_ms == at(45));

    // A gap of exactly 30 s between two sightings is still one appearance; 1 ms more is two.
    RTF_ASSERT(split_event(at(0), at(100), {{at(10), "car"}, {at(40), "car"}}).size() == 1);
    RTF_ASSERT(split_event(at(0), at(100), {{at(10), "car"}, {at(40) + 1, "car"}}).size() == 2);
}

void test_r_event_split::test_bounds_stay_inside_the_motion()
{
    // Sightings at the motion's very edges, and one before its start (a look at a stored frame): never outside it,
    // and never an event that ends before it starts.
    vector<r_split_detection> dets = {{at(-2), "person"}, {at(100), "dog"}, {at(125), "dog"}, {at(141), "dog"}};
    auto parts = split_event(at(0), at(141), dets);
    RTF_ASSERT(parts.size() == 2);
    for(auto& p : parts)
    {
        RTF_ASSERT(p.start_ms >= at(0) && p.end_ms <= at(141));
        RTF_ASSERT(p.start_ms <= p.end_ms);
    }
    RTF_ASSERT(parts[0].end_ms <= parts[1].start_ms);
    RTF_ASSERT(parts[1].start_ms == at(95));
}

void test_r_event_split::test_other_classes_go_with_the_nearest_event()
{
    vector<r_split_detection> dets = {{at(10), "person"}, {at(12), "chair"}, {at(100), "cat"}, {at(70), "bowl"}, {at(200), "bowl"}};
    auto parts = split_event(at(0), at(200), dets);
    RTF_ASSERT(parts.size() == 2);
    // The chair, inside the person's event (0 to 15 s), is the person's. The bowl at 70 s is 25 s from the cat's
    // event (95 to 105 s) and 55 s from the person's; the one at 200 s is after both and nearest the cat's. None is
    // lost, and each event keeps them in the order given.
    RTF_ASSERT(classes(dets, parts[0]) == vector<string>({"person", "chair"}));
    RTF_ASSERT(classes(dets, parts[1]) == vector<string>({"cat", "bowl", "bowl"}));
    RTF_ASSERT(parts[1].detections == vector<size_t>({2, 3, 4}));
}

void test_r_event_split::test_no_reported_class_is_one_event_as_before()
{
    vector<r_split_detection> dets = {{at(10), "chair"}, {at(200), "bowl"}};
    auto parts = split_event(at(0), at(300), dets);
    RTF_ASSERT(parts.size() == 1);
    RTF_ASSERT(parts[0].start_ms == at(0) && parts[0].end_ms == at(300));
    RTF_ASSERT(parts[0].detections == vector<size_t>({0, 1}));
    RTF_ASSERT(split_event(at(0), at(5), {}).size() == 1);
}

void test_r_event_split::test_a_detection_midway_goes_with_the_earlier_event()
{
    // Events 0-15 s and 95-105 s: a bowl at 55 s is 40 s from each, and goes with the earlier one.
    vector<r_split_detection> dets = {{at(10), "person"}, {at(100), "cat"}, {at(55), "bowl"}};
    auto parts = split_event(at(0), at(200), dets);
    RTF_ASSERT(parts.size() == 2);
    RTF_ASSERT(parts[0].end_ms == at(15) && parts[1].start_ms == at(95));
    RTF_ASSERT(classes(dets, parts[0]) == vector<string>({"person", "bowl"}));
    RTF_ASSERT(classes(dets, parts[1]) == vector<string>({"cat"}));
}

// A piece of motion that isn't cut: a person, then an animal 85 s later. The person's event keeps the piece's chain,
// the animal's starts its own, so readers that join a chain's records don't make them one run again.
void test_r_event_split::test_chains_without_a_cut()
{
    vector<r_split_detection> dets = {{at(1), "person"}, {at(86), "cat"}, {at(110), "cat"}};
    auto parts = split_event(at(0), at(150), dets);
    RTF_ASSERT(parts.size() == 2);
    bool carried = true;
    auto chains = chain_parts({at(0), 0}, at(0), at(150), parts, &carried);
    RTF_ASSERT(chains.size() == 2);
    RTF_ASSERT(chains[0].start_ms == at(0) && chains[0].index == 0);
    RTF_ASSERT(chains[1].start_ms == at(81) && chains[1].index == 0);
    RTF_ASSERT(chains[1].start_ms != chains[0].start_ms);
    // The animal's event was trimmed to 5 s after its last sighting: nothing runs on.
    RTF_ASSERT(!carried);
}

// The third piece of a long motion (chain started at -600 s, this piece index 2): what was seen at its start carries
// the chain on; an appearance later in the piece starts its own. And a piece whose first event starts after its start
// (nothing seen near the cut) starts a chain for that event too.
void test_r_event_split::test_chains_in_a_continued_piece()
{
    const r_event_chain piece = {at(-600), 2};
    vector<r_split_detection> dets = {{at(2), "car"}, {at(20), "car"}, {at(120), "person"}};
    auto parts = split_event(at(0), at(300), dets);
    RTF_ASSERT(parts.size() == 2);
    bool carried = true;
    auto chains = chain_parts(piece, at(0), at(300), parts, &carried);
    RTF_ASSERT(chains[0].start_ms == at(-600) && chains[0].index == 2);
    RTF_ASSERT(chains[1].start_ms == at(115) && chains[1].index == 0);
    RTF_ASSERT(!carried);

    auto late = split_event(at(0), at(300), {{at(60), "person"}});
    RTF_ASSERT(late.size() == 1 && late[0].start_ms == at(55));
    auto late_chains = chain_parts(piece, at(0), at(300), late, &carried);
    RTF_ASSERT(late_chains[0].start_ms == at(55) && late_chains[0].index == 0);
}

// The last event runs to the cut: the motion's next piece carries its chain on.
void test_r_event_split::test_chains_with_the_last_event_at_a_cut()
{
    vector<r_split_detection> dets = {{at(1), "person"}, {at(200), "dog"}, {at(290), "dog"}, {at(260), "dog"}, {at(230), "dog"}};
    auto parts = split_event(at(0), at(300), dets);
    RTF_ASSERT(parts.size() == 2);
    RTF_ASSERT(parts[1].end_ms == at(300));
    bool carried = false;
    auto chains = chain_parts({at(0), 0}, at(0), at(300), parts, &carried);
    RTF_ASSERT(carried);
    RTF_ASSERT(chains.back().start_ms == at(195) && chains.back().index == 0);
    // No parts (nothing to write): nothing runs on.
    RTF_ASSERT(chain_parts({at(0), 0}, at(0), at(300), {}, &carried).empty());
    RTF_ASSERT(!carried);
}
