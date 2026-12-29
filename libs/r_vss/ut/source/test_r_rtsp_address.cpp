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

static typed_camera typed(const string& address, const string& name = "Back door", const string& username = "", const string& password = "")
{
    typed_camera t;
    t.name = name;
    t.ipv4 = "10.0.0.5";
    t.address = address;
    t.username = username;
    t.password = password;
    return t;
}

static r_disco::r_camera saved(const string& id, const string& address, const string& state)
{
    r_disco::r_camera c;
    c.id = id;
    c.state = state;
    c.camera_name.set_value("Saved " + id);
    if(!address.empty())
        c.rtsp_url.set_value(address);
    return c;
}

void test_r_rtsp_address::test_a_camera_is_made_from_what_was_typed()
{
    auto t = typed(" RTSP://10.0.0.5/s1\n", "Back door", "admin", "secret");
    t.transport = "UDP";
    auto a = camera_from_address({saved("other", "rtsp://10.0.0.5/s2", "discovered")}, t);
    RTF_ASSERT(a.problem.empty() && !a.already_recording && a.replaced_id.empty());
    RTF_ASSERT(!a.camera.id.empty() && a.camera.id != "other");
    RTF_ASSERT(a.camera.state == "discovered");
    RTF_ASSERT(a.camera.camera_name.value() == "Back door");
    RTF_ASSERT(a.camera.ipv4.value() == "10.0.0.5");
    RTF_ASSERT(a.camera.rtsp_url.value() == "rtsp://10.0.0.5/s1");
    RTF_ASSERT(a.camera.rtsp_transport.value() == "UDP");
    RTF_ASSERT(a.camera.rtsp_username.value() == "admin" && a.camera.rtsp_password.value() == "secret");

    // Each new camera has an id of its own; no login and no transport stay unset.
    auto b = camera_from_address({}, typed("rtsp://10.0.0.5/s1"));
    RTF_ASSERT(b.camera.id != a.camera.id);
    RTF_ASSERT(b.camera.rtsp_username.is_null() && b.camera.rtsp_password.is_null() && b.camera.rtsp_transport.is_null());

    auto bad = camera_from_address({}, typed("http://10.0.0.5/s1"));
    RTF_ASSERT(!bad.problem.empty() && !bad.already_recording && bad.camera.id.empty());
}

void test_r_rtsp_address::test_one_address_makes_one_camera()
{
    auto found = saved("found", "rtsp://10.0.0.5:554/s1", "discovered");
    found.rtsp_username.set_value("old");
    found.rtsp_password.set_value("old-secret");
    found.video_codec.set_value("h264");

    // The one that's there, with what was typed now. No login typed: it keeps the one it has.
    auto a = camera_from_address({found}, typed("rtsp://10.0.0.5/s1", "New name"));
    RTF_ASSERT(a.problem.empty() && a.camera.id == "found" && a.replaced_id.empty());
    RTF_ASSERT(a.camera.camera_name.value() == "New name");
    RTF_ASSERT(a.camera.rtsp_username.value() == "old" && a.camera.rtsp_password.value() == "old-secret");
    RTF_ASSERT(a.camera.video_codec.value() == "h264");

    a = camera_from_address({found}, typed("rtsp://10.0.0.5/s1", "New name", "new", "new-secret"));
    RTF_ASSERT(a.camera.rtsp_username.value() == "new" && a.camera.rtsp_password.value() == "new-secret");

    // One that was found over ONVIF stays as it is, so that its own questions are asked.
    found.xaddrs.set_value("http://10.0.0.5/onvif/device_service");
    a = camera_from_address({found}, typed("rtsp://10.0.0.5/s1", "New name", "new", "new-secret"));
    RTF_ASSERT(a.camera.id == "found" && !a.camera.xaddrs.is_null());
    RTF_ASSERT(a.camera.camera_name.value() == "Saved found" && a.camera.rtsp_username.value() == "old");
}

void test_r_rtsp_address::test_an_address_that_records_is_refused()
{
    auto recorded = saved("recorded", "rtsp://10.0.0.5/s1", "assigned");
    auto found = saved("found", "rtsp://10.0.0.5/s1", "discovered");
    auto a = camera_from_address({found, recorded}, typed("rtsp://admin:pw@10.0.0.5:554/s1"));
    RTF_ASSERT(a.already_recording && a.camera.id == "recorded");
    RTF_ASSERT(a.problem == "Revere already records from this address, as \"Saved recorded\".");

    recorded.friendly_name.set_value("Garage");
    a = camera_from_address({found, recorded}, typed("rtsp://10.0.0.5/s1"));
    RTF_ASSERT(a.problem.find("\"Garage\"") != string::npos);

    // Another stream of the same recorder of cameras is another camera.
    a = camera_from_address({recorded}, typed("rtsp://10.0.0.5/s2"));
    RTF_ASSERT(a.problem.empty() && !a.already_recording && a.camera.id != "recorded");
}

void test_r_rtsp_address::test_a_wrong_address_is_corrected()
{
    auto wrong = saved("wrong", "rtsp://10.0.0.6/s1", "discovered");
    wrong.video_codec.set_value("h264");
    wrong.rtsp_username.set_value("old");
    auto a = camera_from_address({wrong}, typed("rtsp://10.0.0.5/s1"), "wrong");
    RTF_ASSERT(a.problem.empty() && a.replaced_id.empty());
    RTF_ASSERT(a.camera.id == "wrong" && a.camera.state == "discovered");
    RTF_ASSERT(a.camera.rtsp_url.value() == "rtsp://10.0.0.5/s1");
    // Nothing of the wrong stream is left.
    RTF_ASSERT(a.camera.video_codec.is_null() && a.camera.rtsp_username.is_null());

    // Only the login was wrong.
    a = camera_from_address({wrong}, typed("rtsp://10.0.0.6/s1", "Back door", "admin", "secret"), "wrong");
    RTF_ASSERT(a.camera.id == "wrong" && a.replaced_id.empty() && a.camera.rtsp_username.value() == "admin");

    // Corrected into one that's there already: that one, and the wrong one goes.
    auto there = saved("there", "rtsp://10.0.0.5/s1", "discovered");
    a = camera_from_address({wrong, there}, typed("rtsp://10.0.0.5/s1"), "wrong");
    RTF_ASSERT(a.camera.id == "there" && a.replaced_id == "wrong");
    // Into one that records: refused, and nothing goes.
    there.state = "assigned";
    a = camera_from_address({wrong, there}, typed("rtsp://10.0.0.5/s1"), "wrong");
    RTF_ASSERT(a.already_recording && a.replaced_id.empty());

    // A camera that records, one found over ONVIF, and an unknown id aren't corrected: a new camera is made.
    auto recorded = saved("recorded", "rtsp://10.0.0.7/s1", "assigned");
    auto onvif = saved("onvif", "rtsp://10.0.0.8/s1", "discovered");
    onvif.xaddrs.set_value("http://10.0.0.8/onvif/device_service");
    for(auto id : {"recorded", "onvif", "nobody"})
    {
        a = camera_from_address({recorded, onvif}, typed("rtsp://10.0.0.5/s1"), id);
        RTF_ASSERT(a.problem.empty() && a.replaced_id.empty());
        RTF_ASSERT(a.camera.id != "recorded" && a.camera.id != "onvif" && a.camera.id != "nobody");
    }
}
