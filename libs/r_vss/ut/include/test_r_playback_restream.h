#include "framework.h"

class test_r_playback_restream : public test_fixture
{
public:
    RTF_FIXTURE(test_r_playback_restream);
      TEST(test_r_playback_restream::test_plays_with_no_camera_connected);
      TEST(test_r_playback_restream::test_plays_a_recording_that_starts_between_key_frames);
      TEST(test_r_playback_restream::test_plays_when_the_first_key_frame_comes_late);
      TEST(test_r_playback_restream::test_no_mount_without_a_key_frame);
      TEST(test_r_playback_restream::test_plays_to_the_end_of_its_range);
      TEST(test_r_playback_restream::test_mount_goes_with_its_session);
      TEST(test_r_playback_restream::test_newer_mount_stays);
      TEST(test_r_playback_restream::test_unplayed_mount_frees_its_mount_points);
      TEST(test_r_playback_restream::test_unused_mount_expires);
      TEST(test_r_playback_restream::test_nothing_recorded_mounts_nothing);
      TEST(test_r_playback_restream::test_playback_camera);
      TEST(test_r_playback_restream::test_server_end_closes_open_sessions);
      TEST(test_r_playback_restream::test_server_end_gives_up_on_a_stuck_session);
      TEST(test_r_playback_restream::test_reader_waits_past_the_present);
      TEST(test_r_playback_restream::test_plays_what_is_recorded_after_it_caught_up);
      TEST(test_r_playback_restream::test_next_window);
      TEST(test_r_playback_restream::test_reader_fetches_when_more_is_recorded);
    RTF_FIXTURE_END();

    virtual ~test_r_playback_restream() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_plays_with_no_camera_connected();
    void test_plays_a_recording_that_starts_between_key_frames();
    void test_plays_when_the_first_key_frame_comes_late();
    void test_no_mount_without_a_key_frame();
    void test_plays_to_the_end_of_its_range();
    void test_mount_goes_with_its_session();
    void test_newer_mount_stays();
    void test_unplayed_mount_frees_its_mount_points();
    void test_unused_mount_expires();
    void test_nothing_recorded_mounts_nothing();
    void test_playback_camera();
    void test_server_end_closes_open_sessions();
    void test_server_end_gives_up_on_a_stuck_session();
    void test_reader_waits_past_the_present();
    void test_plays_what_is_recorded_after_it_caught_up();
    void test_next_window();
    void test_reader_fetches_when_more_is_recorded();
};
