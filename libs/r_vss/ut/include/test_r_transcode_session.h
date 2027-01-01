#include "framework.h"

class test_r_transcode_session : public test_fixture
{
public:
    RTF_FIXTURE(test_r_transcode_session);
      TEST(test_r_transcode_session::test_a_start_between_key_frames_begins_with_a_key_frame);
      TEST(test_r_transcode_session::test_h265_a_start_between_key_frames_begins_with_a_key_frame);
      TEST(test_r_transcode_session::test_b_frames_keep_every_picture_in_order);
      TEST(test_r_transcode_session::test_a_start_on_a_key_frame);
      TEST(test_r_transcode_session::test_a_start_before_the_first_recorded_frame);
      TEST(test_r_transcode_session::test_windows_join_up_with_sound_in_step);
      TEST(test_r_transcode_session::test_the_sound_between_two_windows);
      TEST(test_r_transcode_session::test_an_encoder_that_holds_pictures_back);
      TEST(test_r_transcode_session::test_a_gap_in_the_recording);
      TEST(test_r_transcode_session::test_sound_that_cant_be_converted_costs_no_picture);
      TEST(test_r_transcode_session::test_sound_after_the_cameras_clock_went_back);
      TEST(test_r_transcode_session::test_the_codec_changes_on_the_way);
      TEST(test_r_transcode_session::test_a_change_keeps_the_last_pictures_before_it);
      TEST(test_r_transcode_session::test_a_piece_that_cant_be_decoded_costs_no_other);
      TEST(test_r_transcode_session::test_a_streams_input_changes_on_the_way);
      TEST(test_r_transcode_session::test_what_a_copied_export_holds);
      TEST(test_r_transcode_session::test_a_converted_export_keeps_every_picture_at_its_time);
      TEST(test_r_transcode_session::test_sound_that_begins_in_a_later_piece);
      TEST(test_r_transcode_session::test_an_export_keeps_what_was_converted_around_a_piece_that_failed);
      TEST(test_r_transcode_session::test_an_export_begins_with_its_first_picture);
      TEST(test_r_transcode_session::test_an_export_goes_on_where_a_piece_failed_in_a_group_of_pictures);
    RTF_FIXTURE_END();

    virtual ~test_r_transcode_session() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_a_start_between_key_frames_begins_with_a_key_frame();
    void test_h265_a_start_between_key_frames_begins_with_a_key_frame();
    void test_b_frames_keep_every_picture_in_order();
    void test_a_start_on_a_key_frame();
    void test_a_start_before_the_first_recorded_frame();
    void test_windows_join_up_with_sound_in_step();
    void test_the_sound_between_two_windows();
    void test_an_encoder_that_holds_pictures_back();
    void test_a_gap_in_the_recording();
    void test_sound_that_cant_be_converted_costs_no_picture();
    void test_sound_after_the_cameras_clock_went_back();
    void test_the_codec_changes_on_the_way();
    void test_a_change_keeps_the_last_pictures_before_it();
    void test_a_piece_that_cant_be_decoded_costs_no_other();
    void test_a_streams_input_changes_on_the_way();
    void test_what_a_copied_export_holds();
    void test_a_converted_export_keeps_every_picture_at_its_time();
    void test_sound_that_begins_in_a_later_piece();
    void test_an_export_keeps_what_was_converted_around_a_piece_that_failed();
    void test_an_export_begins_with_its_first_picture();
    void test_an_export_goes_on_where_a_piece_failed_in_a_group_of_pictures();
};
