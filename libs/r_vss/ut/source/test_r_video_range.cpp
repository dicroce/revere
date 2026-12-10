#include "test_r_video_range.h"
#include "r_vss/r_video_range.h"

using namespace r_vss;
using namespace std;
using namespace std::chrono;

REGISTER_TEST_FIXTURE(test_r_video_range);

static const system_clock::time_point T0 = system_clock::time_point(seconds(1765000000));

void test_r_video_range::test_a_short_range_is_served()
{
    // What the cloud plugin asks for: 6, 10 and 30 seconds.
    RTF_ASSERT(!video_range_too_long(T0, T0 + seconds(6)));
    RTF_ASSERT(!video_range_too_long(T0, T0 + seconds(10)));
    RTF_ASSERT(!video_range_too_long(T0, T0 + seconds(30)));
    // Up to the limit itself.
    RTF_ASSERT(!video_range_too_long(T0, T0 + VIDEO_RANGE_MAX));
    RTF_ASSERT(!video_range_too_long(T0, T0));
    // Backwards is some other check's business, however far.
    RTF_ASSERT(!video_range_too_long(T0, T0 - seconds(1)));
    RTF_ASSERT(!video_range_too_long(T0, T0 - hours(24)));
}

void test_r_video_range::test_a_long_range_is_refused()
{
    RTF_ASSERT(video_range_too_long(T0, T0 + VIDEO_RANGE_MAX + milliseconds(1)));
    RTF_ASSERT(video_range_too_long(T0, T0 + hours(1)));
    RTF_ASSERT(video_range_too_long(T0, T0 + hours(24 * 365)));
    RTF_ASSERT(video_range_too_long(system_clock::time_point(), T0));
    // The limit leaves the plugin's longest ask plenty of room.
    RTF_ASSERT(VIDEO_RANGE_MAX >= seconds(30) * 4);
}
