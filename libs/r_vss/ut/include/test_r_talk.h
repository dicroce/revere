
#include "framework.h"

class test_r_talk : public test_fixture
{
public:
    RTF_FIXTURE(test_r_talk);
      TEST(test_r_talk::test_g711_matches_ffmpeg);
      TEST(test_r_talk::test_pick_backchannel_track);
      TEST(test_r_talk::test_encoder_pcm_to_pcmu);
      TEST(test_r_talk::test_encoder_opus_to_pcma);
      TEST(test_r_talk::test_encoder_refuses);
      TEST(test_r_talk::test_backchannel_session);
      TEST(test_r_talk::test_backchannel_none_or_refused);
      TEST(test_r_talk::test_backchannel_wrong_login);
      TEST(test_r_talk::test_backchannel_bounds_what_a_camera_sends);
      TEST(test_r_talk::test_backchannel_basic_only_when_asked);
      TEST(test_r_talk::test_capability_probe);
      TEST(test_r_talk::test_capability_is_kept_from_pairing);
      TEST(test_r_talk::test_camera_that_didnt_answer_is_asked_again);
      TEST(test_r_talk::test_camera_is_asked_within_the_probe_timeout);
      TEST(test_r_talk::test_talk_opens_on_audio_and_closes_idle);
      TEST(test_r_talk::test_one_talker_per_camera);
      TEST(test_r_talk::test_talk_cap);
      TEST(test_r_talk::test_talk_camera_unreachable);
      TEST(test_r_talk::test_talk_ends_when_the_camera_changes);
      TEST(test_r_talk::test_an_open_talk_ends_when_the_camera_may_not_be_contacted);
      TEST(test_r_talk::test_close_and_stop_dont_wait_on_the_camera);
      TEST(test_r_talk::test_talk_stats);
      TEST(test_r_talk::test_talk_logs_its_stats);
      TEST(test_r_talk::test_talk_stats_count_what_it_dropped);
      TEST(test_r_talk::test_talk_stats_count_what_was_left);
      TEST(test_r_talk::test_pacer_paces);
      TEST(test_r_talk::test_pacer_keeps_up_with_a_coarse_clock);
      TEST(test_r_talk::test_pacer_bounds_the_delay);
      TEST(test_r_talk::test_talk_closes_soon_when_nobody_speaks);
      TEST(test_r_talk::test_pacer_spurts);
      TEST(test_r_talk::test_talk_rtp_time_across_a_pause);
      TEST(test_r_talk::test_backchannel_packet_time);
      TEST(test_r_talk::test_talk_sends_at_the_pace_it_plays);
    RTF_FIXTURE_END();

    virtual ~test_r_talk() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_g711_matches_ffmpeg();
    void test_pick_backchannel_track();
    void test_encoder_pcm_to_pcmu();
    void test_encoder_opus_to_pcma();
    void test_encoder_refuses();
    void test_backchannel_session();
    void test_backchannel_none_or_refused();
    void test_backchannel_wrong_login();
    void test_backchannel_bounds_what_a_camera_sends();
    void test_backchannel_basic_only_when_asked();
    void test_capability_probe();
    void test_capability_is_kept_from_pairing();
    void test_camera_that_didnt_answer_is_asked_again();
    void test_camera_is_asked_within_the_probe_timeout();
    void test_talk_opens_on_audio_and_closes_idle();
    void test_one_talker_per_camera();
    void test_talk_cap();
    void test_talk_camera_unreachable();
    void test_talk_ends_when_the_camera_changes();
    void test_an_open_talk_ends_when_the_camera_may_not_be_contacted();
    void test_close_and_stop_dont_wait_on_the_camera();
    void test_talk_stats();
    void test_talk_logs_its_stats();
    void test_talk_stats_count_what_it_dropped();
    void test_talk_stats_count_what_was_left();
    void test_pacer_paces();
    void test_pacer_keeps_up_with_a_coarse_clock();
    void test_pacer_bounds_the_delay();
    void test_talk_closes_soon_when_nobody_speaks();
    void test_pacer_spurts();
    void test_talk_rtp_time_across_a_pause();
    void test_backchannel_packet_time();
    void test_talk_sends_at_the_pace_it_plays();
};
