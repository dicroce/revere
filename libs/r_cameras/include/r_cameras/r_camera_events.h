
#ifndef __r_cameras_r_camera_events_h
#define __r_cameras_r_camera_events_h

#include "r_disco/r_camera.h"
#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// What Revere needs from a camera's own detection, whichever way the camera
// provides it (ONVIF pull point today; vendor APIs behind the same interface).
// Shaped by what Revere consumes, not by what cameras can do: motion and
// object classes starting and ending, and whether that is working.
namespace r_cameras
{

// A start or end the camera reported.
struct r_camera_transition
{
    std::string what;        // "motion", or a class: "person", "vehicle", "animal", "package", "visitor", "face"
    bool active {false};     // true = started, false = ended
    std::string topic;       // where it came from in the camera's terms (an ONVIF topic, an API field)
    std::string source;      // the camera's video source, when it has several ("" for motion)
};

// A camera-reported span: motion or a class, on Revere's clock (camera
// clocks are often wrong), end_ms 0 while it is still going.
struct r_camera_span
{
    std::string what;
    int64_t start_ms {0};
    int64_t end_ms {0};
};

struct r_camera_events_status
{
    std::string source;                 // where events come from: "onvif", "reolink"
    bool up {false};                    // events are flowing (subscribed, polling...)
    // This subscription has answered at least once: a pull came back (even empty), a notification arrived, a poll
    // worked. An ONVIF subscription is up as soon as the camera accepts it, before a pull has worked.
    bool answered {false};
    // The source's own word for it: for ONVIF "starting", "subscribed",
    // "down" (retrying), "no events" (the camera has no events service), "not supported" (the camera said it doesn't
    // support the subscription: asked again only every few hours), "stopped".
    std::string state {"starting"};
    int port {0};
    std::string motion_topic;           // the camera's last motion topic or field to go active; empty until one has
    std::vector<std::string> classes;   // detection classes the camera has reported on
    int64_t last_event_ms {0};          // when the camera last reported a change
    int64_t failures {0};
    std::string last_error;
    // The camera's clock less Revere's, in ms, as the camera last gave it (ONVIF: GetSystemDateAndTime as the
    // subscription connected, then hourly and after read_clock(), to the second); null until it has. The times a
    // camera writes itself (a doorbell's ring email) are on its clock.
    r_utils::r_nullable<int64_t> clock_offset_ms;

    // The camera has no events to give, as far as anyone can tell (no service, or it said it can't): not "down", which
    // is a camera that is expected back.
    bool unavailable() const { return !up && (state == "no events" || state == "not supported"); }
};

// One camera's events, on a thread of its own. start() begins; request_stop()
// returns at once; destroying it waits for the thread.
class r_camera_events
{
public:
    // Called with each start and end, on the events' thread, outside any lock.
    using transition_fn = std::function<void(const r_camera_transition&)>;

    virtual ~r_camera_events() noexcept = default;

    virtual void start() = 0;
    virtual void request_stop() = 0;
    // The same, and nothing more is sent: a source that would tell the camera (an ONVIF Unsubscribe) doesn't.
    // For when another device may be at the camera's address.
    virtual void request_stop_silently() { request_stop(); }
    virtual r_camera_events_status status() const = 0;

    // Spans that started at or after since_ms, oldest first.
    virtual std::vector<r_camera_span> spans(int64_t since_ms = 0) const = 0;

    // The camera's clock may have moved (Revere just set it): read it again soon, for status().clock_offset_ms. Returns
    // at once. Nothing for a source that doesn't read the camera's clock.
    virtual void read_clock() {}
};

// Whether Revere can get events from this camera: an ONVIF camera (not one
// added by RTSP URL) with an address.
R_API bool camera_events_wanted(const r_disco::r_camera& camera);

// Whether the camera says it is a Reolink: its ONVIF device information's
// manufacturer or model names Reolink, or the model is an RLC- or RLN- one
// (any case). Reolink's own API takes the camera's login in the URL, over
// plain HTTP: only a camera that says it is a Reolink is ever sent it.
R_API bool reolink_api_worth_trying(const r_disco::r_camera& camera);

// make_camera_events' probe for the Reolink fallback: false at once, with
// nothing sent, for a camera that doesn't say it is a Reolink; otherwise
// whether Reolink's API at the camera's address and port answers a poll.
R_API bool reolink_probe(const r_disco::r_camera& camera, int port = 80);

// The events for a camera (null if camera_events_wanted() is false): ONVIF,
// with Reolink's API as the fallback for a Reolink (see r_camera_events_chain).
R_API std::unique_ptr<r_camera_events> make_camera_events(const r_disco::r_camera& camera, r_camera_events::transition_fn on_transition);

}

#endif
