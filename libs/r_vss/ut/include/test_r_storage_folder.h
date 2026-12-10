#include "framework.h"

class test_r_storage_folder : public test_fixture
{
public:
    RTF_FIXTURE(test_r_storage_folder);
      TEST(test_r_storage_folder::test_a_temp_folder_is_refused);
      TEST(test_r_storage_folder::test_a_folder_revere_can_write_in_is_taken);
      TEST(test_r_storage_folder::test_every_folder_it_cant_use_gets_one_answer);
      TEST(test_r_storage_folder::test_a_path_that_isnt_full_is_refused);
    RTF_FIXTURE_END();

    virtual ~test_r_storage_folder() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_a_temp_folder_is_refused();
    void test_a_folder_revere_can_write_in_is_taken();
    void test_every_folder_it_cant_use_gets_one_answer();
    void test_a_path_that_isnt_full_is_refused();
};
