#include "framework.h"

class test_r_video_range : public test_fixture
{
public:
    RTF_FIXTURE(test_r_video_range);
      TEST(test_r_video_range::test_a_short_range_is_served);
      TEST(test_r_video_range::test_a_long_range_is_refused);
    RTF_FIXTURE_END();

    virtual ~test_r_video_range() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_a_short_range_is_served();
    void test_a_long_range_is_refused();
};
