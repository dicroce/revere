#include "framework.h"

class test_r_network_watch : public test_fixture
{
public:
    RTF_FIXTURE(test_r_network_watch);
      TEST(test_r_network_watch::test_the_first_signature_is_not_a_change);
      TEST(test_r_network_watch::test_a_change_counts_once_it_has_held);
      TEST(test_r_network_watch::test_a_flap_is_not_a_change);
      TEST(test_r_network_watch::test_losing_and_regaining_the_network_are_changes);
      TEST(test_r_network_watch::test_polls_between_checks_do_not_look_at_the_network);
      TEST(test_r_network_watch::test_only_the_cameras_whose_address_went_are_dropped);
      TEST(test_r_network_watch::test_an_address_that_was_gone_counts_once_it_has_held);
      TEST(test_r_network_watch::test_a_vpn_or_a_second_adapter_ends_no_recording);
      TEST(test_r_network_watch::test_a_camera_behind_a_vpn);
      TEST(test_r_network_watch::test_a_change_right_after_the_start_counts);
      TEST(test_r_network_watch::test_without_video_any_other_way_counts);
      TEST(test_r_network_watch::test_a_way_that_came_after_the_start);
      TEST(test_r_network_watch::test_a_camera_known_only_by_name);
      TEST(test_r_network_watch::test_ways_are_looked_up_once_for_each_check);
      TEST(test_r_network_watch::test_the_address_a_stream_comes_from);
      TEST(test_r_network_watch::test_vpn_and_vm_links_are_not_the_cameras_network);
    RTF_FIXTURE_END();

    virtual ~test_r_network_watch() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_the_first_signature_is_not_a_change();
    void test_a_change_counts_once_it_has_held();
    void test_a_flap_is_not_a_change();
    void test_losing_and_regaining_the_network_are_changes();
    void test_polls_between_checks_do_not_look_at_the_network();
    void test_only_the_cameras_whose_address_went_are_dropped();
    void test_an_address_that_was_gone_counts_once_it_has_held();
    void test_a_vpn_or_a_second_adapter_ends_no_recording();
    void test_a_camera_behind_a_vpn();
    void test_a_change_right_after_the_start_counts();
    void test_without_video_any_other_way_counts();
    void test_a_way_that_came_after_the_start();
    void test_a_camera_known_only_by_name();
    void test_ways_are_looked_up_once_for_each_check();
    void test_the_address_a_stream_comes_from();
    void test_vpn_and_vm_links_are_not_the_cameras_network();
};
