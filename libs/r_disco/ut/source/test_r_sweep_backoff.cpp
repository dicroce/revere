#include "test_r_sweep_backoff.h"
#include "r_disco/r_sweep_backoff.h"
#include <cstdint>
#include <vector>

using namespace r_disco;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_sweep_backoff);

static const int64_t MIN = 60 * 1000;

void test_r_sweep_backoff::test_waits_double_while_a_camera_stays_missing()
{
    // A pass a minute for three hours.
    r_sweep_backoff b;
    vector<int64_t> swept;
    for(int64_t m = 0; m <= 180; ++m)
        if(b.due({"a"}, m * MIN))
            swept.push_back(m);
    RTF_ASSERT(swept == (vector<int64_t>{0, 2, 6, 14, 30, 60, 90, 120, 150, 180}));
}

void test_r_sweep_backoff::test_a_new_missing_camera_sweeps_at_once()
{
    r_sweep_backoff b;
    RTF_ASSERT(!b.due({}, 0));
    RTF_ASSERT(b.due({"a"}, 0));
    RTF_ASSERT(!b.due({"a"}, MIN));
    RTF_ASSERT(b.due({"a", "b"}, MIN));
    RTF_ASSERT(!b.due({"a", "b"}, 2 * MIN));
}

void test_r_sweep_backoff::test_a_camera_that_comes_and_goes_is_remembered()
{
    r_sweep_backoff b;
    RTF_ASSERT(b.due({"a"}, 0));
    RTF_ASSERT(b.due({"a"}, 2 * MIN));   // the next wait: 4 minutes
    RTF_ASSERT(!b.due({}, 3 * MIN));     // found
    RTF_ASSERT(!b.due({"a"}, 4 * MIN));  // and gone again
    // Not missed for over 10 minutes: it starts over.
    const int64_t again = 15 * MIN;
    RTF_ASSERT(b.due({"a"}, again));
    // The wait after it is the first one again (8 minutes had it been remembered).
    RTF_ASSERT(!b.due({"a"}, again + r_sweep_backoff::FIRST_DELAY_MS - 1));
    RTF_ASSERT(b.due({"a"}, again + r_sweep_backoff::FIRST_DELAY_MS));
}
