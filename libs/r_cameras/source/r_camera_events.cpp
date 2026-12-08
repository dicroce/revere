#include "r_cameras/r_camera_events.h"
#include "r_cameras/r_camera_events_chain.h"
#include "r_cameras/onvif/r_onvif_events.h"
#include "r_cameras/reolink/r_reolink_api.h"
#include "r_cameras/reolink/r_reolink_events.h"
#include <cctype>

using namespace r_cameras;
using namespace std;

bool r_cameras::camera_events_wanted(const r_disco::r_camera& camera)
{
    return !camera.ipv4.is_null() && !camera.ipv4.value().empty() &&
           !camera.xaddrs.is_null() && !camera.xaddrs.value().empty();
}

bool r_cameras::reolink_api_worth_trying(const r_disco::r_camera& camera)
{
    if (camera.manufacturer.is_null())
        return false;
    string m;
    for (char c : camera.manufacturer.value())
        m.push_back((char)tolower((unsigned char)c));
    return m.find("reolink") != string::npos;
}

bool r_cameras::reolink_probe(const r_disco::r_camera& camera, int port)
{
    if (!reolink_api_worth_trying(camera) || camera.ipv4.is_null() || camera.ipv4.value().empty())
        return false;
    try
    {
        r_reolink_client(camera.ipv4.value(), camera.rtsp_username, camera.rtsp_password, port).poll();
        return true;
    }
    catch (...)
    {
        return false;
    }
}

unique_ptr<r_camera_events> r_cameras::make_camera_events(const r_disco::r_camera& camera, r_camera_events::transition_fn on_transition)
{
    if (!camera_events_wanted(camera))
        return nullptr;

    // ONVIF first; Reolink's own API when ONVIF stops answering and the camera
    // is a Reolink: it says so, and its API answers a poll.
    auto tag = camera.friendly_name.is_null() ? camera.id : camera.friendly_name.value();
    return make_unique<r_camera_events_chain>(
        [camera](r_camera_events::transition_fn t) -> unique_ptr<r_camera_events> { return make_unique<r_onvif_events>(camera, std::move(t)); },
        [camera](r_camera_events::transition_fn t) -> unique_ptr<r_camera_events> { return make_unique<r_reolink_events>(camera, std::move(t)); },
        [camera]() { return reolink_probe(camera); },
        std::move(on_transition), tag);
}
