#include "framework.h"

class test_control_bar_state : public test_fixture
{
public:
    RTF_FIXTURE(test_control_bar_state);
      TEST(test_control_bar_state::test_live_stays_at_the_right_edge);
      TEST(test_control_bar_state::test_a_recording_at_the_right_edge_is_not_live);
      TEST(test_control_bar_state::test_a_recording_from_before_the_range);
      TEST(test_control_bar_state::test_a_recording_that_runs_off_the_right_edge);
      TEST(test_control_bar_state::test_looking_at_a_later_part_while_a_recording_plays);
      TEST(test_control_bar_state::test_a_drag_keeps_the_playhead);
      TEST(test_control_bar_state::test_a_recording_that_caught_up_with_live);
      TEST(test_control_bar_state::test_the_time_beside_a_picture_that_is_still_there);
      TEST(test_control_bar_state::test_the_time_beside_a_picture_from_elsewhere);
    RTF_FIXTURE_END();

    virtual ~test_control_bar_state() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_live_stays_at_the_right_edge();
    void test_a_recording_at_the_right_edge_is_not_live();
    void test_a_recording_from_before_the_range();
    void test_a_recording_that_runs_off_the_right_edge();
    void test_looking_at_a_later_part_while_a_recording_plays();
    void test_a_drag_keeps_the_playhead();
    void test_a_recording_that_caught_up_with_live();
    void test_the_time_beside_a_picture_that_is_still_there();
    void test_the_time_beside_a_picture_from_elsewhere();
};
