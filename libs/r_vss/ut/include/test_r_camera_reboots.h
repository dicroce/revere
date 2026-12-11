#include "framework.h"

class test_r_camera_reboots : public test_fixture
{
public:
    RTF_FIXTURE(test_r_camera_reboots);
      TEST(test_r_camera_reboots::test_auto_reboot_is_off_unless_turned_on_and_is_kept);
      TEST(test_r_camera_reboots::test_the_wait_doubles_while_video_doesnt_come_back);
      TEST(test_r_camera_reboots::test_a_pause_ends_with_video_or_turning_auto_off);
      TEST(test_r_camera_reboots::test_support_holds_for_the_login_it_was_found_with);
      TEST(test_r_camera_reboots::test_removed_cameras_are_forgotten_and_a_bad_file_is_a_fresh_start);
      TEST(test_r_camera_reboots::test_the_route_answers_as_the_cloud_plugin_expects);
      TEST(test_r_camera_reboots::test_a_reboot_needs_the_right_and_counts_toward_the_wait);
      TEST(test_r_camera_reboots::test_video_back_after_a_reboot_is_noticed);
      TEST(test_r_camera_reboots::test_the_background_asks_one_camera_at_a_time);
      TEST(test_r_camera_reboots::test_a_stuck_camera_is_rebooted_only_with_auto_on);
      TEST(test_r_camera_reboots::test_a_camera_is_stuck_only_while_nothing_else_explains_it);
      TEST(test_r_camera_reboots::test_auto_reboot_pauses_after_three_without_video);
    RTF_FIXTURE_END();

    virtual ~test_r_camera_reboots() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_auto_reboot_is_off_unless_turned_on_and_is_kept();
    void test_the_wait_doubles_while_video_doesnt_come_back();
    void test_a_pause_ends_with_video_or_turning_auto_off();
    void test_support_holds_for_the_login_it_was_found_with();
    void test_removed_cameras_are_forgotten_and_a_bad_file_is_a_fresh_start();
    void test_the_route_answers_as_the_cloud_plugin_expects();
    void test_a_reboot_needs_the_right_and_counts_toward_the_wait();
    void test_video_back_after_a_reboot_is_noticed();
    void test_the_background_asks_one_camera_at_a_time();
    void test_a_stuck_camera_is_rebooted_only_with_auto_on();
    void test_a_camera_is_stuck_only_while_nothing_else_explains_it();
    void test_auto_reboot_pauses_after_three_without_video();
};
