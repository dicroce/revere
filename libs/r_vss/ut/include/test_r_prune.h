#include "framework.h"

class test_r_prune : public test_fixture
{
public:
    RTF_FIXTURE(test_r_prune);
      TEST(test_r_prune::test_frees_audio_older_than_the_oldest_video);
      TEST(test_r_prune::test_frees_long_audio_blocks_without_motion);
    RTF_FIXTURE_END();

    virtual ~test_r_prune() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_frees_audio_older_than_the_oldest_video();
    void test_frees_long_audio_blocks_without_motion();
};
