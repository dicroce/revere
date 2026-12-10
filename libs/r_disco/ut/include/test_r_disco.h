
#include "framework.h"

class test_r_disco : public test_fixture
{
public:
    RTF_FIXTURE(test_r_disco);
      TEST(test_r_disco::test_r_disco_r_agent_basics);
      TEST(test_r_disco::test_camera_move_from);
      TEST(test_r_disco::test_mac_differs);
      TEST(test_r_disco::test_a_hold_is_kept_across_a_restart);
      TEST(test_r_disco::test_a_different_device_at_a_cameras_address_holds_it);
      TEST(test_r_disco::test_the_keeper_stops_or_never_starts_a_held_camera);
      TEST(test_r_disco::test_confirming_a_held_address_learns_the_mac_and_releases_it);
      TEST(test_r_disco::test_decide_camera_move);
      TEST(test_r_disco::test_hold_reason_for);
      TEST(test_r_disco::test_agent_reports_why_a_move_is_held);
      TEST(test_r_disco::test_agent_answer_camera_move);
      TEST(test_r_disco::test_agent_confirm_stores_the_mac_seen);
      TEST(test_r_disco::test_agent_holds_unverified_moves_unless_set_to_follow);
      TEST(test_r_disco::test_camera_move_policy_file);
      TEST(test_r_disco::test_agent_forget_drops_unconfirmed_address);
      TEST(test_r_disco::test_agent_notes_mac_of_an_unchanged_camera);
      TEST(test_r_disco::test_agent_holds_a_move_and_writes_nothing);
      TEST(test_r_disco::test_agent_follows_at_once_when_mac_matches);
      TEST(test_r_disco::test_agent_holds_when_mac_differs_unknown_or_none);
      TEST(test_r_disco::test_agent_confirm_and_dismiss);
      TEST(test_r_disco::test_agent_backfills_mac_at_stored_address);
      TEST(test_r_disco::test_db_upgrade_from_mac_at_version_8);
      TEST(test_r_disco::test_db_upgrade_from_device_info_at_version_8);
      TEST(test_r_disco::test_db_upgrade_repairs_a_missing_column);
      TEST(test_r_disco::test_db_upgrade_keeps_a_newer_version);
      TEST(test_r_disco::test_db_upgrade_twice);
      TEST(test_r_disco::test_db_upgrade_keeps_substreams_unused_where_the_switch_was_off);
      TEST(test_r_disco::test_db_upgrade_keeps_substreams_where_the_switch_was_on);
      TEST(test_r_disco::test_db_upgrade_from_version_7);
      TEST(test_r_disco::test_startup_logs_the_database);
      TEST(test_r_disco::test_database_is_held_open);
      TEST(test_r_disco::test_failed_writes_are_logged);
      TEST(test_r_disco::test_quote_in_a_discovered_name);
      TEST(test_r_disco::test_sql_in_a_discovered_name);
      TEST(test_r_disco::test_sql_in_a_camera_id);
      TEST(test_r_disco::test_saved_camera_round_trips);
      TEST(test_r_disco::test_substream_saved_and_loaded);
      TEST(test_r_disco::test_camera_kind);
      TEST(test_r_disco::test_camera_kind_saved_and_loaded);
      TEST(test_r_disco::test_talk_capability_saved_and_loaded);
      TEST(test_r_disco::test_db_upgrade_existing_camera_has_no_kind);
      TEST(test_r_disco::test_press_source_saved_and_loaded);
      TEST(test_r_disco::test_db_upgrade_adds_press_source);
      TEST(test_r_disco::test_db_upgrade_from_13_adds_record_from);
      TEST(test_r_disco::test_db_upgrade_existing_camera_has_no_substream);
      TEST(test_r_disco::test_discovery_does_not_rename_an_added_camera);
      TEST(test_r_disco::test_discovered_cameras_are_limited);
    RTF_FIXTURE_END();

    virtual ~test_r_disco() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_r_disco_r_agent_basics();
    void test_camera_move_from();
    void test_mac_differs();
    void test_a_hold_is_kept_across_a_restart();
    void test_a_different_device_at_a_cameras_address_holds_it();
    void test_the_keeper_stops_or_never_starts_a_held_camera();
    void test_confirming_a_held_address_learns_the_mac_and_releases_it();
    void test_decide_camera_move();
    void test_hold_reason_for();
    void test_agent_reports_why_a_move_is_held();
    void test_agent_answer_camera_move();
    void test_agent_confirm_stores_the_mac_seen();
    void test_agent_holds_unverified_moves_unless_set_to_follow();
    void test_camera_move_policy_file();
    void test_agent_forget_drops_unconfirmed_address();
    void test_agent_notes_mac_of_an_unchanged_camera();
    void test_agent_holds_a_move_and_writes_nothing();
    void test_agent_follows_at_once_when_mac_matches();
    void test_agent_holds_when_mac_differs_unknown_or_none();
    void test_agent_confirm_and_dismiss();
    void test_agent_backfills_mac_at_stored_address();
    void test_db_upgrade_from_mac_at_version_8();
    void test_db_upgrade_from_device_info_at_version_8();
    void test_db_upgrade_repairs_a_missing_column();
    void test_db_upgrade_keeps_a_newer_version();
    void test_db_upgrade_twice();
    void test_db_upgrade_keeps_substreams_unused_where_the_switch_was_off();
    void test_db_upgrade_keeps_substreams_where_the_switch_was_on();
    void test_db_upgrade_from_version_7();
    void test_startup_logs_the_database();
    void test_database_is_held_open();
    void test_failed_writes_are_logged();
    void test_quote_in_a_discovered_name();
    void test_sql_in_a_discovered_name();
    void test_sql_in_a_camera_id();
    void test_saved_camera_round_trips();
    void test_substream_saved_and_loaded();
    void test_camera_kind();
    void test_camera_kind_saved_and_loaded();
    void test_talk_capability_saved_and_loaded();
    void test_db_upgrade_existing_camera_has_no_kind();
    void test_press_source_saved_and_loaded();
    void test_db_upgrade_adds_press_source();
    void test_db_upgrade_from_13_adds_record_from();
    void test_db_upgrade_existing_camera_has_no_substream();
    void test_discovery_does_not_rename_an_added_camera();
    void test_discovered_cameras_are_limited();
};
