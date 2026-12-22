#include "framework.h"

class test_r_recording_access : public test_fixture
{
public:
    RTF_FIXTURE(test_r_recording_access);
      TEST(test_r_recording_access::test_a_folder_of_recordings_becomes_private);
      TEST(test_r_recording_access::test_new_files_and_open_ones_are_private_too);
      TEST(test_r_recording_access::test_other_things_in_the_folder_are_left_alone);
      TEST(test_r_recording_access::test_names_in_any_language);
      TEST(test_r_recording_access::test_a_folder_shared_on_purpose_is_left_and_said);
      TEST(test_r_recording_access::test_a_group_with_the_owners_name_keeps_its_access);
      TEST(test_r_recording_access::test_a_folder_everyone_may_change_is_said);
      TEST(test_r_recording_access::test_recordings_in_another_accounts_folder);
      TEST(test_r_recording_access::test_an_account_this_computer_doesnt_know);
      TEST(test_r_recording_access::test_a_disk_that_keeps_no_permissions_is_said);
      TEST(test_r_recording_access::test_nothing_is_said_when_nobody_else_can_get_there);
      TEST(test_r_recording_access::test_whom_an_access_list_names);
      TEST(test_r_recording_access::test_a_copied_recording_is_private_from_the_start);
      TEST(test_r_recording_access::test_which_folders_are_looked_after);
    RTF_FIXTURE_END();

    virtual ~test_r_recording_access() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_a_folder_of_recordings_becomes_private();
    void test_new_files_and_open_ones_are_private_too();
    void test_other_things_in_the_folder_are_left_alone();
    void test_names_in_any_language();
    void test_a_folder_shared_on_purpose_is_left_and_said();
    void test_a_group_with_the_owners_name_keeps_its_access();
    void test_a_folder_everyone_may_change_is_said();
    void test_recordings_in_another_accounts_folder();
    void test_an_account_this_computer_doesnt_know();
    void test_a_disk_that_keeps_no_permissions_is_said();
    void test_nothing_is_said_when_nobody_else_can_get_there();
    void test_whom_an_access_list_names();
    void test_a_copied_recording_is_private_from_the_start();
    void test_which_folders_are_looked_after();
};
