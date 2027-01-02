#include "framework.h"

class test_r_prune : public test_fixture
{
public:
    RTF_FIXTURE(test_r_prune);
      TEST(test_r_prune::test_frees_audio_older_than_the_oldest_video);
      TEST(test_r_prune::test_frees_long_audio_blocks_without_motion);
      TEST(test_r_prune::test_nothing_goes_while_motion_cant_be_read);
      TEST(test_r_prune::test_it_stops_and_goes_on_in_the_middle);
      TEST(test_r_prune::test_video_from_before_the_motion_file_stays);
      TEST(test_r_prune::test_a_motion_file_that_doesnt_say_since_when);
      TEST(test_r_prune::test_nothing_goes_without_motion_detection);
      TEST(test_r_prune::test_nothing_goes_while_a_camera_is_held);
      TEST(test_r_prune::test_known_motion);
    RTF_FIXTURE_END();

    virtual ~test_r_prune() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_frees_audio_older_than_the_oldest_video();
    void test_frees_long_audio_blocks_without_motion();
    void test_nothing_goes_while_motion_cant_be_read();
    void test_it_stops_and_goes_on_in_the_middle();
    void test_video_from_before_the_motion_file_stays();
    void test_a_motion_file_that_doesnt_say_since_when();
    void test_nothing_goes_without_motion_detection();
    void test_nothing_goes_while_a_camera_is_held();
    void test_known_motion();
};
