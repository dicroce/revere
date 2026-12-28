#include "framework.h"

class test_r_settings_change : public test_fixture
{
public:
    RTF_FIXTURE(test_r_settings_change);
      TEST(test_r_settings_change::test_what_starts_a_recording_again);
      TEST(test_r_settings_change::test_null_is_not_an_empty_value);
      TEST(test_r_settings_change::test_a_camera_read_back_is_the_same);
      TEST(test_r_settings_change::test_settings_saved_through_the_api);
      TEST(test_r_settings_change::test_a_camera_recorded_from_its_smaller_stream);
    RTF_FIXTURE_END();

    virtual ~test_r_settings_change() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_what_starts_a_recording_again();
    void test_null_is_not_an_empty_value();
    void test_a_camera_read_back_is_the_same();
    void test_settings_saved_through_the_api();
    void test_a_camera_recorded_from_its_smaller_stream();
};
