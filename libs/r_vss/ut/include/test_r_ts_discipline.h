#include "framework.h"

class test_r_ts_discipline : public test_fixture
{
public:
    RTF_FIXTURE(test_r_ts_discipline);
      TEST(test_r_ts_discipline::test_fast_camera_clock);
      TEST(test_r_ts_discipline::test_slow_camera_clock);
      TEST(test_r_ts_discipline::test_jitter);
      TEST(test_r_ts_discipline::test_frame_spacing);
      TEST(test_r_ts_discipline::test_stall_then_backlog);
      TEST(test_r_ts_discipline::test_connect_burst);
      TEST(test_r_ts_discipline::test_clock_jumps_back);
      TEST(test_r_ts_discipline::test_clock_jumps_forward);
      TEST(test_r_ts_discipline::test_audio_correction);
      TEST(test_r_ts_discipline::test_late_frames_capped);
      TEST(test_r_ts_discipline::test_late_frames_while_backed_up);
      TEST(test_r_ts_discipline::test_earlier_while_backed_up);
      TEST(test_r_ts_discipline::test_backed_up_window);
      TEST(test_r_ts_discipline::test_drift_reported);
      TEST(test_r_ts_discipline::test_drift_warnings);
      TEST(test_r_ts_discipline::test_drift_after_jump);
      TEST(test_r_ts_discipline::test_drift_message);
      TEST(test_r_ts_discipline::test_recording_clock_json);
      TEST(test_r_ts_discipline::test_sound_of_a_normal_camera_is_untouched);
      TEST(test_r_ts_discipline::test_first_sound_late);
      TEST(test_r_ts_discipline::test_sound_after_a_very_long_quiet);
      TEST(test_r_ts_discipline::test_sound_whose_clock_stood_still);
      TEST(test_r_ts_discipline::test_clock_jumps_back_with_sound);
      TEST(test_r_ts_discipline::test_picture_pauses_sound_goes_on);
      TEST(test_r_ts_discipline::test_sound_after_a_stall);
      TEST(test_r_ts_discipline::test_moved_sound_after_a_stall);
      TEST(test_r_ts_discipline::test_own_time_right_again_has_to_stay_so);
      TEST(test_r_ts_discipline::test_sound_back_after_a_quiet_but_late);
      TEST(test_r_ts_discipline::test_storage_goes_along_with_sound_that_is_moved);
      TEST(test_r_ts_discipline::test_our_own_clock_goes_back);
      TEST(test_r_ts_discipline::test_our_own_clock_steps_with_sound_that_was_moved);
      TEST(test_r_ts_discipline::test_sound_that_stays_away_is_noticed_once);
      TEST(test_r_ts_discipline::test_sound_that_breaks_off_is_worth_one_reconnect);
      TEST(test_r_ts_discipline::test_sound_before_the_first_picture);
    RTF_FIXTURE_END();

    virtual ~test_r_ts_discipline() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_fast_camera_clock();
    void test_slow_camera_clock();
    void test_jitter();
    void test_frame_spacing();
    void test_stall_then_backlog();
    void test_connect_burst();
    void test_clock_jumps_back();
    void test_clock_jumps_forward();
    void test_audio_correction();
    void test_late_frames_capped();
    void test_late_frames_while_backed_up();
    void test_earlier_while_backed_up();
    void test_backed_up_window();
    void test_drift_reported();
    void test_drift_warnings();
    void test_drift_after_jump();
    void test_drift_message();
    void test_recording_clock_json();
    void test_sound_of_a_normal_camera_is_untouched();
    void test_first_sound_late();
    void test_sound_after_a_very_long_quiet();
    void test_sound_whose_clock_stood_still();
    void test_clock_jumps_back_with_sound();
    void test_picture_pauses_sound_goes_on();
    void test_sound_after_a_stall();
    void test_moved_sound_after_a_stall();
    void test_own_time_right_again_has_to_stay_so();
    void test_sound_back_after_a_quiet_but_late();
    void test_storage_goes_along_with_sound_that_is_moved();
    void test_our_own_clock_goes_back();
    void test_our_own_clock_steps_with_sound_that_was_moved();
    void test_sound_that_stays_away_is_noticed_once();
    void test_sound_that_breaks_off_is_worth_one_reconnect();
    void test_sound_before_the_first_picture();
};
