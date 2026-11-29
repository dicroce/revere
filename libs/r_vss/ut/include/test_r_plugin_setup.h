#include "framework.h"

class test_r_plugin_setup : public test_fixture
{
public:
    RTF_FIXTURE(test_r_plugin_setup);
      TEST(test_r_plugin_setup::test_parse);
      TEST(test_r_plugin_setup::test_parse_rejects);
      TEST(test_r_plugin_setup::test_versions);
      TEST(test_r_plugin_setup::test_manifest_setup);
      TEST(test_r_plugin_setup::test_mqtt_declaration);
      TEST(test_r_plugin_setup::test_change_shape);
      TEST(test_r_plugin_setup::test_change_scope);
      TEST(test_r_plugin_setup::test_change_remote);
      TEST(test_r_plugin_setup::test_change_values);
      TEST(test_r_plugin_setup::test_change_text_formats);
      TEST(test_r_plugin_setup::test_change_choices);
      TEST(test_r_plugin_setup::test_change_actions);
      TEST(test_r_plugin_setup::test_change_groups);
      TEST(test_r_plugin_setup::test_errors_never_hold_the_value);
    RTF_FIXTURE_END();

    virtual ~test_r_plugin_setup() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_parse();
    void test_parse_rejects();
    void test_versions();
    void test_manifest_setup();
    void test_mqtt_declaration();
    void test_change_shape();
    void test_change_scope();
    void test_change_remote();
    void test_change_values();
    void test_change_text_formats();
    void test_change_choices();
    void test_change_actions();
    void test_change_groups();
    void test_errors_never_hold_the_value();
};
