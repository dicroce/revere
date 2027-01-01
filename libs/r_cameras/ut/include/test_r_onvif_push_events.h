#include "framework.h"

// r_onvif_events with a camera that has no pull point: a fake ONVIF camera on loopback that takes Subscribe, Renew and
// Unsubscribe, and the test posts its Notify messages to the address it was given.
class test_r_onvif_push_events : public test_fixture
{
public:
    RTF_FIXTURE(test_r_onvif_push_events);
      TEST(test_r_onvif_push_events::test_push_when_the_camera_has_no_pull_point);
      TEST(test_r_onvif_push_events::test_push_when_pull_point_is_not_supported);
      TEST(test_r_onvif_push_events::test_pull_point_is_used_when_there_is_one);
      TEST(test_r_onvif_push_events::test_subscribe_not_supported);
      TEST(test_r_onvif_push_events::test_junk_notifications_are_dropped);
      TEST(test_r_onvif_push_events::test_the_subscription_is_renewed);
      TEST(test_r_onvif_push_events::test_a_camera_that_posts_to_the_root_and_grants_less);
      TEST(test_r_onvif_push_events::test_a_heartbeat_that_stops_resubscribes);
      TEST(test_r_onvif_push_events::test_a_camera_that_only_sends_changes_is_left_alone);
      TEST(test_r_onvif_push_events::test_a_heartbeat_keeps_it_subscribed);
      TEST(test_r_onvif_push_events::test_two_repeats_are_not_a_heartbeat);
      TEST(test_r_onvif_push_events::test_a_pull_point_is_dropped_however_the_session_ends);
      TEST(test_r_onvif_push_events::test_only_a_not_supported_answer_switches_to_push);
      TEST(test_r_onvif_push_events::test_push_stays_chosen_after_a_failure_and_the_subscription_is_dropped);
      TEST(test_r_onvif_push_events::test_a_long_pull_is_cut_short_by_a_stop);
      TEST(test_r_onvif_push_events::test_a_silent_stop_sends_nothing);
      TEST(test_r_onvif_push_events::test_a_stop_does_not_wait_for_a_camera_that_never_answers);
      TEST(test_r_onvif_push_events::test_a_camera_that_answers_pulls_at_once_is_not_asked_in_a_loop);
      TEST(test_r_onvif_push_events::test_one_failed_pull_keeps_the_subscription);
      TEST(test_r_onvif_push_events::test_two_failed_pulls_make_a_new_subscription);
      TEST(test_r_onvif_push_events::test_the_clock_is_read_again_when_asked);
      TEST(test_r_onvif_push_events::test_the_clock_is_read_hourly);
      TEST(test_r_onvif_push_events::test_answered_once_a_pull_comes_back);
      TEST(test_r_onvif_push_events::test_pulls_that_never_work_never_answer);
      TEST(test_r_onvif_push_events::test_push_is_answered_by_its_first_notification);
    RTF_FIXTURE_END();

    virtual ~test_r_onvif_push_events() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_push_when_the_camera_has_no_pull_point();
    void test_push_when_pull_point_is_not_supported();
    void test_pull_point_is_used_when_there_is_one();
    void test_subscribe_not_supported();
    void test_junk_notifications_are_dropped();
    void test_the_subscription_is_renewed();
    void test_a_camera_that_posts_to_the_root_and_grants_less();
    void test_a_heartbeat_that_stops_resubscribes();
    void test_a_camera_that_only_sends_changes_is_left_alone();
    void test_a_heartbeat_keeps_it_subscribed();
    void test_two_repeats_are_not_a_heartbeat();
    void test_a_pull_point_is_dropped_however_the_session_ends();
    void test_only_a_not_supported_answer_switches_to_push();
    void test_push_stays_chosen_after_a_failure_and_the_subscription_is_dropped();
    void test_a_long_pull_is_cut_short_by_a_stop();
    void test_a_silent_stop_sends_nothing();
    void test_a_stop_does_not_wait_for_a_camera_that_never_answers();
    void test_a_camera_that_answers_pulls_at_once_is_not_asked_in_a_loop();
    void test_one_failed_pull_keeps_the_subscription();
    void test_two_failed_pulls_make_a_new_subscription();
    void test_the_clock_is_read_again_when_asked();
    void test_the_clock_is_read_hourly();
    void test_answered_once_a_pull_comes_back();
    void test_pulls_that_never_work_never_answer();
    void test_push_is_answered_by_its_first_notification();
};
