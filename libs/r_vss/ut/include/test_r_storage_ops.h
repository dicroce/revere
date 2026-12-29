#include "framework.h"

class test_r_storage_ops : public test_fixture
{
public:
    RTF_FIXTURE(test_r_storage_ops);
      TEST(test_r_storage_ops::test_rename_moves_then_commits);
      TEST(test_r_storage_ops::test_copy_keeps_sources_until_commit);
      TEST(test_r_storage_ops::test_cancel_partway_puts_everything_back);
      TEST(test_r_storage_ops::test_cancel_between_files);
      TEST(test_r_storage_ops::test_failed_save_puts_everything_back);
      TEST(test_r_storage_ops::test_failed_copy_leaves_no_partial_file);
      TEST(test_r_storage_ops::test_a_database_sidecar_gone_by_its_turn_is_skipped);
      TEST(test_r_storage_ops::test_a_new_cameras_files_are_all_made_or_none);
      TEST(test_r_storage_ops::test_a_new_camera_leaves_what_is_there);
      TEST(test_r_storage_ops::test_motion_files_that_are_there_stay);
      TEST(test_r_storage_ops::test_files_a_disk_cant_hold);
      TEST(test_r_storage_ops::test_a_typed_name_never_empties_a_recording);
      TEST(test_r_storage_ops::test_a_camera_with_an_odd_name_goes_on);
      TEST(test_r_storage_ops::test_a_name_with_nts_inside_is_not_made_again);
      TEST(test_r_storage_ops::test_a_folder_with_nts_in_its_name_is_refused);
      TEST(test_r_storage_ops::test_deleting_a_camera_takes_its_substream_ring);
      TEST(test_r_storage_ops::test_deleting_a_camera_takes_its_thumbnail_strip);
      TEST(test_r_storage_ops::test_a_strip_is_made_beside_the_recording_for_the_days_asked);
      TEST(test_r_storage_ops::test_files_another_entry_uses_are_never_deleted);
      TEST(test_r_storage_ops::test_a_ring_that_is_another_cameras_recording_is_kept);
      TEST(test_r_storage_ops::test_a_person_is_told_who_else_uses_the_files);
      TEST(test_r_storage_ops::test_remove_says_why_the_files_were_kept);
      TEST(test_r_storage_ops::test_operations_leave_another_cameras_files_alone);
      TEST(test_r_storage_ops::test_a_move_takes_the_index);
      TEST(test_r_storage_ops::test_a_move_that_didnt_work_is_undone);
      TEST(test_r_storage_ops::test_a_move_keeps_what_was_changed_meanwhile);
      TEST(test_r_storage_ops::test_a_camera_removed_during_a_move_stays_removed);
      TEST(test_r_storage_ops::test_a_move_that_couldnt_be_saved_is_undone);
      TEST(test_r_storage_ops::test_deleting_a_camera_takes_the_index);
      TEST(test_r_storage_ops::test_an_index_left_behind_comes_back);
      TEST(test_r_storage_ops::test_an_index_in_use_is_never_replaced);
      TEST(test_r_storage_ops::test_a_new_name_clashes_with_no_camera);
      TEST(test_r_storage_ops::test_a_smaller_stream_is_kept_out_of_other_recordings);
      TEST(test_r_storage_ops::test_whether_it_may_record_is_asked_now_and_then);
      TEST(test_r_storage_ops::test_a_file_in_use_is_not_taken_by_another_camera);
      TEST(test_r_storage_ops::test_another_cameras_video_is_not_played_as_the_smaller_stream);
      TEST(test_r_storage_ops::test_an_operation_waits_for_the_recording_to_end);
      TEST(test_r_storage_ops::test_cancel_ends_the_wait_with_nothing_changed);
      TEST(test_r_storage_ops::test_a_recording_that_never_ends_is_an_error);
      TEST(test_r_storage_ops::test_quitting_ends_the_wait);
      TEST(test_r_storage_ops::test_a_camera_removed_during_the_wait_is_left_alone);
      TEST(test_r_storage_ops::test_what_is_in_the_way_after_the_wait_stops_it);
    RTF_FIXTURE_END();

    virtual ~test_r_storage_ops() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_rename_moves_then_commits();
    void test_copy_keeps_sources_until_commit();
    void test_cancel_partway_puts_everything_back();
    void test_cancel_between_files();
    void test_failed_save_puts_everything_back();
    void test_failed_copy_leaves_no_partial_file();
    void test_a_database_sidecar_gone_by_its_turn_is_skipped();
    void test_a_new_cameras_files_are_all_made_or_none();
    void test_a_new_camera_leaves_what_is_there();
    void test_motion_files_that_are_there_stay();
    void test_files_a_disk_cant_hold();
    void test_a_typed_name_never_empties_a_recording();
    void test_a_camera_with_an_odd_name_goes_on();
    void test_a_name_with_nts_inside_is_not_made_again();
    void test_a_folder_with_nts_in_its_name_is_refused();
    void test_deleting_a_camera_takes_its_substream_ring();
    void test_deleting_a_camera_takes_its_thumbnail_strip();
    void test_a_strip_is_made_beside_the_recording_for_the_days_asked();
    void test_files_another_entry_uses_are_never_deleted();
    void test_a_ring_that_is_another_cameras_recording_is_kept();
    void test_a_person_is_told_who_else_uses_the_files();
    void test_remove_says_why_the_files_were_kept();
    void test_operations_leave_another_cameras_files_alone();
    void test_a_move_takes_the_index();
    void test_a_move_that_didnt_work_is_undone();
    void test_a_move_keeps_what_was_changed_meanwhile();
    void test_a_camera_removed_during_a_move_stays_removed();
    void test_a_move_that_couldnt_be_saved_is_undone();
    void test_deleting_a_camera_takes_the_index();
    void test_an_index_left_behind_comes_back();
    void test_an_index_in_use_is_never_replaced();
    void test_a_new_name_clashes_with_no_camera();
    void test_a_smaller_stream_is_kept_out_of_other_recordings();
    void test_whether_it_may_record_is_asked_now_and_then();
    void test_a_file_in_use_is_not_taken_by_another_camera();
    void test_another_cameras_video_is_not_played_as_the_smaller_stream();
    void test_an_operation_waits_for_the_recording_to_end();
    void test_cancel_ends_the_wait_with_nothing_changed();
    void test_a_recording_that_never_ends_is_an_error();
    void test_quitting_ends_the_wait();
    void test_a_camera_removed_during_the_wait_is_left_alone();
    void test_what_is_in_the_way_after_the_wait_stops_it();
};
