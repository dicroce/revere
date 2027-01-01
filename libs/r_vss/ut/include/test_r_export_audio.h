#include "framework.h"

class test_r_export_audio : public test_fixture
{
public:
    RTF_FIXTURE(test_r_export_audio);
      TEST(test_r_export_audio::test_container_holds);
      TEST(test_r_export_audio::test_g711_in_mp4_becomes_aac);
      TEST(test_r_export_audio::test_copied_where_the_container_holds_it);
      TEST(test_r_export_audio::test_copied_aac_says_how_to_decode_it);
      TEST(test_r_export_audio::test_dropped_with_why);
      TEST(test_r_export_audio::test_audio_after_a_gap_keeps_its_time);
      TEST(test_r_export_audio::test_audio_after_the_cameras_clock_went_back);
      TEST(test_r_export_audio::test_a_pause_in_a_mov_is_silence);
      TEST(test_r_export_audio::test_a_mov_without_a_pause_is_copied_byte_for_byte);
      TEST(test_r_export_audio::test_many_short_breaks_in_a_mov);
      TEST(test_r_export_audio::test_silence_goes_with_the_picture);
      TEST(test_r_export_audio::test_sound_that_begins_later);
    RTF_FIXTURE_END();

    virtual ~test_r_export_audio() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_container_holds();
    void test_g711_in_mp4_becomes_aac();
    void test_copied_where_the_container_holds_it();
    void test_copied_aac_says_how_to_decode_it();
    void test_dropped_with_why();
    void test_audio_after_a_gap_keeps_its_time();
    void test_audio_after_the_cameras_clock_went_back();
    void test_a_pause_in_a_mov_is_silence();
    void test_a_mov_without_a_pause_is_copied_byte_for_byte();
    void test_many_short_breaks_in_a_mov();
    void test_silence_goes_with_the_picture();
    void test_sound_that_begins_later();
};
