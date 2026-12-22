#include "framework.h"

class test_r_early_alerts : public test_fixture
{
public:
    RTF_FIXTURE(test_r_early_alerts);
      TEST(test_r_early_alerts::test_box_iou);
      TEST(test_r_early_alerts::test_floor_and_once_per_class);
      TEST(test_r_early_alerts::test_once_per_class_across_a_chain);
      TEST(test_r_early_alerts::test_look_interval);
      TEST(test_r_early_alerts::test_parked_car_anchor);
      TEST(test_r_early_alerts::test_parked_vehicle_left_out_of_the_record);
      TEST(test_r_early_alerts::test_jittery_leaf);
      TEST(test_r_early_alerts::test_doorstep_visitors);
      TEST(test_r_early_alerts::test_passer_by_is_no_anchor);
      TEST(test_r_early_alerts::test_anchor_lapses);
      TEST(test_r_early_alerts::test_anchor_cap);
      TEST(test_r_early_alerts::test_json_round_trip);
      TEST(test_r_early_alerts::test_probe_confirms);
      TEST(test_r_early_alerts::test_log_notes);
      TEST(test_r_early_alerts::test_small_parked_car);
      TEST(test_r_early_alerts::test_partly_hidden_vehicle_is_the_same_place);
      TEST(test_r_early_alerts::test_parked_vehicle_learnt_from_looks);
      TEST(test_r_early_alerts::test_parked_vehicle_missed_in_the_start_frame);
      TEST(test_r_early_alerts::test_vehicle_behind_a_mover);
      TEST(test_r_early_alerts::test_passing_vehicle_over_a_parked_one);
      TEST(test_r_early_alerts::test_frame_people_go_out_together);
      TEST(test_r_early_alerts::test_only_a_settled_end_is_learnt_from_at_a_stop);
      TEST(test_r_early_alerts::test_an_event_that_ends_on_its_start_frame);
    RTF_FIXTURE_END();

    virtual ~test_r_early_alerts() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_box_iou();
    void test_floor_and_once_per_class();
    void test_once_per_class_across_a_chain();
    void test_look_interval();
    void test_parked_car_anchor();
    void test_parked_vehicle_left_out_of_the_record();
    void test_jittery_leaf();
    void test_doorstep_visitors();
    void test_passer_by_is_no_anchor();
    void test_anchor_lapses();
    void test_anchor_cap();
    void test_json_round_trip();
    void test_probe_confirms();
    void test_log_notes();
    void test_small_parked_car();
    void test_partly_hidden_vehicle_is_the_same_place();
    void test_parked_vehicle_learnt_from_looks();
    void test_parked_vehicle_missed_in_the_start_frame();
    void test_vehicle_behind_a_mover();
    void test_passing_vehicle_over_a_parked_one();
    void test_frame_people_go_out_together();
    void test_only_a_settled_end_is_learnt_from_at_a_stop();
    void test_an_event_that_ends_on_its_start_frame();
};
