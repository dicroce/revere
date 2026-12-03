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
      TEST(test_r_thumb_storage::test_no_strip_reads_as_nothing);
      TEST(test_r_thumb_storage::test_it_takes_no_space_ahead_and_is_bounded);
      TEST(test_r_thumb_storage::test_pictures_older_than_the_recording_are_freed);
      TEST(test_r_thumb_storage::test_several_pictures_pack_into_one_body_and_back);
    RTF_FIXTURE_END();

    virtual ~test_r_thumb_storage() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_the_strip_sits_beside_the_recording();
    void test_pictures_written_are_read_back_in_order();
    void test_a_read_is_a_span_thinned_and_capped();
    void test_only_newer_pictures_are_kept();
    void test_a_strip_opened_again_goes_on_after_its_newest();
    void test_no_strip_reads_as_nothing();
    void test_it_takes_no_space_ahead_and_is_bounded();
    void test_pictures_older_than_the_recording_are_freed();
    void test_several_pictures_pack_into_one_body_and_back();
};
