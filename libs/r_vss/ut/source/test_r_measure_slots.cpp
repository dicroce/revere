#include "test_r_measure_slots.h"
#include "r_vss/r_measure_slots.h"
#include <atomic>
#include <thread>
#include <vector>

using namespace r_vss;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_measure_slots);

void test_r_measure_slots::test_a_camera_is_measured_by_one_worker_at_a_time()
{
    r_measure_slots slots;
    RTF_ASSERT(slots.claim("cam1"));
    RTF_ASSERT(!slots.claim("cam1"));      // a second job for the same camera waits
    RTF_ASSERT(slots.claim("cam2"));       // another camera is measured at the same time
    slots.release("cam1");
    RTF_ASSERT(slots.claim("cam1"));       // free again once the first is done
    slots.release("nobody");               // releasing a camera that was never claimed is harmless
}

void test_r_measure_slots::test_only_one_of_many_workers_gets_a_camera()
{
    r_measure_slots slots;
    atomic<int> winners(0);
    vector<thread> workers;
    for(int i = 0; i < 8; ++i)
        workers.emplace_back([&](){ if(slots.claim("cam1")) ++winners; });
    for(auto& w : workers)
        w.join();
    RTF_ASSERT(winners == 1);
}
