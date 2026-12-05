#include "framework.h"

class test_r_event_split : public test_fixture
{
public:
    RTF_FIXTURE(test_r_event_split);
      TEST(test_r_event_split::test_a_person_then_an_animal_well_after_are_two_events);
      TEST(test_r_event_split::test_one_animal_seen_every_ten_to_twelve_seconds_is_one_event);
      TEST(test_r_event_split::test_a_person_and_a_dog_together_are_one_event);
      TEST(test_r_event_split::test_a_short_quiet_stretch_at_either_end_is_kept);
      TEST(test_r_event_split::test_bounds_stay_inside_the_motion);
      TEST(test_r_event_split::test_other_classes_go_with_the_nearest_event);
      TEST(test_r_event_split::test_no_reported_class_is_one_event_as_before);
    RTF_FIXTURE_END();

    virtual ~test_r_event_split() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_a_person_then_an_animal_well_after_are_two_events();
    void test_one_animal_seen_every_ten_to_twelve_seconds_is_one_event();
    void test_a_person_and_a_dog_together_are_one_event();
    void test_a_short_quiet_stretch_at_either_end_is_kept();
    void test_bounds_stay_inside_the_motion();
    void test_other_classes_go_with_the_nearest_event();
    void test_no_reported_class_is_one_event_as_before();
};
