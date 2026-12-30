#include "test_stream_info.h"

#include "stream_info.h"

using namespace vision;

REGISTER_TEST_FIXTURE(test_stream_info);

void test_stream_info::test_the_recordings_of_a_smaller_stream()
{
    RTF_ASSERT(recorded_stream_url("rtsp://127.0.0.1:8554/Front_Door/sub") == "rtsp://127.0.0.1:8554/Front_Door");
    RTF_ASSERT(recorded_stream_url("rtsp://127.0.0.1:8554/Front_Door") == "rtsp://127.0.0.1:8554/Front_Door");
    RTF_ASSERT(recorded_stream_url("rtsp://127.0.0.1:8554/submarine") == "rtsp://127.0.0.1:8554/submarine");
}

void test_stream_info::test_a_camera_called_sub()
{
    RTF_ASSERT(recorded_stream_url("rtsp://127.0.0.1:8554/sub") == "rtsp://127.0.0.1:8554/sub");
    RTF_ASSERT(recorded_stream_url("rtsp://127.0.0.1:8554/sub/sub") == "rtsp://127.0.0.1:8554/sub");
    RTF_ASSERT(recorded_stream_url("") == "");
    // A camera named "Yard/sub" has the address of the smaller stream of one named "Yard". Nothing in the address tells them
    // apart, so the recordings of "Yard" are played for it.
    RTF_ASSERT(recorded_stream_url("rtsp://127.0.0.1:8554/Yard/sub") == "rtsp://127.0.0.1:8554/Yard");
}
