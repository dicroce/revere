#include "framework.h"

class test_r_erase_check : public test_fixture
{
public:
    RTF_FIXTURE(test_r_erase_check);
      TEST(test_r_erase_check::test_only_a_person);
      TEST(test_r_erase_check::test_appliance_agent);
      TEST(test_r_erase_check::test_caller_kind);
      TEST(test_r_erase_check::test_appliance_agent_token);
      TEST(test_r_erase_check::test_password_is_asked_again);
      TEST(test_r_erase_check::test_wrong_passwords_lock_the_address_out);
      TEST(test_r_erase_check::test_appliance_password);
      TEST(test_r_erase_check::test_refusals_in_words);
    RTF_FIXTURE_END();

    virtual ~test_r_erase_check() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_only_a_person();
    void test_appliance_agent();
    void test_caller_kind();
    void test_appliance_agent_token();
    void test_password_is_asked_again();
    void test_wrong_passwords_lock_the_address_out();
    void test_appliance_password();
    void test_refusals_in_words();
};
