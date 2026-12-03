#include "framework.h"

class test_r_measure_slots : public test_fixture
{
public:
    RTF_FIXTURE(test_r_measure_slots);
      TEST(test_r_measure_slots::test_a_camera_is_measured_by_one_worker_at_a_time);
      TEST(test_r_measure_slots::test_only_one_of_many_workers_gets_a_camera);
    RTF_FIXTURE_END();

    virtual ~test_r_measure_slots() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_a_camera_is_measured_by_one_worker_at_a_time();
    void test_only_one_of_many_workers_gets_a_camera();
};
