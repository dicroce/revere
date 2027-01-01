#ifndef test_r_reconnect_gap_h
#define test_r_reconnect_gap_h

#include "framework.h"

class test_r_reconnect_gap : public test_fixture
{
public:
    RTF_FIXTURE(test_r_reconnect_gap);
      TEST(test_r_reconnect_gap::test_a_dead_stream_starts_again_as_soon_as_it_has_closed);
      TEST(test_r_reconnect_gap::test_one_held_by_something_else_starts_again_soon_too);
      TEST(test_r_reconnect_gap::test_one_that_is_stuck_holds_up_nothing);
      TEST(test_r_reconnect_gap::test_a_deliberate_wait_stays_as_long);
    RTF_FIXTURE_END();

    virtual ~test_r_reconnect_gap() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_a_dead_stream_starts_again_as_soon_as_it_has_closed();
    void test_one_held_by_something_else_starts_again_soon_too();
    void test_one_that_is_stuck_holds_up_nothing();
    void test_a_deliberate_wait_stays_as_long();
};

#endif
