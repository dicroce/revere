#include "framework.h"

class test_r_tier_controller : public test_fixture
{
public:
    RTF_FIXTURE(test_r_tier_controller);
      TEST(test_r_tier_controller::test_no_subscription_stays_tier_1);
      TEST(test_r_tier_controller::test_matching_motion_moves_to_tier_3);
      TEST(test_r_tier_controller::test_matching_person_moves_to_tier_2);
      TEST(test_r_tier_controller::test_missed_events_stay_tier_1);
      TEST(test_r_tier_controller::test_waits_for_stable_subscription);
      TEST(test_r_tier_controller::test_down_falls_back_and_returns);
      TEST(test_r_tier_controller::test_silence_checks_again);
      TEST(test_r_tier_controller::test_outage_events_not_counted);
      TEST(test_r_tier_controller::test_unconfirmed_events_ignored);
      TEST(test_r_tier_controller::test_tier_3_earns_tier_2);
      TEST(test_r_tier_controller::test_restore);
      TEST(test_r_tier_controller::test_restore_switches_once_when_subscribed);
      TEST(test_r_tier_controller::test_restore_without_subscription_stays_tier_1);
      TEST(test_r_tier_controller::test_restore_waits_for_the_subscription_to_answer);
      TEST(test_r_tier_controller::test_restore_drop_on_trial_falls_back_at_once);
      TEST(test_r_tier_controller::test_restore_after_trial_waits_out_a_drop);
      TEST(test_r_tier_controller::test_restore_first_answer_is_an_event);
      TEST(test_r_tier_controller::test_a_change_waits_for_mog2s_window);
      TEST(test_r_tier_controller::test_constant_motion_holds_a_change_for_hold_ms);
      TEST(test_r_tier_controller::test_events_down_fall_back_mid_motion);
      TEST(test_r_tier_controller::test_forced_tiers);
      TEST(test_r_tier_controller::test_status_without_detector);
      TEST(test_r_tier_controller::test_camera_reports_are_not_yolo);
      TEST(test_r_tier_controller::test_unavailable_events_say_so);
      TEST(test_r_tier_controller::test_a_doorbell_stays_on_tier_3);
    RTF_FIXTURE_END();

    virtual ~test_r_tier_controller() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_no_subscription_stays_tier_1();
    void test_matching_motion_moves_to_tier_3();
    void test_matching_person_moves_to_tier_2();
    void test_missed_events_stay_tier_1();
    void test_waits_for_stable_subscription();
    void test_down_falls_back_and_returns();
    void test_silence_checks_again();
    void test_outage_events_not_counted();
    void test_unconfirmed_events_ignored();
    void test_tier_3_earns_tier_2();
    void test_restore();
    void test_restore_switches_once_when_subscribed();
    void test_restore_without_subscription_stays_tier_1();
    void test_restore_waits_for_the_subscription_to_answer();
    void test_restore_drop_on_trial_falls_back_at_once();
    void test_restore_after_trial_waits_out_a_drop();
    void test_restore_first_answer_is_an_event();
    void test_a_change_waits_for_mog2s_window();
    void test_constant_motion_holds_a_change_for_hold_ms();
    void test_events_down_fall_back_mid_motion();
    void test_forced_tiers();
    void test_status_without_detector();
    void test_camera_reports_are_not_yolo();
    void test_unavailable_events_say_so();
    void test_a_doorbell_stays_on_tier_3();
};
