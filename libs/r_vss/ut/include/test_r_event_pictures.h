#include "framework.h"

class test_r_event_pictures : public test_fixture
{
public:
    RTF_FIXTURE(test_r_event_pictures);
      TEST(test_r_event_pictures::test_the_picture_is_found_inside_its_letterbox);
      TEST(test_r_event_pictures::test_which_waiting_frames_are_written);
      TEST(test_r_event_pictures::test_a_file_is_sized_again_only_when_far_off);
      TEST(test_r_event_pictures::test_an_events_frames_are_written_when_it_has_ended);
      TEST(test_r_event_pictures::test_a_frame_something_was_found_in_is_an_event_picture);
      TEST(test_r_event_pictures::test_looked_at_frames_are_all_kept_in_order);
      TEST(test_r_event_pictures::test_an_end_with_no_picture_and_an_event_cut_at_its_longest);
      TEST(test_r_event_pictures::test_an_event_that_never_ends_is_written_all_the_same);
      TEST(test_r_event_pictures::test_a_camera_with_no_file_gets_one_when_there_is_room);
      TEST(test_r_event_pictures::test_a_released_or_stopped_camera_keeps_nothing);
      TEST(test_r_event_pictures::test_the_file_is_made_again_from_what_the_camera_writes);
      TEST(test_r_event_pictures::test_frames_past_what_can_wait_are_dropped_but_an_end_still_ends);
      TEST(test_r_event_pictures::test_a_camera_nothing_looks_at_has_pictures_made_on_purpose);
      TEST(test_r_event_pictures::test_a_kept_picture_answers_a_box_it_fills);
      TEST(test_r_event_pictures::test_a_kept_picture_is_made_over_for_a_smaller_box);
      TEST(test_r_event_pictures::test_a_snapshot_at_an_event_pictures_time_is_read_not_decoded);
      TEST(test_r_event_pictures::test_event_pictures_are_read_as_a_span);
    RTF_FIXTURE_END();

    virtual ~test_r_event_pictures() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_the_picture_is_found_inside_its_letterbox();
    void test_which_waiting_frames_are_written();
    void test_a_file_is_sized_again_only_when_far_off();
    void test_an_events_frames_are_written_when_it_has_ended();
    void test_a_frame_something_was_found_in_is_an_event_picture();
    void test_looked_at_frames_are_all_kept_in_order();
    void test_an_end_with_no_picture_and_an_event_cut_at_its_longest();
    void test_an_event_that_never_ends_is_written_all_the_same();
    void test_a_camera_with_no_file_gets_one_when_there_is_room();
    void test_a_released_or_stopped_camera_keeps_nothing();
    void test_the_file_is_made_again_from_what_the_camera_writes();
    void test_frames_past_what_can_wait_are_dropped_but_an_end_still_ends();
    void test_a_camera_nothing_looks_at_has_pictures_made_on_purpose();
    void test_a_kept_picture_answers_a_box_it_fills();
    void test_a_kept_picture_is_made_over_for_a_smaller_box();
    void test_a_snapshot_at_an_event_pictures_time_is_read_not_decoded();
    void test_event_pictures_are_read_as_a_span();
};
