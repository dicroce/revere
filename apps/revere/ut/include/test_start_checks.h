#include "framework.h"

class test_start_checks : public test_fixture
{
public:
    RTF_FIXTURE(test_start_checks);
      TEST(test_start_checks::test_a_data_dir_that_can_be_made_is_made);
      TEST(test_start_checks::test_a_new_data_dir_is_its_users_alone);
      TEST(test_start_checks::test_a_data_dir_that_cant_be_made_says_why);
      TEST(test_start_checks::test_a_data_dir_that_cant_be_written_says_why);
      TEST(test_start_checks::test_a_taken_web_port_says_so_and_a_free_one_doesnt);
    RTF_FIXTURE_END();

    virtual ~test_start_checks() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_a_data_dir_that_can_be_made_is_made();
    void test_a_new_data_dir_is_its_users_alone();
    void test_a_data_dir_that_cant_be_made_says_why();
    void test_a_data_dir_that_cant_be_written_says_why();
    void test_a_taken_web_port_says_so_and_a_free_one_doesnt();
};
