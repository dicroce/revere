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
      TEST(test_r_network_watch::test_only_the_cameras_whose_way_changed_are_dropped);
      TEST(test_r_network_watch::test_a_way_that_was_gone_counts_once_it_has_held);
      TEST(test_r_network_watch::test_a_new_stream_starts_over_the_way_there_is);
      TEST(test_r_network_watch::test_passes_between_checks_do_not_look_up_the_ways);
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
    void test_only_the_cameras_whose_way_changed_are_dropped();
    void test_a_way_that_was_gone_counts_once_it_has_held();
    void test_a_new_stream_starts_over_the_way_there_is();
    void test_passes_between_checks_do_not_look_up_the_ways();
    void test_the_address_a_stream_comes_from();
    void test_vpn_and_vm_links_are_not_the_cameras_network();
};
