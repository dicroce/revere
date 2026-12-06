#include "framework.h"

class test_r_thumb_maker : public test_fixture
{
public:
    RTF_FIXTURE(test_r_thumb_maker);
      TEST(test_r_thumb_maker::test_a_picture_a_camera_each_interval);
      TEST(test_r_thumb_maker::test_no_new_key_frame_no_picture);
      TEST(test_r_thumb_maker::test_a_camera_that_fails_waits_and_the_others_go_on);
      TEST(test_r_thumb_maker::test_a_camera_that_stops_recording_is_let_go);
      TEST(test_r_thumb_maker::test_a_released_camera_is_closed_at_once);
      TEST(test_r_thumb_maker::test_a_camera_released_during_a_pass_is_left_alone_by_it);
      TEST(test_r_thumb_maker::test_a_strip_deleted_under_it_is_made_again);
      TEST(test_r_thumb_maker::test_a_filled_recordings_strip_is_sized_for_its_span);
      TEST(test_r_thumb_maker::test_a_new_cameras_strip_waits_for_ten_minutes_of_bitrate);
      TEST(test_r_thumb_maker::test_the_days_a_strip_is_sized_for);
      TEST(test_r_thumb_maker::test_a_strip_far_from_its_filled_recordings_span_is_made_again);
      TEST(test_r_thumb_maker::test_a_strip_is_not_made_bigger_without_the_room);
      TEST(test_r_thumb_maker::test_the_old_strips_room_counts_towards_the_new_one);
      TEST(test_r_thumb_maker::test_a_release_while_a_strip_is_allocated_does_not_wait);
      TEST(test_r_thumb_maker::test_a_strip_that_cant_be_made_again_keeps_its_pictures);
      TEST(test_r_thumb_maker::test_a_camera_back_soon_goes_on_with_its_bitrate_samples);
      TEST(test_r_thumb_maker::test_the_keeper_releases_a_strip_before_its_files_can_go);
      TEST(test_r_thumb_maker::test_no_strip_without_room_and_a_look_a_day);
      TEST(test_r_thumb_maker::test_a_large_disk_its_recordings_fill_still_gets_strips);
      TEST(test_r_thumb_maker::test_a_strip_file_that_never_opens_is_made_again);
      TEST(test_r_thumb_maker::test_a_strip_that_keeps_nothing_while_its_stream_goes_on_says_so);
      TEST(test_r_thumb_maker::test_it_starts_and_stops);
      TEST(test_r_thumb_maker::test_the_query_clips_to_the_recording_and_says_where_the_strip_begins);
    RTF_FIXTURE_END();

    virtual ~test_r_thumb_maker() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_a_picture_a_camera_each_interval();
    void test_no_new_key_frame_no_picture();
    void test_a_camera_that_fails_waits_and_the_others_go_on();
    void test_a_camera_that_stops_recording_is_let_go();
    void test_a_released_camera_is_closed_at_once();
    void test_a_camera_released_during_a_pass_is_left_alone_by_it();
    void test_a_strip_deleted_under_it_is_made_again();
    void test_a_filled_recordings_strip_is_sized_for_its_span();
    void test_a_new_cameras_strip_waits_for_ten_minutes_of_bitrate();
    void test_the_days_a_strip_is_sized_for();
    void test_a_strip_far_from_its_filled_recordings_span_is_made_again();
    void test_a_strip_is_not_made_bigger_without_the_room();
    void test_the_old_strips_room_counts_towards_the_new_one();
    void test_a_release_while_a_strip_is_allocated_does_not_wait();
    void test_a_strip_that_cant_be_made_again_keeps_its_pictures();
    void test_a_camera_back_soon_goes_on_with_its_bitrate_samples();
    void test_the_keeper_releases_a_strip_before_its_files_can_go();
    void test_no_strip_without_room_and_a_look_a_day();
    void test_a_large_disk_its_recordings_fill_still_gets_strips();
    void test_a_strip_file_that_never_opens_is_made_again();
    void test_a_strip_that_keeps_nothing_while_its_stream_goes_on_says_so();
    void test_it_starts_and_stops();
    void test_the_query_clips_to_the_recording_and_says_where_the_strip_begins();
};
