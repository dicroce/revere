#include "framework.h"

class test_r_substream_setup : public test_fixture
{
public:
    RTF_FIXTURE(test_r_substream_setup);
      TEST(test_r_substream_setup::test_a_change_asks_for_something_it_can_do);
      TEST(test_r_substream_setup::test_turning_it_off_goes_back_to_the_main_stream);
      TEST(test_r_substream_setup::test_turning_it_on_sets_it_up_unless_it_works);
      TEST(test_r_substream_setup::test_recording_from_it_sets_it_up_first);
      TEST(test_r_substream_setup::test_a_camera_added_by_address_has_none_to_set_up);
      TEST(test_r_substream_setup::test_a_setup_reads_as_pending_then_as_what_it_found);
      TEST(test_r_substream_setup::test_a_setup_that_finds_none_leaves_the_main_stream);
      TEST(test_r_substream_setup::test_one_setup_at_a_time_for_a_camera);
      TEST(test_r_substream_setup::test_a_setup_keeps_what_was_saved_meanwhile);
      TEST(test_r_substream_setup::test_a_recorder_that_stops_saves_and_restarts_nothing);
      TEST(test_r_substream_setup::test_a_change_is_stored_without_holding_up_the_camera_list);
      TEST(test_r_substream_setup::test_motion_in_it_needs_it_on);
      TEST(test_r_substream_setup::test_a_saved_change_reads_as_restarting_for_a_while);
      TEST(test_r_substream_setup::test_an_unknown_camera);
      TEST(test_r_substream_setup::test_a_camera_whose_address_another_device_has);
    RTF_FIXTURE_END();

    virtual ~test_r_substream_setup() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_a_change_asks_for_something_it_can_do();
    void test_turning_it_off_goes_back_to_the_main_stream();
    void test_turning_it_on_sets_it_up_unless_it_works();
    void test_recording_from_it_sets_it_up_first();
    void test_a_camera_added_by_address_has_none_to_set_up();
    void test_a_setup_reads_as_pending_then_as_what_it_found();
    void test_a_setup_that_finds_none_leaves_the_main_stream();
    void test_one_setup_at_a_time_for_a_camera();
    void test_a_setup_keeps_what_was_saved_meanwhile();
    void test_a_recorder_that_stops_saves_and_restarts_nothing();
    void test_a_change_is_stored_without_holding_up_the_camera_list();
    void test_motion_in_it_needs_it_on();
    void test_a_saved_change_reads_as_restarting_for_a_while();
    void test_an_unknown_camera();
    void test_a_camera_whose_address_another_device_has();
};
