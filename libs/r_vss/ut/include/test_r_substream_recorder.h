#include "framework.h"

class test_r_substream_recorder : public test_fixture
{
public:
    RTF_FIXTURE(test_r_substream_recorder);
      TEST(test_r_substream_recorder::test_ring_path);
      TEST(test_r_substream_recorder::test_next_step);
      TEST(test_r_substream_recorder::test_in_use_only_when_chosen_and_working);
      TEST(test_r_substream_recorder::test_recording_from_the_substream_swaps_in_its_stream_and_only_while_it_works);
      TEST(test_r_substream_recorder::test_the_lag_message_points_at_the_setting);
      TEST(test_r_substream_recorder::test_a_camera_changes_streams_when_its_substream_goes_or_comes);
      TEST(test_r_substream_recorder::test_a_smaller_stream_that_stops_delivering_is_left_for_main_and_tried_again);
      TEST(test_r_substream_recorder::test_a_smaller_stream_that_gives_a_frame_per_connect_is_left_for_main);
      TEST(test_r_substream_recorder::test_records_into_its_ring);
      TEST(test_r_substream_recorder::test_no_camera);
      TEST(test_r_substream_recorder::test_frames_go_on_at_the_time_the_ring_stored_them);
      TEST(test_r_substream_recorder::test_posts_to_the_frame_feeds);
      TEST(test_r_substream_recorder::test_mount_path);
      TEST(test_r_substream_recorder::test_view_mount_path);
      TEST(test_r_substream_recorder::test_serves_its_sub_mount);
      TEST(test_r_substream_recorder::test_snapshot_fits);
      TEST(test_r_substream_recorder::test_keeps_its_newest_key_frame_for_snapshots);
      TEST(test_r_substream_recorder::test_motion_main_size_comes_from_the_running_stream);
      TEST(test_r_substream_recorder::test_key_interval);
      TEST(test_r_substream_recorder::test_motion_on_sub_possible);
      TEST(test_r_substream_recorder::test_motion_source_says_why_it_is_main);
      TEST(test_r_substream_recorder::test_motion_source_governor);
      TEST(test_r_substream_recorder::test_feeds_motion_key_frames_only_when_told);
      TEST(test_r_substream_recorder::test_governor_starts_after_main_and_backs_off);
      TEST(test_r_substream_recorder::test_governor_counts_a_refusal_at_setup);
      TEST(test_r_substream_recorder::test_governor_holds_a_given_up_camera_until_its_context_changes);
      TEST(test_r_substream_recorder::test_governor_counts_main_drops_soon_after_a_start);
      TEST(test_r_substream_recorder::test_governor_stops_a_moved_ring);
      TEST(test_r_substream_recorder::test_governor_forget);
      TEST(test_r_substream_recorder::test_a_missing_smaller_stream_is_said);
    RTF_FIXTURE_END();

    virtual ~test_r_substream_recorder() throw() {}
    virtual void setup();
    virtual void teardown();

    void test_ring_path();
    void test_next_step();
    void test_in_use_only_when_chosen_and_working();
    void test_recording_from_the_substream_swaps_in_its_stream_and_only_while_it_works();
    void test_the_lag_message_points_at_the_setting();
    void test_a_camera_changes_streams_when_its_substream_goes_or_comes();
    void test_a_smaller_stream_that_stops_delivering_is_left_for_main_and_tried_again();
    void test_a_smaller_stream_that_gives_a_frame_per_connect_is_left_for_main();
    void test_records_into_its_ring();
    void test_no_camera();
    void test_frames_go_on_at_the_time_the_ring_stored_them();
    void test_posts_to_the_frame_feeds();
    void test_mount_path();
    void test_view_mount_path();
    void test_serves_its_sub_mount();
    void test_snapshot_fits();
    void test_keeps_its_newest_key_frame_for_snapshots();
    void test_motion_main_size_comes_from_the_running_stream();
    void test_key_interval();
    void test_motion_on_sub_possible();
    void test_motion_source_says_why_it_is_main();
    void test_motion_source_governor();
    void test_feeds_motion_key_frames_only_when_told();
    void test_governor_starts_after_main_and_backs_off();
    void test_governor_counts_a_refusal_at_setup();
    void test_governor_holds_a_given_up_camera_until_its_context_changes();
    void test_governor_counts_main_drops_soon_after_a_start();
    void test_governor_stops_a_moved_ring();
    void test_governor_forget();
    void test_a_missing_smaller_stream_is_said();
};
