#include "framework.h"

class test_r_blocking_q : public test_fixture
{
public:
    RTF_FIXTURE(test_r_blocking_q);
      TEST(test_r_blocking_q::test_items_come_out_in_order);
      TEST(test_r_blocking_q::test_a_wake_ends_a_poll_under_way);
      TEST(test_r_blocking_q::test_a_wake_before_the_poll_is_kept_for_it);
      TEST(test_r_blocking_q::test_a_kept_wake_is_used_once);
      TEST(test_r_blocking_q::test_a_busy_worker_told_to_stop_ends);
      TEST(test_r_blocking_q::test_an_item_is_not_lost_to_a_wake);
    RTF_FIXTURE_END();

    virtual ~test_r_blocking_q() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_items_come_out_in_order();
    void test_a_wake_ends_a_poll_under_way();
    void test_a_wake_before_the_poll_is_kept_for_it();
    void test_a_kept_wake_is_used_once();
    void test_a_busy_worker_told_to_stop_ends();
    void test_an_item_is_not_lost_to_a_wake();
};
