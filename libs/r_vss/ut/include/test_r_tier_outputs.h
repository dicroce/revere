
#include "framework.h"

class test_r_tier_outputs : public test_fixture
{
public:
    RTF_FIXTURE(test_r_tier_outputs);
      TEST(test_r_tier_outputs::test_camera_report_keeps_the_cameras_word);
      TEST(test_r_tier_outputs::test_camera_report_has_no_box);
      TEST(test_r_tier_outputs::test_analytics_json_leaves_out_a_reports_box);
      TEST(test_r_tier_outputs::test_plugins_get_a_report_with_no_box);
      TEST(test_r_tier_outputs::test_leaving_tier_1_closes_an_open_mog2_window);
      TEST(test_r_tier_outputs::test_pass_parked_car);
      TEST(test_r_tier_outputs::test_pass_learns_once_per_chain);
      TEST(test_r_tier_outputs::test_a_sessions_finds_are_all_kept_for_its_end);
      TEST(test_r_tier_outputs::test_pass_part_of_parked_vehicle);
      TEST(test_r_tier_outputs::test_pass_truck_behind_a_cat);
      TEST(test_r_tier_outputs::test_pass_passing_vehicle_over_a_parked_one);
    RTF_FIXTURE_END();

    virtual ~test_r_tier_outputs() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_camera_report_keeps_the_cameras_word();
    void test_camera_report_has_no_box();
    void test_analytics_json_leaves_out_a_reports_box();
    void test_plugins_get_a_report_with_no_box();
    void test_leaving_tier_1_closes_an_open_mog2_window();
    void test_pass_parked_car();
    void test_pass_learns_once_per_chain();
    void test_a_sessions_finds_are_all_kept_for_its_end();
    void test_pass_part_of_parked_vehicle();
    void test_pass_truck_behind_a_cat();
    void test_pass_passing_vehicle_over_a_parked_one();
};
