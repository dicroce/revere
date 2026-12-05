#include "framework.h"

class test_r_best_frames : public test_fixture
{
public:
    RTF_FIXTURE(test_r_best_frames);
      TEST(test_r_best_frames::test_a_find_scores_by_its_box_and_its_confidence);
      TEST(test_r_best_frames::test_an_events_best_frame_times_are_ranked_by_each_times_best_find);
      TEST(test_r_best_frames::test_the_hero_is_the_most_confident_finds_frame_and_is_always_kept);
      TEST(test_r_best_frames::test_nothing_is_held_or_made_while_it_is_off);
      TEST(test_r_best_frames::test_a_picture_is_made_only_for_a_frame_among_the_best_held);
      TEST(test_r_best_frames::test_the_record_decides_which_frames_are_kept);
      TEST(test_r_best_frames::test_an_event_with_nothing_held_or_nothing_recorded_keeps_nothing);
      TEST(test_r_best_frames::test_a_look_gives_the_larger_picture_from_its_one_decode);
      TEST(test_r_best_frames::test_a_kept_frame_answers_a_smaller_box_by_being_made_over);
      TEST(test_r_best_frames::test_posting_how_many_best_frames_are_kept);
      TEST(test_r_best_frames::test_a_motion_split_into_events_gives_each_its_own_best_frames);
      TEST(test_r_best_frames::test_a_frames_kinds_are_its_finds_groups_at_their_surest);
      TEST(test_r_best_frames::test_a_quieter_kind_after_a_busy_one_still_has_its_frame_held);
      TEST(test_r_best_frames::test_over_the_limit_only_one_frame_a_kind_is_held);
      TEST(test_r_best_frames::test_a_frame_looked_at_again_surer_of_a_kind_is_that_kinds_surest);
      TEST(test_r_best_frames::test_of_two_frames_as_sure_of_a_kind_the_first_is_kept);
      TEST(test_r_best_frames::test_a_second_person_after_a_gap_still_has_its_frame_held);
    RTF_FIXTURE_END();

    virtual ~test_r_best_frames() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_a_find_scores_by_its_box_and_its_confidence();
    void test_an_events_best_frame_times_are_ranked_by_each_times_best_find();
    void test_the_hero_is_the_most_confident_finds_frame_and_is_always_kept();
    void test_nothing_is_held_or_made_while_it_is_off();
    void test_a_picture_is_made_only_for_a_frame_among_the_best_held();
    void test_the_record_decides_which_frames_are_kept();
    void test_an_event_with_nothing_held_or_nothing_recorded_keeps_nothing();
    void test_a_look_gives_the_larger_picture_from_its_one_decode();
    void test_a_kept_frame_answers_a_smaller_box_by_being_made_over();
    void test_posting_how_many_best_frames_are_kept();
    void test_a_motion_split_into_events_gives_each_its_own_best_frames();
    void test_a_frames_kinds_are_its_finds_groups_at_their_surest();
    void test_a_quieter_kind_after_a_busy_one_still_has_its_frame_held();
    void test_over_the_limit_only_one_frame_a_kind_is_held();
    void test_a_frame_looked_at_again_surer_of_a_kind_is_that_kinds_surest();
    void test_of_two_frames_as_sure_of_a_kind_the_first_is_kept();
    void test_a_second_person_after_a_gap_still_has_its_frame_held();
};
