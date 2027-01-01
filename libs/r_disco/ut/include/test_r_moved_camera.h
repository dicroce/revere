#include "framework.h"

// An added camera that comes back at another address: it is recorded there.
class test_r_moved_camera : public test_fixture
{
public:
    RTF_FIXTURE(test_r_moved_camera);
      TEST(test_r_moved_camera::test_the_stream_addresses_move_with_the_camera);
      TEST(test_r_moved_camera::test_a_camera_that_does_not_answer_yet_is_asked_again);
      TEST(test_r_moved_camera::test_a_stream_address_that_names_another_host_is_asked_for);
      TEST(test_r_moved_camera::test_a_followed_camera_is_asked_once_at_the_end_of_the_pass);
      TEST(test_r_moved_camera::test_only_a_camera_at_its_own_address_is_asked);
      TEST(test_r_moved_camera::test_an_answer_keeps_what_was_changed_meanwhile);
      TEST(test_r_moved_camera::test_an_answer_that_no_longer_applies_is_not_used);
      TEST(test_r_moved_camera::test_a_removed_camera_isnt_asked_for_its_last_move);
      TEST(test_r_moved_camera::test_a_camera_is_asked_for_the_stream_it_is_recorded_from);
      TEST(test_r_moved_camera::test_a_camera_whose_video_arrives_gets_no_notice);
      TEST(test_r_moved_camera::test_the_profile_is_stored_with_its_stream_address);
      TEST(test_r_moved_camera::test_a_stop_waits_for_the_question_and_cuts_it_short);
      TEST(test_r_moved_camera::test_an_address_confirmed_during_the_check_is_not_held);
      TEST(test_r_moved_camera::test_a_followed_move_ends_the_hold_of_the_old_address);
      TEST(test_r_moved_camera::test_the_old_address_is_checked_while_a_move_waits);
      TEST(test_r_moved_camera::test_a_held_camera_is_not_one_to_contact);
      TEST(test_r_moved_camera::test_adding_a_camera_again_clears_its_alert);
    RTF_FIXTURE_END();

    virtual ~test_r_moved_camera() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_the_stream_addresses_move_with_the_camera();
    void test_a_camera_that_does_not_answer_yet_is_asked_again();
    void test_a_stream_address_that_names_another_host_is_asked_for();
    void test_a_followed_camera_is_asked_once_at_the_end_of_the_pass();
    void test_only_a_camera_at_its_own_address_is_asked();
    void test_an_answer_keeps_what_was_changed_meanwhile();
    void test_an_answer_that_no_longer_applies_is_not_used();
    void test_a_removed_camera_isnt_asked_for_its_last_move();
    void test_a_camera_is_asked_for_the_stream_it_is_recorded_from();
    void test_a_camera_whose_video_arrives_gets_no_notice();
    void test_the_profile_is_stored_with_its_stream_address();
    void test_a_stop_waits_for_the_question_and_cuts_it_short();
    void test_an_address_confirmed_during_the_check_is_not_held();
    void test_a_followed_move_ends_the_hold_of_the_old_address();
    void test_the_old_address_is_checked_while_a_move_waits();
    void test_a_held_camera_is_not_one_to_contact();
    void test_adding_a_camera_again_clears_its_alert();
};
