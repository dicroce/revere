#include "test_r_settings_change.h"
#include "r_vss/r_settings_change.h"
#include "r_vss/r_query.h"
#include "r_vss/r_substream_recorder.h"
#include "r_disco/r_devices.h"
#include "r_utils/r_file.h"
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace std;
using namespace r_utils;
using namespace r_disco;
using namespace r_vss;

REGISTER_TEST_FIXTURE(test_r_settings_change);

namespace
{

r_camera camera()
{
    r_camera c;
    c.id = "cam-1";
    c.state = "assigned";
    c.camera_name.set_value("Model X");
    c.friendly_name.set_value("Door");
    c.ipv4.set_value("10.0.0.5");
    c.model.set_value("X");
    c.firmware_version.set_value("1.0");
    c.rtsp_url.set_value("rtsp://10.0.0.5:554/main");
    c.rtsp_username.set_value("user");
    c.rtsp_password.set_value("word");
    c.video_codec.set_value("h264");
    c.video_timebase.set_value(90000);
    c.record_file_path.set_value("cam.nts");
    c.motion_detection_file_path.set_value("cam.mdb");
    c.do_motion_detection.set_value(true);
    c.do_motion_pruning.set_value(false);
    c.min_continuous_recording_hours.set_value(24);
    c.sub_mode.set_value("on");
    c.sub_status.set_value("ok");
    c.sub_rtsp_url.set_value("rtsp://10.0.0.5:554/sub");
    c.sub_video_codec.set_value("h264");
    c.sub_video_timebase.set_value(90000);
    c.stream_config_hash = "hash";
    return c;
}

struct devices_fixture
{
    string dir;
    unique_ptr<r_devices> devices;

    devices_fixture(const string& name) : dir(name)
    {
        filesystem::remove_all(dir);
        filesystem::create_directories(dir + PATH_SLASH + "video");
        devices = make_unique<r_devices>(dir);
        devices->start();
        auto c = camera();
        c.motion_detection_file_path.clear();
        c.do_motion_detection.set_value(false);
        devices->save_camera(c);
    }
    ~devices_fixture()
    {
        devices->stop();
        devices.reset();
        filesystem::remove_all(dir);
    }
    r_camera saved() { return devices->get_camera_by_id("cam-1").value(); }
};

}

void test_r_settings_change::test_what_starts_a_recording_again()
{
    const vector<pair<string, function<void(r_camera&)>>> leaves_it = {
        {"nothing", [](r_camera&) {}},
        {"hours always kept", [](r_camera& c) { c.min_continuous_recording_hours.set_value(48); }},
        {"keep only motion", [](r_camera& c) { c.do_motion_pruning.set_value(true); }},
        {"the tier that was verified", [](r_camera& c) { c.motion_tier_verified.set_value(2); }},
        {"its MAC address, once seen", [](r_camera& c) { c.mac.set_value("aa:bb:cc:dd:ee:ff"); }},
        {"its firmware", [](r_camera& c) { c.firmware_version.set_value("1.1"); }},
    };
    string wrong;
    for(const auto& [what, change] : leaves_it)
    {
        auto c = camera();
        change(c);
        if(restart_for_settings(camera(), c) || restart_for_settings(c, camera()))
            wrong += what + "; ";
    }
    if(!wrong.empty())
        throw runtime_error("decided wrongly about: " + wrong);

    const vector<pair<string, function<void(r_camera&)>>> starts_it = {
        {"motion detection off", [](r_camera& c) { c.do_motion_detection.set_value(false); }},
        {"its motion file", [](r_camera& c) { c.motion_detection_file_path.set_value("other.mdb"); }},
        {"who finds the motion", [](r_camera& c) { c.motion_tier.set_value("3"); }},
        {"camera or doorbell", [](r_camera& c) { c.kind.set_value("doorbell"); }},
        {"where a press comes from", [](r_camera& c) { c.press_source.set_value("reolink_email"); }},
        {"which stream it records from", [](r_camera& c) { c.record_from.set_value("sub"); }},
        {"the smaller stream off", [](r_camera& c) { c.sub_mode.set_value("off"); }},
        {"the smaller stream gone", [](r_camera& c) { c.sub_status.set_value("none:gave up"); }},
        {"the smaller stream's address", [](r_camera& c) { c.sub_rtsp_url.set_value("rtsp://10.0.0.5:554/sub2"); }},
        {"motion in the smaller stream", [](r_camera& c) { c.sub_analysis.set_value(1); }},
        {"TCP or UDP", [](r_camera& c) { c.rtsp_transport.set_value("UDP"); }},
        {"its password", [](r_camera& c) { c.rtsp_password.set_value("new"); }},
        {"its user name", [](r_camera& c) { c.rtsp_username.set_value("other"); }},
        {"its address", [](r_camera& c) { c.rtsp_url.set_value("rtsp://10.0.0.6:554/main"); }},
        {"its name, which the live address is made from", [](r_camera& c) { c.friendly_name.set_value("Gate"); }},
        {"its recording file", [](r_camera& c) { c.record_file_path.set_value("other.nts"); }},
        {"its stream's setup", [](r_camera& c) { c.stream_config_hash = "other"; }},
        {"its place in the network", [](r_camera& c) { c.ipv4.set_value("10.0.0.6"); }},
        {"where ONVIF finds it", [](r_camera& c) { c.xaddrs.set_value("http://10.0.0.6/onvif/device_service"); }},
        {"its ONVIF port", [](r_camera& c) { c.onvif_port.set_value(8000); }},
        {"its ONVIF identity", [](r_camera& c) { c.address.set_value("urn:uuid:other"); }},
        {"its video format", [](r_camera& c) { c.video_codec.set_value("h265"); }},
        {"the smaller stream's format", [](r_camera& c) { c.sub_video_codec.set_value("h265"); }},
        {"the smaller stream's key frames", [](r_camera& c) { c.sub_key_interval_ms.set_value(4000); }},
        {"how much storage it has", [](r_camera& c) { c.n_record_file_blocks.set_value(500); }},
    };
    for(const auto& [what, change] : starts_it)
    {
        auto c = camera();
        change(c);
        bool each = restart_for_settings(camera(), c) && restart_for_settings(c, camera());
        // Also when one that wouldn't comes with it.
        c.min_continuous_recording_hours.set_value(48);
        if(!each || !restart_for_settings(camera(), c))
            wrong += what + "; ";
    }
    if(!wrong.empty())
        throw runtime_error("decided wrongly about: " + wrong);
}

