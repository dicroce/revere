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
      TEST(test_r_storage_ops::test_deleting_a_camera_takes_its_substream_ring);
      TEST(test_r_storage_ops::test_deleting_a_camera_takes_its_thumbnail_strip);
      TEST(test_r_storage_ops::test_a_strip_is_made_beside_the_recording_for_the_days_asked);
      TEST(test_r_storage_ops::test_files_another_entry_uses_are_never_deleted);
      TEST(test_r_storage_ops::test_a_ring_that_is_another_cameras_recording_is_kept);
      TEST(test_r_storage_ops::test_a_person_is_told_who_else_uses_the_files);
      TEST(test_r_storage_ops::test_remove_says_why_the_files_were_kept);
      TEST(test_r_storage_ops::test_operations_leave_another_cameras_files_alone);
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
    void test_deleting_a_camera_takes_its_substream_ring();
    void test_deleting_a_camera_takes_its_thumbnail_strip();
    void test_a_strip_is_made_beside_the_recording_for_the_days_asked();
    void test_files_another_entry_uses_are_never_deleted();
    void test_a_ring_that_is_another_cameras_recording_is_kept();
    void test_a_person_is_told_who_else_uses_the_files();
    void test_remove_says_why_the_files_were_kept();
    void test_operations_leave_another_cameras_files_alone();
};
