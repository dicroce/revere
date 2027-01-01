#include "framework.h"

class test_settings_page : public test_fixture
{
public:
    RTF_FIXTURE(test_settings_page);
      TEST(test_settings_page::test_switches_change_at_once);
      TEST(test_settings_page::test_the_switch_takes_the_half_clicked);
      TEST(test_settings_page::test_login_that_fails);
      TEST(test_settings_page::test_awake_not_available);
      TEST(test_settings_page::test_network_without_a_password);
      TEST(test_settings_page::test_network_cancelled);
      TEST(test_settings_page::test_network_failed_and_tried_again);
      TEST(test_settings_page::test_password_needs_both_fields);
      TEST(test_settings_page::test_password_removed_after_asking);
      TEST(test_settings_page::test_password_not_saved);
      TEST(test_settings_page::test_escape_goes_one_step_back);
      TEST(test_settings_page::test_leaving_forgets_what_was_typed);
      TEST(test_settings_page::test_load_words);
      TEST(test_settings_page::test_things_line_up);
      TEST(test_settings_page::test_every_size_draws);
      TEST(test_settings_page::test_long_names_stay_off_the_switch);
    RTF_FIXTURE_END();

    virtual ~test_settings_page() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_switches_change_at_once();
    void test_the_switch_takes_the_half_clicked();
    void test_login_that_fails();
    void test_awake_not_available();
    void test_network_without_a_password();
    void test_network_cancelled();
    void test_network_failed_and_tried_again();
    void test_password_needs_both_fields();
    void test_password_removed_after_asking();
    void test_password_not_saved();
    void test_escape_goes_one_step_back();
    void test_leaving_forgets_what_was_typed();
    void test_load_words();
    void test_things_line_up();
    void test_every_size_draws();
    void test_long_names_stay_off_the_switch();
};
