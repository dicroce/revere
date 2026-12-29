#include "framework.h"

class test_r_md_writers : public test_fixture
{
public:
    RTF_FIXTURE(test_r_md_writers);
      TEST(test_r_md_writers::test_reconnects_share_one_block);
      TEST(test_r_md_writers::test_a_released_camera_starts_a_new_segment);
      TEST(test_r_md_writers::test_a_different_file_gets_its_own_writer);
      TEST(test_r_md_writers::test_a_forgotten_camera_lets_its_writer_go);
      TEST(test_r_md_writers::test_a_released_writer_is_open_until_its_last_holder_lets_go);
      TEST(test_r_md_writers::test_writes_from_many_threads_are_all_kept);
      TEST(test_r_md_writers::test_the_keeper_lends_its_writers_and_lets_them_go);
      TEST(test_r_md_writers::test_two_recording_contexts_in_a_row_share_one_segment);
      TEST(test_r_md_writers::test_saved_settings_start_the_recording_again);
      TEST(test_r_md_writers::test_removing_a_camera_whose_stream_is_down_closes_its_writer_first);
      TEST(test_r_md_writers::test_a_dead_stream_reconnect_keeps_the_writer);
      TEST(test_r_md_writers::test_a_lag_reconnect_keeps_the_writer);
      TEST(test_r_md_writers::test_a_read_across_two_openings_has_both);
    RTF_FIXTURE_END();

    virtual ~test_r_md_writers() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_reconnects_share_one_block();
    void test_a_released_camera_starts_a_new_segment();
    void test_a_different_file_gets_its_own_writer();
    void test_a_forgotten_camera_lets_its_writer_go();
    void test_a_released_writer_is_open_until_its_last_holder_lets_go();
    void test_writes_from_many_threads_are_all_kept();
    void test_the_keeper_lends_its_writers_and_lets_them_go();
    void test_two_recording_contexts_in_a_row_share_one_segment();
    void test_saved_settings_start_the_recording_again();
    void test_removing_a_camera_whose_stream_is_down_closes_its_writer_first();
    void test_a_dead_stream_reconnect_keeps_the_writer();
    void test_a_lag_reconnect_keeps_the_writer();
    void test_a_read_across_two_openings_has_both();
};
