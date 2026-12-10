#include "framework.h"
#include <string>

class test_r_system_plugin_frames : public test_fixture
{
public:
    RTF_FIXTURE(test_r_system_plugin_frames);
      TEST(test_r_system_plugin_frames::test_a_plugin_gets_the_host_functions);
      TEST(test_r_system_plugin_frames::test_a_plugin_publishes_its_state);
      TEST(test_r_system_plugin_frames::test_only_the_cloud_plugin_reads_the_states);
      TEST(test_r_system_plugin_frames::test_a_plugin_action_is_queued_for_the_ui_thread);
      TEST(test_r_system_plugin_frames::test_an_action_through_plugin_action_says_it_came_from_remote);
      TEST(test_r_system_plugin_frames::test_set_plugin_state_does_not_ask_the_plugin_whether_it_is_enabled);
      TEST(test_r_system_plugin_frames::test_a_disabled_or_stopped_plugin_has_no_state);
      TEST(test_r_system_plugin_frames::test_a_plugin_reads_revere_pressure);
      TEST(test_r_system_plugin_frames::test_pressure_without_a_frame_source);
      TEST(test_r_system_plugin_frames::test_a_plugin_reads_a_cameras_frames);
      TEST(test_r_system_plugin_frames::test_an_older_r_frame_is_not_overrun);
      TEST(test_r_system_plugin_frames::test_unknown_cameras_streams_and_media);
      TEST(test_r_system_plugin_frames::test_stopping_closes_what_a_plugin_left);
      TEST(test_r_system_plugin_frames::test_a_plugin_talks_through_the_host);
      TEST(test_r_system_plugin_frames::test_without_a_frame_source_no_functions);
      TEST(test_r_system_plugin_frames::test_a_small_bound_still_fits_a_key_frame);
      TEST(test_r_system_plugin_frames::test_at_most_16_feeds_a_plugin);
      TEST(test_r_system_plugin_frames::test_unsubscribe_wakes_a_waiting_reader);
      TEST(test_r_system_plugin_frames::test_an_old_handle_reads_as_closed);
      TEST(test_r_system_plugin_frames::test_concurrent_subscribes_keep_the_cap);
      TEST(test_r_system_plugin_frames::test_unsubscribe_races_a_reading_thread);
      TEST(test_r_system_plugin_frames::test_a_plugin_starts_at_the_newest_key_frame);
      TEST(test_r_system_plugin_frames::test_a_stuck_plugin_is_cut_off_from_the_host);
    RTF_FIXTURE_END();

    virtual ~test_r_system_plugin_frames() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_a_plugin_gets_the_host_functions();
    void test_a_plugin_publishes_its_state();
    void test_only_the_cloud_plugin_reads_the_states();
    void test_a_plugin_action_is_queued_for_the_ui_thread();
    void test_an_action_through_plugin_action_says_it_came_from_remote();
    void test_set_plugin_state_does_not_ask_the_plugin_whether_it_is_enabled();
    void test_a_disabled_or_stopped_plugin_has_no_state();
    void test_a_plugin_reads_revere_pressure();
    void test_pressure_without_a_frame_source();
    void test_a_plugin_reads_a_cameras_frames();
    void test_an_older_r_frame_is_not_overrun();
    void test_unknown_cameras_streams_and_media();
    void test_stopping_closes_what_a_plugin_left();
    void test_a_plugin_talks_through_the_host();
    void test_without_a_frame_source_no_functions();
    void test_a_small_bound_still_fits_a_key_frame();
    void test_at_most_16_feeds_a_plugin();
    void test_unsubscribe_wakes_a_waiting_reader();
    void test_an_old_handle_reads_as_closed();
    void test_concurrent_subscribes_keep_the_cap();
    void test_unsubscribe_races_a_reading_thread();
    void test_a_plugin_starts_at_the_newest_key_frame();
    void test_a_stuck_plugin_is_cut_off_from_the_host();

private:
    std::string _top;
};
