#include "test_control_bar_state.h"
#include "control_bar.h"
#include <cstdlib>

using namespace std;
using namespace std::chrono;
using namespace vision;

REGISTER_TEST_FIXTURE(test_control_bar_state);

// How far the bar's time is from t. The playhead has 1000 steps, which is 1.2 seconds each in the 20 minutes the bar shows.
static int64_t off_by_s(const control_bar_state& cbs, const system_clock::time_point& t)
{
    return std::abs(duration_cast<seconds>(cbs.playhead_time() - t).count());
}

static control_bar_state live_bar()
{
    control_bar_state cbs;
    cbs.live();
    return cbs;
}

void test_control_bar_state::test_live_stays_at_the_right_edge()
{
    auto cbs = live_bar();
    RTF_ASSERT(cbs.at_live());

    // A live picture is always a little older than now.
    cbs.follow_picture(system_clock::now() - seconds(5));
    RTF_ASSERT(cbs.at_live());
    RTF_ASSERT(cbs.playhead_pos == 1000);
}

void test_control_bar_state::test_a_recording_at_the_right_edge_is_not_live()
{
    auto cbs = live_bar();
    cbs.follows_live = false;
    RTF_ASSERT(!cbs.at_live());

    auto t = system_clock::now() - minutes(5);
    cbs.follow_picture(t);
    RTF_ASSERT(off_by_s(cbs, t) <= 3);
    RTF_ASSERT(!cbs.at_live());
}

void test_control_bar_state::test_a_recording_from_before_the_range()
{
    // The bar stands at now while the pane plays the day before: going back to a camera, say.
    auto cbs = live_bar();
    cbs.follows_live = false;

    auto t = system_clock::now() - hours(26);
    cbs.follow_picture(t);
    RTF_ASSERT(cbs.tr.time_is_in_range(t));
    RTF_ASSERT(off_by_s(cbs, t) <= 3);
    // With room to go on in.
    RTF_ASSERT(cbs.playhead_pos < 500);
}

void test_control_bar_state::test_a_recording_that_runs_off_the_right_edge()
{
    auto cbs = live_bar();
    cbs.follows_live = false;
    auto range_end = system_clock::now() - hours(2);
    cbs.set_range(range_end);
    cbs.playhead_pos = 999;

    // At the very edge it is still a recording.
    cbs.follow_picture(range_end);
    RTF_ASSERT(cbs.playhead_pos == 1000);
    RTF_ASSERT(!cbs.at_live());

    // Over a gap it goes there from the middle of the bar.
    cbs.playhead_pos = 900;
    auto t = range_end + seconds(10);
    cbs.follow_picture(t);
    RTF_ASSERT(off_by_s(cbs, t) <= 3);
    RTF_ASSERT(cbs.playhead_pos < 500);
}

void test_control_bar_state::test_looking_at_a_later_part_while_a_recording_plays()
{
    auto cbs = live_bar();
    cbs.follows_live = false;
    cbs.set_range(system_clock::now() - hours(1));
    cbs.playhead_pos = 0;
    auto range = cbs.get_range();

    cbs.follow_picture(range.first - minutes(3));
    RTF_ASSERT(cbs.get_range() == range);
    RTF_ASSERT(cbs.playhead_pos == 0);
}

void test_control_bar_state::test_a_drag_keeps_the_playhead()
{
    auto cbs = live_bar();
    cbs.follows_live = false;
    cbs.playhead_pos = 300;
    cbs.dragging = true;

    cbs.follow_picture(system_clock::now() - minutes(5));
    RTF_ASSERT(cbs.playhead_pos == 300);
    cbs.follow_picture(system_clock::now() - hours(26));
    RTF_ASSERT(cbs.playhead_pos == 300);
}

void test_control_bar_state::test_a_recording_that_caught_up_with_live()
{
    auto cbs = live_bar();
    cbs.set_range(system_clock::now() - minutes(1));
    cbs.playhead_pos = 950;
    cbs.follows_live = true;
    RTF_ASSERT(!cbs.at_live());

    // The first live picture.
    cbs.follow_picture(system_clock::now());
    RTF_ASSERT(cbs.at_live());
    RTF_ASSERT(off_by_s(cbs, system_clock::now()) <= 1);
}

void test_control_bar_state::test_the_time_beside_a_picture_that_is_still_there()
{
    // "Go live" was pressed; the recording's last picture is still there.
    auto cbs = live_bar();
    auto t = system_clock::now() - minutes(7);
    cbs.old_picture = t;
    RTF_ASSERT(cbs.at_live());
    RTF_ASSERT(cbs.picture_time() == t);

    cbs.old_picture = r_utils::r_nullable<system_clock::time_point>();
    RTF_ASSERT(cbs.picture_time() == cbs.playhead_time());
}

void test_control_bar_state::test_the_time_beside_a_picture_from_elsewhere()
{
    // Paused, then the bar is moved back until the picture's time isn't in it any more.
    auto cbs = live_bar();
    auto t = system_clock::now() - minutes(2);
    cbs.follows_live = false;
    cbs.follow_picture(t);
    cbs.old_picture = t;
    cbs.backward(minutes(8));
    RTF_ASSERT(cbs.playhead_time() < t - minutes(5));
    RTF_ASSERT(cbs.picture_time() == t);

    // During a drag it's the place under the mouse; the picture from there comes a moment later.
    cbs.dragging = true;
    RTF_ASSERT(cbs.picture_time() == cbs.playhead_time());
    cbs.dragging = false;
    RTF_ASSERT(cbs.picture_time() == t);

    // While an export is set up it's the playhead: that's where the file will end, and no picture may be there yet.
    cbs.exp_state = EXPORT_STATE_CONFIGURING;
    RTF_ASSERT(cbs.picture_time() == cbs.playhead_time());
    cbs.exp_state = EXPORT_STATE_NONE;
    RTF_ASSERT(cbs.picture_time() == t);
}
