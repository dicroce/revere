#include "framework.h"

class test_plugin_setup_pane : public test_fixture
{
public:
    RTF_FIXTURE(test_plugin_setup_pane);
      TEST(test_plugin_setup_pane::test_reading_the_setup);
      TEST(test_plugin_setup_pane::test_values_and_options_from_the_state);
      TEST(test_plugin_setup_pane::test_group_items_and_typed_values);
      TEST(test_plugin_setup_pane::test_the_changes);
      TEST(test_plugin_setup_pane::test_a_switch_sends_at_once);
      TEST(test_plugin_setup_pane::test_a_typed_value_waits_for_save);
      TEST(test_plugin_setup_pane::test_a_refusal_says_why);
      TEST(test_plugin_setup_pane::test_an_action_that_asks_first);
      TEST(test_plugin_setup_pane::test_typed_again_after_sending_is_kept);
      TEST(test_plugin_setup_pane::test_a_secret_is_never_shown_from_the_state);
    RTF_FIXTURE_END();

    virtual ~test_plugin_setup_pane() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_reading_the_setup();
    void test_values_and_options_from_the_state();
    void test_group_items_and_typed_values();
    void test_the_changes();
    void test_a_switch_sends_at_once();
    void test_a_typed_value_waits_for_save();
    void test_a_refusal_says_why();
    void test_an_action_that_asks_first();
    void test_typed_again_after_sending_is_kept();
    void test_a_secret_is_never_shown_from_the_state();
};
