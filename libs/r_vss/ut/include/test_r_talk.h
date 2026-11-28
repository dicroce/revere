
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
      TEST(test_r_talk::test_capability_probe);
      TEST(test_r_talk::test_talk_opens_on_audio_and_closes_idle);
      TEST(test_r_talk::test_one_talker_per_camera);
      TEST(test_r_talk::test_talk_cap);
      TEST(test_r_talk::test_talk_camera_unreachable);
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
    void test_capability_probe();
    void test_talk_opens_on_audio_and_closes_idle();
    void test_one_talker_per_camera();
    void test_talk_cap();
    void test_talk_camera_unreachable();
};
