
#include "framework.h"

class test_r_storage : public test_fixture
{
public:
    RTF_FIXTURE(test_r_storage);
      TEST(test_r_storage::test_r_storage_file_ts_wobble_clamp);
      TEST(test_r_storage::test_making_a_recording_never_empties_one);
      TEST(test_r_storage::test_r_storage_file_ts_discontinuity_reanchor);
      TEST(test_r_storage::test_r_storage_file_write_returns_stored_ts);
      TEST(test_r_storage::test_r_storage_file_query_key);
      TEST(test_r_storage::test_r_storage_file_query_key_gap);
      TEST(test_r_storage::test_r_storage_file_query_key_across_blocks);
      TEST(test_r_storage::test_r_storage_file_query_key_empty);
      TEST(test_r_storage::test_r_storage_file_query_newest_gop_past_end);
      TEST(test_r_storage::test_r_storage_file_query_newest_gop_across_blocks);
      TEST(test_r_storage::test_r_storage_file_query_newest_gop_empty);
      TEST(test_r_storage::test_r_storage_file_query_key_backup_limit);
      TEST(test_r_storage::test_r_storage_file_query_starts_between_key_frames);
      TEST(test_r_storage::test_r_storage_file_query_reused_block_between_key_frames);
      TEST(test_r_storage::test_r_storage_file_async_writes_reach_storage);
      TEST(test_r_storage::test_r_storage_file_async_full_queue_waits);
      TEST(test_r_storage::test_r_storage_file_async_audio_and_video);
      TEST(test_r_storage::test_r_storage_file_async_write_during_stop);
      TEST(test_r_storage::test_r_storage_file_sync_after_async_stop);
      TEST(test_r_storage::test_r_storage_file_query_all_has_audio);
      TEST(test_r_storage::test_r_storage_file_query_codec_changes);
      TEST(test_r_storage::test_r_storage_file_query_loses_no_sound);
      TEST(test_r_storage::test_r_storage_file_first_ts_is_videos);
      TEST(test_r_storage::test_r_storage_read_stream_or_warn);
#if 0
      TEST(test_r_storage::test_r_dumbdex_writing);
      TEST(test_r_storage::test_r_dumbdex_consistency);
      TEST(test_r_storage::test_r_dumbdex_size_methods);
      TEST(test_r_storage::test_r_dumbdex_full);
      TEST(test_r_storage::test_r_dumbdex_query_first_element);
      TEST(test_r_storage::test_r_ind_block_private_getters);
      TEST(test_r_storage::test_r_ind_block_basic_iteration);
      TEST(test_r_storage::test_r_ind_block_find_lower_bound);
      TEST(test_r_storage::test_r_rel_block_append);
      TEST(test_r_storage::test_r_rel_block_basic_iteration);
      TEST(test_r_storage::test_r_storage_file_basic);
      TEST(test_r_storage::test_r_storage_file_remove_single_block_from_middle);
      TEST(test_r_storage::test_r_storage_file_remove_multiple_block_from_middle);
      TEST(test_r_storage::test_r_storage_file_remove_single_block_from_front);
      TEST(test_r_storage::test_r_storage_file_remove_multiple_block_from_front);
      TEST(test_r_storage::test_r_storage_file_fail_remove_single_block_from_end);
      TEST(test_r_storage::test_r_storage_file_remove_whole_segment);
      TEST(test_r_storage::test_r_storage_file_remove_whole_segment_realistic);
      TEST(test_r_storage::test_r_storage_file_remove_random);
      TEST(test_r_storage::test_r_storage_file_remove_random_then_write);
      TEST(test_r_storage::test_r_storage_file_fake_camera);
      TEST(test_r_storage::test_r_storage_file_file_size_calculation);
      TEST(test_r_storage::test_r_storage_file_human_readable_file_size);
      TEST(test_r_storage::test_r_ring_basic);
#endif
      TEST(test_r_storage::test_r_ring_empty_and_backwards_ranges);
      TEST(test_r_storage::test_r_ring_query_from_before_it_was_created);
      TEST(test_r_storage::test_r_storage_file_gap_starts_a_new_segment);
      TEST(test_r_storage::test_r_storage_file_gap_segment_starts_at_a_key_frame);
      TEST(test_r_storage::test_r_storage_file_past_4gb_opened_again);
    RTF_FIXTURE_END();

    virtual ~test_r_storage() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_r_storage_file_ts_wobble_clamp();
    void test_making_a_recording_never_empties_one();
    void test_r_storage_file_ts_discontinuity_reanchor();
    void test_r_storage_file_write_returns_stored_ts();
    void test_r_storage_file_query_key();
    void test_r_storage_file_query_key_gap();
    void test_r_storage_file_query_key_across_blocks();
    void test_r_storage_file_query_key_empty();
    void test_r_storage_file_query_newest_gop_past_end();
    void test_r_storage_file_query_newest_gop_across_blocks();
    void test_r_storage_file_query_newest_gop_empty();
    void test_r_storage_file_query_key_backup_limit();
    void test_r_storage_file_query_starts_between_key_frames();
    void test_r_storage_file_query_reused_block_between_key_frames();
    void test_r_storage_file_async_writes_reach_storage();
    void test_r_storage_file_async_full_queue_waits();
    void test_r_storage_file_async_audio_and_video();
    void test_r_storage_file_async_write_during_stop();
    void test_r_storage_file_sync_after_async_stop();
    void test_r_storage_file_query_all_has_audio();
    void test_r_storage_file_query_codec_changes();
    void test_r_storage_file_query_loses_no_sound();
    void test_r_storage_file_first_ts_is_videos();
    void test_r_storage_read_stream_or_warn();

#if 0
    void test_r_dumbdex_writing();
    void test_r_dumbdex_consistency();
    void test_r_dumbdex_size_methods();
    void test_r_dumbdex_full();
    void test_r_dumbdex_query_first_element();
    void test_r_ind_block_private_getters();
    void test_r_ind_block_basic_iteration();
    void test_r_ind_block_find_lower_bound();
    void test_r_rel_block_append();
    void test_r_storage_file_basic();
    void test_r_storage_file_remove_single_block_from_middle();
    void test_r_storage_file_remove_multiple_block_from_middle();
    void test_r_storage_file_remove_single_block_from_front();
    void test_r_storage_file_remove_multiple_block_from_front();
    void test_r_storage_file_fail_remove_single_block_from_end();
    void test_r_storage_file_remove_whole_segment();
    void test_r_storage_file_remove_whole_segment_realistic();
    void test_r_storage_file_remove_random();
    void test_r_storage_file_remove_random_then_write();
    void test_r_rel_block_basic_iteration();
    void test_r_storage_file_fake_camera();
    void test_r_storage_file_file_size_calculation();
    void test_r_storage_file_human_readable_file_size();
    void test_r_ring_basic();
    void test_r_nanots_auto_reclaim();
#endif
    void test_r_ring_empty_and_backwards_ranges();
    void test_r_ring_query_from_before_it_was_created();
    void test_r_storage_file_gap_starts_a_new_segment();
    void test_r_storage_file_gap_segment_starts_at_a_key_frame();
    void test_r_storage_file_past_4gb_opened_again();
};
