#include "framework.h"

class test_r_rtsp_address : public test_fixture
{
public:
    RTF_FIXTURE(test_r_rtsp_address);
      TEST(test_r_rtsp_address::test_a_cameras_address_is_taken);
      TEST(test_r_rtsp_address::test_only_rtsp_and_rtsps);
      TEST(test_r_rtsp_address::test_it_has_to_name_a_camera);
      TEST(test_r_rtsp_address::test_no_control_characters);
      TEST(test_r_rtsp_address::test_a_paste_is_trimmed);
      TEST(test_r_rtsp_address::test_the_scheme_is_saved_in_lower_case);
      TEST(test_r_rtsp_address::test_a_camera_is_made_from_what_was_typed);
      TEST(test_r_rtsp_address::test_one_address_makes_one_camera);
      TEST(test_r_rtsp_address::test_an_address_that_records_is_refused);
      TEST(test_r_rtsp_address::test_a_wrong_address_is_corrected);
    RTF_FIXTURE_END();

    virtual ~test_r_rtsp_address() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_a_cameras_address_is_taken();
    void test_only_rtsp_and_rtsps();
    void test_it_has_to_name_a_camera();
    void test_no_control_characters();
    void test_a_paste_is_trimmed();
    void test_the_scheme_is_saved_in_lower_case();
    void test_a_camera_is_made_from_what_was_typed();
    void test_one_address_makes_one_camera();
    void test_an_address_that_records_is_refused();
    void test_a_wrong_address_is_corrected();
};
