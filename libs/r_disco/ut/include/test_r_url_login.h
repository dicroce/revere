#include "framework.h"

class test_r_url_login : public test_fixture
{
public:
    RTF_FIXTURE(test_r_url_login);
      TEST(test_r_url_login::test_the_login_comes_out);
      TEST(test_r_url_login::test_a_url_without_a_login_is_unchanged);
      TEST(test_r_url_login::test_logins_are_decoded_and_kept_whole);
      TEST(test_r_url_login::test_a_camera_without_credentials_takes_the_urls);
      TEST(test_r_url_login::test_an_onvif_camera_keeps_its_own);
      TEST(test_r_url_login::test_a_manual_camera_takes_the_urls);
      TEST(test_r_url_login::test_the_smaller_streams_url);
      TEST(test_r_url_login::test_the_same_stream_address);
      TEST(test_r_url_login::test_the_camera_at_an_address);
    RTF_FIXTURE_END();

    virtual ~test_r_url_login() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_the_login_comes_out();
    void test_a_url_without_a_login_is_unchanged();
    void test_logins_are_decoded_and_kept_whole();
    void test_a_camera_without_credentials_takes_the_urls();
    void test_an_onvif_camera_keeps_its_own();
    void test_a_manual_camera_takes_the_urls();
    void test_the_smaller_streams_url();
    void test_the_same_stream_address();
    void test_the_camera_at_an_address();
};
