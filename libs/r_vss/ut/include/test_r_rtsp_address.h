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
    RTF_FIXTURE_END();

    virtual ~test_r_rtsp_address() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_a_cameras_address_is_taken();
    void test_only_rtsp_and_rtsps();
    void test_it_has_to_name_a_camera();
    void test_no_control_characters();
    void test_a_paste_is_trimmed();
};
