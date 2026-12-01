#include "framework.h"

class test_r_tapo : public test_fixture
{
public:
    RTF_FIXTURE(test_r_tapo);
      TEST(test_r_tapo::test_hashes);
      TEST(test_r_tapo::test_digest);
      TEST(test_r_tapo::test_ts_tables);
      TEST(test_r_tapo::test_ts_audio);
      TEST(test_r_tapo::test_challenge);
      TEST(test_r_tapo::test_talk);
      TEST(test_r_tapo::test_talk_with_md5);
      TEST(test_r_tapo::test_wrong_password_is_refused);
      TEST(test_r_tapo::test_no_password_is_refused);
      TEST(test_r_tapo::test_talk_refused_by_the_camera);
      TEST(test_r_tapo::test_camera_closing_after_its_challenge);
      TEST(test_r_tapo::test_what_the_camera_sends_is_drained);
      TEST(test_r_tapo::test_interrupt);
    RTF_FIXTURE_END();

    virtual ~test_r_tapo() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_hashes();
    void test_digest();
    void test_ts_tables();
    void test_ts_audio();
    void test_challenge();
    void test_talk();
    void test_talk_with_md5();
    void test_wrong_password_is_refused();
    void test_no_password_is_refused();
    void test_talk_refused_by_the_camera();
    void test_camera_closing_after_its_challenge();
    void test_what_the_camera_sends_is_drained();
    void test_interrupt();
};
