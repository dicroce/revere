#include "framework.h"

class test_r_sweep_backoff : public test_fixture
{
public:
    RTF_FIXTURE(test_r_sweep_backoff);
      TEST(test_r_sweep_backoff::test_waits_double_while_a_camera_stays_missing);
      TEST(test_r_sweep_backoff::test_a_new_missing_camera_sweeps_at_once);
      TEST(test_r_sweep_backoff::test_a_camera_that_comes_and_goes_is_remembered);
    RTF_FIXTURE_END();

    virtual ~test_r_sweep_backoff() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_waits_double_while_a_camera_stays_missing();
    void test_a_new_missing_camera_sweeps_at_once();
    void test_a_camera_that_comes_and_goes_is_remembered();
};
