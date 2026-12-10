#include "test_r_blocking_q.h"
#include "r_utils/r_blocking_q.h"
#include <atomic>
#include <chrono>
#include <future>
#include <thread>

using namespace r_utils;
using namespace std;
using namespace std::chrono;

REGISTER_TEST_FIXTURE(test_r_blocking_q);

namespace
{

// A poll() with no time limit, given 2 s to return. If it hasn't, an item is posted so the thread can end (a failed
// test must not leave one waiting forever), and false is returned.
bool untimed_poll_returns(r_blocking_q<int>& q, r_nullable<int>& got)
{
    auto f = async(launch::async, [&q](){ return q.poll(); });
    if(f.wait_for(seconds(2)) == future_status::ready)
    {
        got = f.get();
        return true;
    }
    q.post(-1);
    f.get();
    return false;
}

}

void test_r_blocking_q::test_items_come_out_in_order()
{
    r_blocking_q<int> q;
    q.post(1);
    q.post(2);
    RTF_ASSERT(q.poll().value() == 1);
    RTF_ASSERT(q.poll().value() == 2);
    RTF_ASSERT(q.poll(milliseconds(10)).is_null());
}

void test_r_blocking_q::test_a_wake_ends_a_poll_under_way()
{
    r_blocking_q<int> q;
    auto f = async(launch::async, [&q](){ return q.poll(); });
    this_thread::sleep_for(milliseconds(50));
    q.wake();
    RTF_ASSERT(f.wait_for(seconds(2)) == future_status::ready);
    RTF_ASSERT(f.get().is_null());
}

void test_r_blocking_q::test_a_wake_before_the_poll_is_kept_for_it()
{
    // Nobody is polling when wake() is called: the next poll() still returns at once.
    r_blocking_q<int> q;
    q.wake();
    r_nullable<int> got;
    RTF_ASSERT(untimed_poll_returns(q, got));
    RTF_ASSERT(got.is_null());
}

void test_r_blocking_q::test_a_kept_wake_is_used_once()
{
    r_blocking_q<int> q;
    q.wake();
    RTF_ASSERT(q.poll(milliseconds(10)).is_null());
    // The wake was used by the poll above: this one waits out its time.
    auto before = steady_clock::now();
    RTF_ASSERT(q.poll(milliseconds(100)).is_null());
    RTF_ASSERT(steady_clock::now() - before >= milliseconds(90));
}

void test_r_blocking_q::test_a_busy_worker_told_to_stop_ends()
{
    // How a worker thread is stopped: clear its flag, wake its queue, join it. The worker is busy with an item
    // when that happens, and only polls again after the wake.
    r_blocking_q<int> q;
    atomic<bool> running {true};
    atomic<bool> busy {false};
    atomic<bool> finish_item {false};
    thread worker([&](){
        while(true)
        {
            auto item = q.poll();
            if(item.is_null() || item.value() < 0)   // -1: the test's own way out, should the stop fail
                break;
            busy = true;
            while(!finish_item)
                this_thread::sleep_for(milliseconds(1));
        }
    });
    q.post(1);
    while(!busy)
        this_thread::sleep_for(milliseconds(1));

    running = false;
    q.wake();
    finish_item = true;

    auto joined = async(launch::async, [&worker](){ worker.join(); });
    bool ended = joined.wait_for(seconds(2)) == future_status::ready;
    if(!ended)
    {
        q.post(-1);   // end the worker some other way, so the failed test can still join it
        joined.get();
    }
    RTF_ASSERT(ended);
}

void test_r_blocking_q::test_an_item_is_not_lost_to_a_wake()
{
    // Items queued when the wake comes still come out, in order, and the wake ends the poll that finds the queue
    // empty: a worker told to stop with work queued finishes it and then ends, instead of waiting forever.
    r_blocking_q<int> q;
    q.post(7);
    q.post(8);
    q.wake();
    RTF_ASSERT(q.poll().value() == 7);
    RTF_ASSERT(q.poll().value() == 8);
    r_nullable<int> got;
    RTF_ASSERT(untimed_poll_returns(q, got));
    RTF_ASSERT(got.is_null());
    // Used up: the next poll waits again.
    RTF_ASSERT(q.poll(milliseconds(50)).is_null());
    RTF_ASSERT(q.size() == 0);
}
