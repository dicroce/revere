
#include "framework.h"

class test_r_codec : public test_fixture
{
public:
    RTF_FIXTURE(test_r_codec);
      TEST(test_r_codec::test_basic_video_decode);
      TEST(test_r_codec::test_basic_video_transcode);
      TEST(test_r_codec::test_mjpeg_snapshot_quality);
      TEST(test_r_codec::test_decode_input_ending_at_a_page);
      TEST(test_r_codec::test_decode_again_after_its_input_sends_nothing);
      TEST(test_r_codec::test_hw_device_failure_decodes_in_software);
      TEST(test_r_codec::test_annexb_key_frames);
      TEST(test_r_codec::test_hw_device_retry_moves_to_hardware_at_a_key_frame);
      TEST(test_r_codec::test_hw_device_retries_stop_after_a_few);
      TEST(test_r_codec::test_hw_device_retry_waits_double_up_to_a_minute);
      TEST(test_r_codec::test_hw_device_freed_after_a_minute_is_picked_up);
      TEST(test_r_codec::test_which_device_failures_are_temporary);
      TEST(test_r_codec::test_a_gpu_short_of_memory_at_the_first_probe_is_tried_again);
      TEST(test_r_codec::test_a_backend_that_works_comes_before_a_busy_gpu);
      TEST(test_r_codec::test_a_busy_cuda_is_checked_again_and_used_once_it_works);
      TEST(test_r_codec::test_a_cuda_that_stays_busy_changes_nothing);
      TEST(test_r_codec::test_only_a_busy_cuda_is_checked_again);
      TEST(test_r_codec::test_one_check_of_a_busy_cuda_is_for_every_codec);
      TEST(test_r_codec::test_nobody_waits_for_a_check_of_a_busy_cuda);
      TEST(test_r_codec::test_hw_accel_without_a_decoder_decodes_in_software);
      TEST(test_r_codec::test_hw_encoder_open_failure_encodes_in_software);
      TEST(test_r_codec::test_every_encoder_the_probe_finds_takes_our_frames);
      TEST(test_r_codec::test_a_gpu_short_of_memory_at_the_first_encoder_probe_is_tried_again);
      TEST(test_r_codec::test_an_encoder_that_works_comes_before_a_busy_gpu);
      TEST(test_r_codec::test_hw_encoder_missing_encodes_in_software);
      TEST(test_r_codec::test_software_encoder_failure_still_throws);
      TEST(test_r_codec::test_hw_decode_failure_is_remembered);
      TEST(test_r_codec::test_hw_failure_on_one_format_keeps_others_in_hardware);
      TEST(test_r_codec::test_dead_hw_context_falls_back_to_software);
      TEST(test_r_codec::test_software_decoder_does_not_fall_back);
      TEST(test_r_codec::test_failure_run_logs_the_first_then_one_per_interval);
      TEST(test_r_codec::test_failure_run_counts_what_was_left_out);
      TEST(test_r_codec::test_failures_with_successes_between_are_still_one_burst);
      TEST(test_r_codec::test_a_burst_nobody_ended_is_over_after_the_quiet);
      TEST(test_r_codec::test_alternating_send_failures_are_not_a_line_each);
      TEST(test_r_codec::test_a_run_of_send_failures_is_one_log_line);
      TEST(test_r_codec::test_send_failure_run_ends_when_sends_work_again);
      TEST(test_r_codec::test_hw_invalid_data_does_not_fall_back);
      TEST(test_r_codec::test_hw_failures_not_in_a_row_keep_the_hardware);
      TEST(test_r_codec::test_hw_decoder_that_wont_open_decodes_in_software);
      TEST(test_r_codec::test_a_forced_key_frame_is_an_idr);
      TEST(test_r_codec::test_a_forced_key_frame_is_an_idr_in_hardware);
      TEST(test_r_codec::test_a_moved_encoder_keeps_a_forced_key_frame);
      TEST(test_r_codec::test_a_picture_keeps_its_input_pts);
      TEST(test_r_codec::test_a_picture_keeps_its_input_pts_in_hardware);
      TEST(test_r_codec::test_flush_gives_every_picture_and_restart_starts_again);
    RTF_FIXTURE_END();

    virtual ~test_r_codec() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_basic_video_decode();
    void test_basic_video_transcode();
    void test_mjpeg_snapshot_quality();
    void test_decode_input_ending_at_a_page();
    void test_decode_again_after_its_input_sends_nothing();
    void test_hw_device_failure_decodes_in_software();
    void test_annexb_key_frames();
    void test_hw_device_retry_moves_to_hardware_at_a_key_frame();
    void test_hw_device_retries_stop_after_a_few();
    void test_hw_device_retry_waits_double_up_to_a_minute();
    void test_hw_device_freed_after_a_minute_is_picked_up();
    void test_which_device_failures_are_temporary();
    void test_a_gpu_short_of_memory_at_the_first_probe_is_tried_again();
    void test_a_backend_that_works_comes_before_a_busy_gpu();
    void test_a_busy_cuda_is_checked_again_and_used_once_it_works();
    void test_a_cuda_that_stays_busy_changes_nothing();
    void test_only_a_busy_cuda_is_checked_again();
    void test_one_check_of_a_busy_cuda_is_for_every_codec();
    void test_nobody_waits_for_a_check_of_a_busy_cuda();
    void test_hw_accel_without_a_decoder_decodes_in_software();
    void test_hw_encoder_open_failure_encodes_in_software();
    void test_every_encoder_the_probe_finds_takes_our_frames();
    void test_a_gpu_short_of_memory_at_the_first_encoder_probe_is_tried_again();
    void test_an_encoder_that_works_comes_before_a_busy_gpu();
    void test_hw_encoder_missing_encodes_in_software();
    void test_software_encoder_failure_still_throws();
    void test_hw_decode_failure_is_remembered();
    void test_hw_failure_on_one_format_keeps_others_in_hardware();
    void test_dead_hw_context_falls_back_to_software();
    void test_software_decoder_does_not_fall_back();
    void test_failure_run_logs_the_first_then_one_per_interval();
    void test_failure_run_counts_what_was_left_out();
    void test_failures_with_successes_between_are_still_one_burst();
    void test_a_burst_nobody_ended_is_over_after_the_quiet();
    void test_alternating_send_failures_are_not_a_line_each();
    void test_a_run_of_send_failures_is_one_log_line();
    void test_send_failure_run_ends_when_sends_work_again();
    void test_hw_invalid_data_does_not_fall_back();
    void test_hw_failures_not_in_a_row_keep_the_hardware();
    void test_hw_decoder_that_wont_open_decodes_in_software();
    void test_a_forced_key_frame_is_an_idr();
    void test_a_forced_key_frame_is_an_idr_in_hardware();
    void test_a_moved_encoder_keeps_a_forced_key_frame();
    void test_a_picture_keeps_its_input_pts();
    void test_a_picture_keeps_its_input_pts_in_hardware();
    void test_flush_gives_every_picture_and_restart_starts_again();
};
