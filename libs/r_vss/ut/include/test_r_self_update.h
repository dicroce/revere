#include "framework.h"

class test_r_self_update : public test_fixture
{
public:
    RTF_FIXTURE(test_r_self_update);
      TEST(test_r_self_update::test_install_kind);
      TEST(test_r_self_update::test_parse_manifest);
      TEST(test_r_self_update::test_parse_manifest_rejects);
      TEST(test_r_self_update::test_newest_release_after);
      TEST(test_r_self_update::test_check_offers_install);
      TEST(test_r_self_update::test_check_manual_and_none);
      TEST(test_r_self_update::test_check_refuses_bad_feed);
      TEST(test_r_self_update::test_download);
      TEST(test_r_self_update::test_swap_and_restore);
      TEST(test_r_self_update::test_updater_check_and_install);
      TEST(test_r_self_update::test_updater_refuses_bad_download);
      TEST(test_r_self_update::test_updater_skip_and_schedule);
      TEST(test_r_self_update::test_update_trial);
    RTF_FIXTURE_END();

    virtual ~test_r_self_update() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_install_kind();
    void test_parse_manifest();
    void test_parse_manifest_rejects();
    void test_newest_release_after();
    void test_check_offers_install();
    void test_check_manual_and_none();
    void test_check_refuses_bad_feed();
    void test_download();
    void test_swap_and_restore();
    void test_updater_check_and_install();
    void test_updater_refuses_bad_download();
    void test_updater_skip_and_schedule();
    void test_update_trial();
};
