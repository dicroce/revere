#include "framework.h"

class test_r_plugin_store : public test_fixture
{
public:
    RTF_FIXTURE(test_r_plugin_store);
      TEST(test_r_plugin_store::test_nothing_before_open);
      TEST(test_r_plugin_store::test_states);
      TEST(test_r_plugin_store::test_unavailable_and_retry);
      TEST(test_r_plugin_store::test_other_release_refused);
      TEST(test_r_plugin_store::test_install_terms);
      TEST(test_r_plugin_store::test_install_refusals);
      TEST(test_r_plugin_store::test_one_install_at_a_time);
      TEST(test_r_plugin_store::test_failed_update_keeps_old_files);
      TEST(test_r_plugin_store::test_remove_and_undo);
      TEST(test_r_plugin_store::test_undo_keeps_disabled);
      TEST(test_r_plugin_store::test_install_over_pending_removal);
      TEST(test_r_plugin_store::test_removal_at_start);
      TEST(test_r_plugin_store::test_removal_through_a_symlink);
      TEST(test_r_plugin_store::test_removal_stays_in_the_plugins_folder);
      TEST(test_r_plugin_store::test_manifest_asks_for_more);
      TEST(test_r_plugin_store::test_manifest_setup_asks_for_more);
      TEST(test_r_plugin_store::test_manifest_setup_asks_for_more_limits);
      TEST(test_r_plugin_store::test_stale_previous_files);
      TEST(test_r_plugin_store::test_data_paths);
      TEST(test_r_plugin_store::test_auto_update);
      TEST(test_r_plugin_store::test_auto_update_waits);
      TEST(test_r_plugin_store::test_auto_update_backoff);
      TEST(test_r_plugin_store::test_auto_updating);
      TEST(test_r_plugin_store::test_legacy_terms);
      TEST(test_r_plugin_store::test_cloud_manifest_asks_for_more);
      TEST(test_r_plugin_store::test_catalog_update_asks_for_more);
      TEST(test_r_plugin_store::test_cloud_updates_by_itself);
      TEST(test_r_plugin_store::test_cloud_without_manifest_needs_a_signature);
      TEST(test_r_plugin_store::test_auto_update_retries_unknown);
    RTF_FIXTURE_END();

    virtual ~test_r_plugin_store() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_nothing_before_open();
    void test_states();
    void test_unavailable_and_retry();
    void test_other_release_refused();
    void test_install_terms();
    void test_install_refusals();
    void test_one_install_at_a_time();
    void test_failed_update_keeps_old_files();
    void test_remove_and_undo();
    void test_undo_keeps_disabled();
    void test_install_over_pending_removal();
    void test_removal_at_start();
    void test_removal_through_a_symlink();
    void test_removal_stays_in_the_plugins_folder();
    void test_manifest_asks_for_more();
    void test_manifest_setup_asks_for_more();
    void test_manifest_setup_asks_for_more_limits();
    void test_stale_previous_files();
    void test_data_paths();
    void test_auto_update();
    void test_auto_update_waits();
    void test_auto_update_backoff();
    void test_auto_updating();
    void test_legacy_terms();
    void test_cloud_manifest_asks_for_more();
    void test_catalog_update_asks_for_more();
    void test_cloud_updates_by_itself();
    void test_cloud_without_manifest_needs_a_signature();
    void test_auto_update_retries_unknown();
};
