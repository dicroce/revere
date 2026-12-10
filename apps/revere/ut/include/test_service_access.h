
#include "framework.h"

class test_service_access : public test_fixture
{
public:
    RTF_FIXTURE(test_service_access);
      TEST(test_service_access::test_the_mode_bits_that_apply);
      TEST(test_service_access::test_the_default_data_folder_is_reached);
      TEST(test_service_access::test_a_home_folder_closed_to_others_blocks_it);
      TEST(test_service_access::test_a_home_folder_open_to_others_or_its_group_lets_it_through);
      TEST(test_service_access::test_a_missing_folder_is_judged_by_the_one_above);
      TEST(test_service_access::test_the_program_must_be_runnable);
      TEST(test_service_access::test_a_file_on_the_way_is_no_folder);
      TEST(test_service_access::test_the_path_is_read_as_written);
      TEST(test_service_access::test_what_the_installer_says);
    RTF_FIXTURE_END();

    virtual ~test_service_access() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_the_mode_bits_that_apply();
    void test_the_default_data_folder_is_reached();
    void test_a_home_folder_closed_to_others_blocks_it();
    void test_a_home_folder_open_to_others_or_its_group_lets_it_through();
    void test_a_missing_folder_is_judged_by_the_one_above();
    void test_the_program_must_be_runnable();
    void test_a_file_on_the_way_is_no_folder();
    void test_the_path_is_read_as_written();
    void test_what_the_installer_says();
};
