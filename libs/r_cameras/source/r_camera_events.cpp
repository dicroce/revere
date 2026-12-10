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

static string _lower(const r_utils::r_nullable<string>& s)
{
    string out;
    if (!s.is_null())
        for (char c : s.value())
            out.push_back((char)tolower((unsigned char)c));
    return out;
}

bool r_cameras::reolink_api_worth_trying(const r_disco::r_camera& camera)
{
    // Ours say "REOLINK" as the maker; the model ("RLC-510A", "Reolink Video Doorbell") is checked too.
    auto maker = _lower(camera.manufacturer);
    auto model = _lower(camera.model);
    return maker.find("reolink") != string::npos || model.find("reolink") != string::npos ||
           model.rfind("rlc-", 0) == 0 || model.rfind("rln-", 0) == 0;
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
