#include "test_r_rtsp_address.h"
#include "r_vss/r_rtsp_address.h"
#include <string>

using namespace r_vss;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_rtsp_address);

static bool _taken(const string& address) { return rtsp_address_problem(address).empty(); }

static bool _says(const string& address, const string& words)
{
    return rtsp_address_problem(address).find(words) != string::npos;
}

void test_r_rtsp_address::test_a_cameras_address_is_taken()
{
    RTF_ASSERT(_taken("rtsp://192.168.0.20:554/stream1"));
    RTF_ASSERT(_taken("rtsp://192.168.0.20"));
    RTF_ASSERT(_taken("rtsps://cam.local/live?channel=1&subtype=0"));
    RTF_ASSERT(_taken("RTSP://192.168.0.20/h264"));
    RTF_ASSERT(_taken("Rtsps://192.168.0.20/h264"));
    RTF_ASSERT(_taken("rtsp://[fe80::1]:554/stream"));
    // A login in the address, with a space and an @ in the password.
    RTF_ASSERT(_taken("rtsp://admin:my pass@192.168.0.20:554/stream"));
    RTF_ASSERT(_taken("rtsp://admin:p@ss@192.168.0.20/stream"));
}

void test_r_rtsp_address::test_only_rtsp_and_rtsps()
{
    const string starts = "starts with rtsp:// or rtsps://";

    RTF_ASSERT(_says("file:///etc/passwd", starts));
    RTF_ASSERT(_says("http://192.168.0.20/video.mjpg", starts));
    RTF_ASSERT(_says("https://192.168.0.20/", starts));
    RTF_ASSERT(_says("rtmp://192.168.0.20/live", starts));
    // The RTSP source reads these too; none is a camera's own address.
    RTF_ASSERT(_says("rtsp-sdp://v=0%0Ao=- 0 0 IN IP4 10.0.0.1", starts));
    RTF_ASSERT(_says("rtsph://192.168.0.20/stream", starts));
    RTF_ASSERT(_says("rtspt://192.168.0.20/stream", starts));
    RTF_ASSERT(_says("rtspu://192.168.0.20/stream", starts));
    RTF_ASSERT(_says("rtspsh://192.168.0.20/stream", starts));
    // No scheme, or not quite one.
    RTF_ASSERT(_says("192.168.0.20:554/stream", starts));
    RTF_ASSERT(_says("/dev/video0", starts));
    RTF_ASSERT(_says("rtsp:/192.168.0.20/stream", starts));
    RTF_ASSERT(_says("rtsp:192.168.0.20", starts));
    RTF_ASSERT(_says("://192.168.0.20", starts));
    RTF_ASSERT(_says("xrtsp://192.168.0.20", starts));
    // The scheme is the text before the first "://", so one named later doesn't count.
    RTF_ASSERT(_says("file:///tmp/rtsp://192.168.0.20", starts));

    RTF_ASSERT(_says("", "Enter the camera's address"));
}

void test_r_rtsp_address::test_it_has_to_name_a_camera()
{
    const string needs = "needs the camera's name or IP address";

    RTF_ASSERT(_says("rtsp://", needs));
    RTF_ASSERT(_says("rtsp:///stream", needs));
    RTF_ASSERT(_says("rtsp://:554/stream", needs));
    RTF_ASSERT(_says("rtsp://admin:pass@/stream", needs));
    RTF_ASSERT(_says("rtsp://?channel=1", needs));
    RTF_ASSERT(_says("rtsps://", "after rtsps://"));
}

void test_r_rtsp_address::test_no_control_characters()
{
    const string cant = "a character in it that an address can't have";

    RTF_ASSERT(_says("rtsp://192.168.0.20/stream\r\nX-Header: 1", cant));
    RTF_ASSERT(_says("rtsp://192.168.0.20/\tstream", cant));
    RTF_ASSERT(_says(string("rtsp://192.168.0.20/a") + '\0' + "b", cant));
    RTF_ASSERT(_says("rtsp://192.168.0.20/\x7f", cant));
    // Bytes above 127 are a name's or a path's letters.
    RTF_ASSERT(_taken("rtsp://192.168.0.20/caf\xc3\xa9"));
}

void test_r_rtsp_address::test_a_paste_is_trimmed()
{
    RTF_ASSERT(rtsp_address_as_saved("  rtsp://192.168.0.20/stream \r\n") == "rtsp://192.168.0.20/stream");
    RTF_ASSERT(rtsp_address_as_saved("\trtsp://cam/a b\t") == "rtsp://cam/a b");
    RTF_ASSERT(rtsp_address_as_saved("rtsp://cam/") == "rtsp://cam/");
    RTF_ASSERT(rtsp_address_as_saved(" \r\n\t ").empty());
    RTF_ASSERT(rtsp_address_as_saved("").empty());
    // Trimmed first, then checked: a line end around the address is fine, one inside it is not.
    RTF_ASSERT(_taken(rtsp_address_as_saved("rtsp://192.168.0.20/stream\n")));
    RTF_ASSERT(!_taken(rtsp_address_as_saved("rtsp://192.168.0.20/\nstream")));
}

void test_r_rtsp_address::test_the_scheme_is_saved_in_lower_case()
{
    RTF_ASSERT(rtsp_address_as_saved("RTSP://192.168.0.20/h264") == "rtsp://192.168.0.20/h264");
    RTF_ASSERT(rtsp_address_as_saved("  Rtsps://Cam.Local/Live \n") == "rtsps://Cam.Local/Live");
    // Only the scheme: a name, a login and a path are left as typed.
    RTF_ASSERT(rtsp_address_as_saved("RTSP://Admin:PassWord@CAM/Stream?A=B") == "rtsp://Admin:PassWord@CAM/Stream?A=B");
    RTF_ASSERT(rtsp_address_as_saved("rtsp://cam/a") == "rtsp://cam/a");
    // Nothing that reads as a scheme, nothing changed.
    RTF_ASSERT(rtsp_address_as_saved("CAM.LOCAL:554/Stream") == "CAM.LOCAL:554/Stream");
    // What is saved is still checked: lower case doesn't make another scheme a camera's.
    RTF_ASSERT(!_taken(rtsp_address_as_saved("FILE:///etc/passwd")));
    RTF_ASSERT(_taken(rtsp_address_as_saved("RTSPS://192.168.0.20/h264")));
}
