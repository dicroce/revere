#include "test_r_person_tracker.h"
#include "r_vss/r_person_tracker.h"
#include <vector>

using namespace r_vss;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_person_tracker);

typedef r_person_tracker T;

static const int64_t T0 = 1760000000000LL;
// A person about 170 high, standing with their top-left at (x, y).
static r_box person(float x, float y) { return {x, y, x + 60, y + 170}; }

void test_r_person_tracker::test_one_person_walking_keeps_their_id()
{
    T t;
    t.event_started("c");
    // Walking across, 40 a second: the boxes still overlap from look to look.
    int id = t.update("c", T0, {person(100, 200)})[0];
    for (int i = 1; i < 10; ++i)
        RTF_ASSERT_EQUAL(t.update("c", T0 + i * 1000, {person(100 + 40.0f * i, 200)})[0], id);
    // Faster, 90 a second: no overlap left, but the centre moved under a body height.
    RTF_ASSERT_EQUAL(t.update("c", T0 + 10000, {person(100 + 40.0f * 9 + 90, 200)})[0], id);
    RTF_ASSERT_EQUAL(t.people_seen("c"), (size_t)1);
    RTF_ASSERT_EQUAL(t.in_view("c"), (size_t)1);
}

void test_r_person_tracker::test_two_people_crossing()
{
    T t;
    t.event_started("c");
    auto first = t.update("c", T0, {person(100, 200), person(400, 200)});
    RTF_ASSERT(first[0] != first[1]);
    // They walk towards each other; each keeps their own id, whichever order YOLO lists them in.
    auto next = t.update("c", T0 + 1000, {person(360, 200), person(140, 200)});
    RTF_ASSERT_EQUAL(next[0], first[1]);
    RTF_ASSERT_EQUAL(next[1], first[0]);
    RTF_ASSERT_EQUAL(t.people_seen("c"), (size_t)2);
    RTF_ASSERT_EQUAL(t.most_at_once("c"), (size_t)2);
}

void test_r_person_tracker::test_someone_new_and_someone_gone()
{
    T t;
    t.event_started("c");
    int a = t.update("c", T0, {person(100, 200)})[0];
    // A second person walks in at the far side: new.
    auto two = t.update("c", T0 + 1000, {person(110, 200), person(500, 150)});
    RTF_ASSERT_EQUAL(two[0], a);
    RTF_ASSERT(two[1] != a);
    // The first leaves; the second stays.
    RTF_ASSERT_EQUAL(t.update("c", T0 + 2000, {person(500, 150)})[0], two[1]);
    RTF_ASSERT_EQUAL(t.in_view("c"), (size_t)1);
    // Missed for one look, then back where they were: the same person.
    t.update("c", T0 + 3000, {});
    RTF_ASSERT_EQUAL(t.in_view("c"), (size_t)0);
    RTF_ASSERT_EQUAL(t.update("c", T0 + 4000, {person(505, 150)})[0], two[1]);
    // Gone longer than LOST_AFTER_MS: back, they count again.
    RTF_ASSERT(t.update("c", T0 + 4000 + T::LOST_AFTER_MS + 1000, {person(505, 150)})[0] != two[1]);
    RTF_ASSERT_EQUAL(t.people_seen("c"), (size_t)3);
    RTF_ASSERT_EQUAL(t.most_at_once("c"), (size_t)2);
}

void test_r_person_tracker::test_a_step_too_far_is_someone_else()
{
    T t;
    t.event_started("c");
    int a = t.update("c", T0, {person(0, 200)})[0];
    // More than a body height away a second later: not them.
    RTF_ASSERT(t.update("c", T0 + 1000, {person(300, 200)})[0] != a);
}

void test_r_person_tracker::test_event_start_and_continue()
{
    T t;
    t.event_started("c");
    int a = t.update("c", T0, {person(100, 200)})[0];
    // The same motion, cut at the max event length: the same person, still counted once.
    t.event_started("c", true);
    RTF_ASSERT_EQUAL(t.update("c", T0 + 1000, {person(110, 200)})[0], a);
    RTF_ASSERT_EQUAL(t.people_seen("c"), (size_t)1);
    // A new event starts over; another camera is its own.
    t.event_started("c");
    RTF_ASSERT_EQUAL(t.people_seen("c"), (size_t)0);
    RTF_ASSERT_EQUAL(t.in_view("c"), (size_t)0);
    t.update("d", T0, {person(100, 200), person(400, 200)});
    RTF_ASSERT_EQUAL(t.people_seen("d"), (size_t)2);
    RTF_ASSERT_EQUAL(t.people_seen("c"), (size_t)0);
}

void test_r_person_tracker::test_tracking_holds_through_a_missed_look()
{
    T t;
    t.event_started("c");
    RTF_ASSERT(!t.tracking("c", T0));
    int a = t.update("c", T0, {person(100, 200)})[0];
    RTF_ASSERT(t.tracking("c", T0 + 500));
    // A look that misses them: nobody in view, but they may still be matched, so the looks keep coming.
    t.update("c", T0 + 1000, {});
    RTF_ASSERT_EQUAL(t.in_view("c"), (size_t)0);
    RTF_ASSERT(t.tracking("c", T0 + 2000));
    RTF_ASSERT_EQUAL(t.update("c", T0 + 2000, {person(110, 200)})[0], a);
    // Unseen past LOST_AFTER_MS: no longer tracking, and the camera can go back to slow looks.
    t.update("c", T0 + 3000, {});
    RTF_ASSERT(t.tracking("c", T0 + 2000 + T::LOST_AFTER_MS));
    RTF_ASSERT(!t.tracking("c", T0 + 2000 + T::LOST_AFTER_MS + 1));
    RTF_ASSERT_EQUAL(t.people_seen("c"), (size_t)1);
}
