#include "framework.h"

class test_r_teardown_queue : public test_fixture
{
public:
    RTF_FIXTURE(test_r_teardown_queue);
      TEST(test_r_teardown_queue::test_destroys_each_once);
      TEST(test_r_teardown_queue::test_pending_until_destroyed);
      TEST(test_r_teardown_queue::test_stuck_teardown_doesnt_hold_the_others);
      TEST(test_r_teardown_queue::test_waiting_behind_stuck_ones_is_reported);
      TEST(test_r_teardown_queue::test_finish_is_bounded);
      TEST(test_r_teardown_queue::test_push_after_finish);
      TEST(test_r_teardown_queue::test_waits_to_be_the_last_holder);
      TEST(test_r_teardown_queue::test_giving_up_while_another_holds_it);
      TEST(test_r_teardown_queue::test_pending_for_at_least);
      TEST(test_r_teardown_queue::test_wait_gone);
      TEST(test_r_teardown_queue::test_wait_gone_ends_when_finish_gives_up);
      TEST(test_r_teardown_queue::test_wait_gone_can_be_given_up);
    RTF_FIXTURE_END();

    virtual ~test_r_teardown_queue() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_destroys_each_once();
    void test_pending_until_destroyed();
    void test_stuck_teardown_doesnt_hold_the_others();
    void test_waiting_behind_stuck_ones_is_reported();
    void test_finish_is_bounded();
    void test_push_after_finish();
    void test_waits_to_be_the_last_holder();
    void test_giving_up_while_another_holds_it();
    void test_pending_for_at_least();
    void test_wait_gone();
    void test_wait_gone_ends_when_finish_gives_up();
    void test_wait_gone_can_be_given_up();
};
