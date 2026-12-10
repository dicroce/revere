#include "framework.h"

class test_r_rtsp_login : public test_fixture
{
public:
    RTF_FIXTURE(test_r_rtsp_login);
      TEST(test_r_rtsp_login::test_offer_of_an_answer);
      TEST(test_r_rtsp_login::test_in_the_clear);
      TEST(test_r_rtsp_login::test_target_and_request);
      TEST(test_r_rtsp_login::test_asking_a_camera);
      TEST(test_r_rtsp_login::test_watch);
    RTF_FIXTURE_END();

    virtual ~test_r_rtsp_login() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_offer_of_an_answer();
    void test_in_the_clear();
    void test_target_and_request();
    void test_asking_a_camera();
    void test_watch();
};
