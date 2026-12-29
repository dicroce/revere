#include "framework.h"

class test_stream_info : public test_fixture
{
public:
    RTF_FIXTURE(test_stream_info);
      TEST(test_stream_info::test_the_recordings_of_a_smaller_stream);
      TEST(test_stream_info::test_a_camera_called_sub);
    RTF_FIXTURE_END();

    virtual ~test_stream_info() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_the_recordings_of_a_smaller_stream();
    void test_a_camera_called_sub();
};
