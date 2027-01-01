#include "framework.h"

class test_r_export_jobs : public test_fixture
{
public:
    RTF_FIXTURE(test_r_export_jobs);
      TEST(test_r_export_jobs::test_a_download_can_be_asked_for_again);
      TEST(test_r_export_jobs::test_a_broken_off_download_outlives_the_next_export);
      TEST(test_r_export_jobs::test_somebodys_own_files_stay);
      TEST(test_r_export_jobs::test_a_file_nobody_downloaded_stays);
      TEST(test_r_export_jobs::test_a_file_of_the_same_name_later);
      TEST(test_r_export_jobs::test_nothing_is_left_after_a_restart);
      TEST(test_r_export_jobs::test_kept_files_go_when_the_disk_is_short);
      TEST(test_r_export_jobs::test_how_far_and_how_many);
    RTF_FIXTURE_END();

    virtual ~test_r_export_jobs() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_a_download_can_be_asked_for_again();
    void test_a_broken_off_download_outlives_the_next_export();
    void test_somebodys_own_files_stay();
    void test_a_file_nobody_downloaded_stays();
    void test_a_file_of_the_same_name_later();
    void test_nothing_is_left_after_a_restart();
    void test_kept_files_go_when_the_disk_is_short();
    void test_how_far_and_how_many();
};
