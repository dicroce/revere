#include "framework.h"

class test_main_window_stop : public test_fixture
{
public:
    RTF_FIXTURE(test_main_window_stop);
      TEST(test_main_window_stop::test_a_running_camera_has_stop);
      TEST(test_main_window_stop::test_a_stopped_camera_has_start);
      TEST(test_main_window_stop::test_a_stopped_camera_says_so);
      TEST(test_main_window_stop::test_who_stopped_it_and_when);
    RTF_FIXTURE_END();

    virtual ~test_main_window_stop() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_a_running_camera_has_stop();
    void test_a_stopped_camera_has_start();
    void test_a_stopped_camera_says_so();
    void test_who_stopped_it_and_when();
};
