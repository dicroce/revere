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
      TEST(test_r_event_split::test_a_detection_midway_goes_with_the_earlier_event);
      TEST(test_r_event_split::test_chains_without_a_cut);
      TEST(test_r_event_split::test_chains_in_a_continued_piece);
      TEST(test_r_event_split::test_chains_with_the_last_event_at_a_cut);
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
    void test_a_detection_midway_goes_with_the_earlier_event();
    void test_chains_without_a_cut();
    void test_chains_in_a_continued_piece();
    void test_chains_with_the_last_event_at_a_cut();
};
