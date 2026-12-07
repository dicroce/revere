#include "framework.h"

class test_r_thumb_storage : public test_fixture
{
public:
    RTF_FIXTURE(test_r_thumb_storage);
      TEST(test_r_thumb_storage::test_the_strip_sits_beside_the_recording);
      TEST(test_r_thumb_storage::test_pictures_written_are_read_back_in_order);
      TEST(test_r_thumb_storage::test_a_read_is_a_span_thinned_and_capped);
      TEST(test_r_thumb_storage::test_only_newer_pictures_are_kept);
      TEST(test_r_thumb_storage::test_a_strip_opened_again_goes_on_after_its_newest);
      TEST(test_r_thumb_storage::test_a_span_across_two_openings_has_both);
      TEST(test_r_thumb_storage::test_overlapping_openings_are_read_rising_with_no_repeats);
      TEST(test_r_thumb_storage::test_an_old_strip_is_not_read_through_when_opened);
      TEST(test_r_thumb_storage::test_a_strip_says_where_its_pictures_begin);
      TEST(test_r_thumb_storage::test_a_strips_blocks_are_read_back_and_its_files_removed);
      TEST(test_r_thumb_storage::test_a_strips_files_are_renamed_together);
      TEST(test_r_thumb_storage::test_a_strip_takes_its_name_last);
      TEST(test_r_thumb_storage::test_no_strip_reads_as_nothing);
      TEST(test_r_thumb_storage::test_it_is_a_fixed_size_and_writes_over_its_oldest);
      TEST(test_r_thumb_storage::test_a_capped_read_of_a_long_span_gives_the_oldest_and_stops);
      TEST(test_r_thumb_storage::test_several_pictures_pack_into_one_body_and_back);
      TEST(test_r_thumb_storage::test_a_picture_is_kept_with_why_and_what_it_came_from);
      TEST(test_r_thumb_storage::test_a_jpegs_size_is_read_from_its_header);
      TEST(test_r_thumb_storage::test_a_webps_size_is_read_from_its_header);
      TEST(test_r_thumb_storage::test_what_is_known_of_a_picture_is_said_as_json);
      TEST(test_r_thumb_storage::test_the_nearest_picture_to_a_time_is_found);
      TEST(test_r_thumb_storage::test_event_pictures_have_a_file_of_their_own_sized_by_days_and_rate);
      TEST(test_r_thumb_storage::test_a_cameras_picture_files_are_counted_together);
      TEST(test_r_thumb_storage::test_a_strip_shorter_than_its_header_is_never_opened);
    RTF_FIXTURE_END();

    virtual ~test_r_thumb_storage() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_the_strip_sits_beside_the_recording();
    void test_pictures_written_are_read_back_in_order();
    void test_a_read_is_a_span_thinned_and_capped();
    void test_only_newer_pictures_are_kept();
    void test_a_strip_opened_again_goes_on_after_its_newest();
    void test_a_span_across_two_openings_has_both();
    void test_overlapping_openings_are_read_rising_with_no_repeats();
    void test_an_old_strip_is_not_read_through_when_opened();
    void test_a_strip_says_where_its_pictures_begin();
    void test_a_strips_blocks_are_read_back_and_its_files_removed();
    void test_a_strips_files_are_renamed_together();
    void test_a_strip_takes_its_name_last();
    void test_no_strip_reads_as_nothing();
    void test_it_is_a_fixed_size_and_writes_over_its_oldest();
    void test_a_capped_read_of_a_long_span_gives_the_oldest_and_stops();
    void test_several_pictures_pack_into_one_body_and_back();
    void test_a_picture_is_kept_with_why_and_what_it_came_from();
    void test_a_jpegs_size_is_read_from_its_header();
    void test_a_webps_size_is_read_from_its_header();
    void test_what_is_known_of_a_picture_is_said_as_json();
    void test_the_nearest_picture_to_a_time_is_found();
    void test_event_pictures_have_a_file_of_their_own_sized_by_days_and_rate();
    void test_a_cameras_picture_files_are_counted_together();
    void test_a_strip_shorter_than_its_header_is_never_opened();
};
