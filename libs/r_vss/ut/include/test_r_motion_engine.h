#include "framework.h"

class test_r_motion_engine : public test_fixture
{
public:
    RTF_FIXTURE(test_r_motion_engine);
      TEST(test_r_motion_engine::test_event_sink_interface);
      TEST(test_r_motion_engine::test_motion_component_filtering);
      TEST(test_r_motion_engine::test_null_storage_sink_interface);
      TEST(test_r_motion_engine::test_engine_lifecycle);
      TEST(test_r_motion_engine::test_factory_receives_work_item);
      TEST(test_r_motion_engine::test_real_frames_trigger_motion);
      TEST(test_r_motion_engine::test_probe_starts_event_on_first_frame);
      TEST(test_r_motion_engine::test_skips_to_newest_key_frame);
      TEST(test_r_motion_engine::test_other_stream_frame_rebuilds_context);
      TEST(test_r_motion_engine::test_same_stream_keeps_context);
      TEST(test_r_motion_engine::test_event_ends_when_its_state_is_reset);
      TEST(test_r_motion_engine::test_stop_ends_every_cameras_event);
      TEST(test_r_motion_engine::test_long_motion_is_a_chain_of_events);
    RTF_FIXTURE_END();

    virtual ~test_r_motion_engine() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_event_sink_interface();
    void test_motion_component_filtering();
    void test_null_storage_sink_interface();
    void test_engine_lifecycle();
    void test_factory_receives_work_item();
    void test_real_frames_trigger_motion();
    void test_probe_starts_event_on_first_frame();
    void test_skips_to_newest_key_frame();
    void test_other_stream_frame_rebuilds_context();
    void test_same_stream_keeps_context();
    void test_event_ends_when_its_state_is_reset();
    void test_stop_ends_every_cameras_event();
    void test_long_motion_is_a_chain_of_events();
};
