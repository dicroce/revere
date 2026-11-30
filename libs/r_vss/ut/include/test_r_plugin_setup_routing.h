#include "framework.h"
#include <string>

class test_r_plugin_setup_routing : public test_fixture
{
public:
    RTF_FIXTURE(test_r_plugin_setup_routing);
      TEST(test_r_plugin_setup_routing::test_a_change_from_this_recorder_is_checked_and_queued);
      TEST(test_r_plugin_setup_routing::test_a_change_from_the_cloud_says_so_and_keeps_to_remote);
      TEST(test_r_plugin_setup_routing::test_what_a_change_is_refused_for);
      TEST(test_r_plugin_setup_routing::test_older_actions_still_pass);
      TEST(test_r_plugin_setup_routing::test_changes_are_rate_limited);
      TEST(test_r_plugin_setup_routing::test_refused_changes_count_toward_the_rate);
      TEST(test_r_plugin_setup_routing::test_no_value_reaches_the_log);
      TEST(test_r_plugin_setup_routing::test_a_malformed_setup_is_not_loaded);
      TEST(test_r_plugin_setup_routing::test_get_plugin_setup);
      TEST(test_r_plugin_setup_routing::test_another_setup_major_is_kept_but_changes_are_refused);
      TEST(test_r_plugin_setup_routing::test_the_web_routes);
    RTF_FIXTURE_END();

    virtual ~test_r_plugin_setup_routing() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_a_change_from_this_recorder_is_checked_and_queued();
    void test_a_change_from_the_cloud_says_so_and_keeps_to_remote();
    void test_what_a_change_is_refused_for();
    void test_older_actions_still_pass();
    void test_changes_are_rate_limited();
    void test_refused_changes_count_toward_the_rate();
    void test_no_value_reaches_the_log();
    void test_a_malformed_setup_is_not_loaded();
    void test_get_plugin_setup();
    void test_another_setup_major_is_kept_but_changes_are_refused();
    void test_the_web_routes();

private:
    std::string _top;
};
