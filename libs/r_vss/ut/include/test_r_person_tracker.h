#include "framework.h"

class test_r_person_tracker : public test_fixture
{
public:
    RTF_FIXTURE(test_r_person_tracker);
      TEST(test_r_person_tracker::test_one_person_walking_keeps_their_id);
      TEST(test_r_person_tracker::test_two_people_crossing);
      TEST(test_r_person_tracker::test_someone_new_and_someone_gone);
      TEST(test_r_person_tracker::test_a_step_too_far_is_someone_else);
      TEST(test_r_person_tracker::test_event_start_and_continue);
      TEST(test_r_person_tracker::test_tracking_holds_through_a_missed_look);
    RTF_FIXTURE_END();

    virtual ~test_r_person_tracker() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_one_person_walking_keeps_their_id();
    void test_two_people_crossing();
    void test_someone_new_and_someone_gone();
    void test_a_step_too_far_is_someone_else();
    void test_event_start_and_continue();
    void test_tracking_holds_through_a_missed_look();
};
