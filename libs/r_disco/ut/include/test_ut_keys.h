
#include "framework.h"

// The credential key this test binary uses: one of its own, in a temporary directory.
class test_ut_keys : public test_fixture
{
public:
    RTF_FIXTURE(test_ut_keys);
      TEST(test_ut_keys::test_key_is_the_test_runs_own);
    RTF_FIXTURE_END();

    virtual ~test_ut_keys() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_key_is_the_test_runs_own();
};
