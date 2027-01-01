#include "framework.h"

class test_r_storage_folder : public test_fixture
{
public:
    RTF_FIXTURE(test_r_storage_folder);
      TEST(test_r_storage_folder::test_a_temp_folder_is_refused);
      TEST(test_r_storage_folder::test_a_folder_revere_can_write_in_is_taken);
      TEST(test_r_storage_folder::test_the_top_of_a_drive_is_a_folder);
      TEST(test_r_storage_folder::test_every_folder_it_cant_use_gets_one_answer);
      TEST(test_r_storage_folder::test_a_path_that_isnt_full_is_refused);
      TEST(test_r_storage_folder::test_a_service_says_why_a_home_folder_cant_be_used);
      TEST(test_r_storage_folder::test_which_paths_are_in_a_home_folder);
      TEST(test_r_storage_folder::test_a_service_says_why_a_desktop_mounted_disk_cant_be_used);
      TEST(test_r_storage_folder::test_only_revere_service_counts_as_the_service);
    RTF_FIXTURE_END();

    virtual ~test_r_storage_folder() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_a_temp_folder_is_refused();
    void test_a_folder_revere_can_write_in_is_taken();
    void test_the_top_of_a_drive_is_a_folder();
    void test_every_folder_it_cant_use_gets_one_answer();
    void test_a_path_that_isnt_full_is_refused();
    void test_a_service_says_why_a_home_folder_cant_be_used();
    void test_which_paths_are_in_a_home_folder();
    void test_a_service_says_why_a_desktop_mounted_disk_cant_be_used();
    void test_only_revere_service_counts_as_the_service();
};