void test_r_settings_change::test_null_is_not_an_empty_value()
{
    auto c = camera();
    c.do_motion_detection.clear();
    auto off = camera();
    off.do_motion_detection.set_value(false);
    RTF_ASSERT(restart_for_settings(c, off));
    RTF_ASSERT(restart_for_settings(off, c));

    auto null_again = camera();
    null_again.do_motion_detection.clear();
    RTF_ASSERT(!restart_for_settings(c, null_again));
}

// The keeper starts a camera from one read of the devices and compares it with another: both must say the same.
void test_r_settings_change::test_a_camera_read_back_is_the_same()
{
    devices_fixture f("r_settings_change_read_back");
    auto assigned = f.devices->get_assigned_cameras();
    RTF_ASSERT_EQUAL(assigned.size(), (size_t)1);
    auto added = f.devices->get_assigned_cameras_added({});
    RTF_ASSERT_EQUAL(added.size(), (size_t)1);

    RTF_ASSERT(!restart_for_settings(assigned.front(), f.saved()));
    RTF_ASSERT(!restart_for_settings(added.front(), f.saved()));

    // And after it was saved again as it is.
    f.devices->save_camera(f.saved());
    RTF_ASSERT(!restart_for_settings(assigned.front(), f.saved()));
}

// What Revere's page and the app send: every setting, whichever was changed.
void test_r_settings_change::test_settings_saved_through_the_api()
{
    devices_fixture f("r_settings_change_api");
    r_started_from started;
    RTF_ASSERT(started.differs(f.saved()));    // never started
    started.started(f.saved());
    RTF_ASSERT(!started.differs(f.saved()));

    auto save = [&](bool pruning, int hours, const string& tier) {
        query_update_camera_properties(f.dir, *f.devices, "cam-1", false, pruning, hours, tier, string("camera"), r_nullable<string>(), string("main"));
    };
    // The first save writes out what was unset before: those are changes.
    save(false, 24, "auto");
    RTF_ASSERT(started.differs(f.saved()));
    started.started(f.saved());

    save(false, 24, "auto");        // nothing changed
    RTF_ASSERT(!started.differs(f.saved()));
    save(true, 72, "auto");         // only how long it's kept
    RTF_ASSERT(!started.differs(f.saved()));

    // Two changes in a row, both saved before the camera starts again: it starts with both, and the second has nothing
    // left to change.
    save(true, 72, "3");
    save(true, 48, "2");
    RTF_ASSERT(started.differs(f.saved()));
    started.started(f.saved());
    RTF_ASSERT(!started.differs(f.saved()));
    RTF_ASSERT(f.saved().motion_tier.value() == "2");
}

// The recording's own copy of such a camera has the smaller stream's address in it, so it's compared as saved instead.
void test_r_settings_change::test_a_camera_recorded_from_its_smaller_stream()
{
    auto saved = camera();
    saved.record_from.set_value("sub");
    RTF_ASSERT(restart_for_settings(recording_camera(saved, false), saved));

    r_started_from started;
    started.started(saved);
    RTF_ASSERT(!started.differs(saved));
    saved.min_continuous_recording_hours.set_value(48);
    RTF_ASSERT(!started.differs(saved));
    saved.record_from.set_value("main");
    RTF_ASSERT(started.differs(saved));
}
