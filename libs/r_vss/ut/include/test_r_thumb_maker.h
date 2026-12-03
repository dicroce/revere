#include "framework.h"

class test_r_thumb_maker : public test_fixture
{
public:
    RTF_FIXTURE(test_r_thumb_maker);
      TEST(test_r_thumb_maker::test_a_picture_a_camera_each_interval);
      TEST(test_r_thumb_maker::test_no_new_key_frame_no_picture);
      TEST(test_r_thumb_maker::test_a_camera_that_fails_waits_and_the_others_go_on);
      TEST(test_r_thumb_maker::test_a_camera_that_stops_recording_is_let_go);
      TEST(test_r_thumb_maker::test_a_strip_deleted_under_it_is_made_again);
      TEST(test_r_thumb_maker::test_a_strip_is_made_at_its_full_size_when_there_is_room);
      TEST(test_r_thumb_maker::test_no_strip_without_room_and_a_look_a_day);
      TEST(test_r_thumb_maker::test_no_strip_until_the_recordings_days_are_known);
      TEST(test_r_thumb_maker::test_it_starts_and_stops);
    RTF_FIXTURE_END();

    virtual ~test_r_thumb_maker() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_a_picture_a_camera_each_interval();
    void test_no_new_key_frame_no_picture();
    void test_a_camera_that_fails_waits_and_the_others_go_on();
    void test_a_camera_that_stops_recording_is_let_go();
    void test_a_strip_deleted_under_it_is_made_again();
    void test_a_strip_is_made_at_its_full_size_when_there_is_room();
    void test_no_strip_without_room_and_a_look_a_day();
    void test_no_strip_until_the_recordings_days_are_known();
    void test_it_starts_and_stops();
};
