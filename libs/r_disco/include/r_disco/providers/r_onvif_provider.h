
#ifndef r_disco_r_onvif_provider_h
#define r_disco_r_onvif_provider_h

#include "r_disco/r_discovery_health.h"
#include "r_disco/r_stream_config.h"
#include "r_disco/r_sweep_backoff.h"
#include "r_utils/r_nullable.h"
#include "r_utils/r_macro.h"
#include "r_onvif/r_onvif_session.h"

#include <chrono>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace r_disco
{

class r_agent;

// A PTZ action a client asked for. op picks the operation; the rest carry its
// parameters. Velocities are normalized to [-1,1] (0 = no motion on that axis).
struct r_ptz_command
{
    enum class op_t { move, stop, goto_preset, list_presets };
    op_t op {op_t::stop};
    float pan {0.f};
    float tilt {0.f};
    float zoom {0.f};
    std::string timeout;          // move: optional xs:duration ("PT1S"); empty = none
    std::string preset_token;     // goto_preset
    std::string profile_token;    // optional; empty = the camera's first media profile
};

// A PTZ failure with a short code a client can act on: "no_ptz" (the camera has
// no ONVIF PTZ service), "unreachable" (no ONVIF device service answers), or
// "camera_error" (the camera refused or failed the command).
class r_ptz_error : public std::runtime_error
{
public:
    r_ptz_error(const std::string& code, const std::string& what) : std::runtime_error(what), _code(code) {}
    const std::string& code() const { return _code; }
private:
    std::string _code;
};

// "Flip picture" (r_onvif::onvif_video_flip): read it, or set it to flip. Failures throw r_ptz_error, with
// "unsupported" for a set on a camera that offers no Rotate ON.
struct r_imaging_command
{
    enum class op_t { get, set_flip };
    op_t op {op_t::get};
    bool flip {false};
    std::string profile_token;    // optional; empty = the camera's first media profile
};

// The outcome of a PTZ action. presets is filled only for list_presets. The
// capability flags report which continuous-move axes the camera's PTZ node
// actually supports; they are queried on the list_presets probe, and null for
// the other ops and whenever the camera didn't say (GetNodes failed, or listed
// no SupportedPTZSpaces): unknown, which a client must not read as "can't".
struct r_ptz_result
{
    std::vector<r_onvif::onvif_ptz_preset> presets;
    r_utils::r_nullable<bool> supports_pan_tilt;
    r_utils::r_nullable<bool> supports_zoom;
};

class r_onvif_provider
{
public:
    R_API r_onvif_provider(const std::string& top_dir, r_agent* agent);
    R_API ~r_onvif_provider();

    // should_continue, if set, is polled during the (blocking, multi-interface)
    // ONVIF discovery sweep; returning false aborts it early so a shutting-down
    // caller isn't forced to wait it out. Empty = run to completion.
    R_API std::vector<r_stream_config> poll(const std::function<bool()>& should_continue = {});

    // onvif_port/onvif_protocol: where the camera's device service was last
    // found (r_camera::onvif_port); null when unknown. Checked, and found again
    // if stale (r_onvif::find_device_service).
    R_API std::vector<r_onvif::onvif_profile_info> get_camera_profiles(
        const std::string& ipv4,
        const std::string& xaddrs,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        r_utils::r_nullable<int> onvif_port = r_utils::r_nullable<int>(),
        r_utils::r_nullable<std::string> onvif_protocol = r_utils::r_nullable<std::string>()
    );

    // Perform a PTZ action against the camera's ONVIF PTZ service. For
    // list_presets the result carries the camera's presets and PTZ-axis
    // capabilities; the other ops return an empty result. Throws r_ptz_error if
    // the camera has no PTZ service, can't be reached, or rejects the command.
    // The camera's ONVIF session (endpoint, PTZ service, profile and the SOAP
    // version and auth it settled on) is kept between commands, so a move is one
    // request to the camera; commands to one camera run one at a time, and don't
    // wait on camera interrogation. Safe to call from any thread.
    // How many timed Stops are waiting, across cameras (for tests).
    R_API size_t pending_ptz_stops();

    R_API r_ptz_result ptz_control(
        const std::string& ipv4,
        const std::string& xaddrs,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        const r_ptz_command& cmd,
        r_utils::r_nullable<int> onvif_port = r_utils::r_nullable<int>(),
        r_utils::r_nullable<std::string> onvif_protocol = r_utils::r_nullable<std::string>()
    );

    // Read or set the camera's picture flip (r_imaging_command), and return it as it now is: as read back, or, on a
    // camera that restarts to apply a change (reboot), as set. A setting change is rare, so each call opens the
    // camera afresh; it needs no PTZ service. Throws r_ptz_error ("unreachable", "unsupported", "camera_error").
    R_API r_onvif::onvif_video_flip imaging_control(
        const std::string& ipv4,
        const std::string& xaddrs,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        const r_imaging_command& cmd,
        r_utils::r_nullable<int> onvif_port = r_utils::r_nullable<int>(),
        r_utils::r_nullable<std::string> onvif_protocol = r_utils::r_nullable<std::string>()
    );

    // Whether the camera's stored login may reboot it (r_onvif_cam::check_reboot_support), without rebooting it. Doesn't
    // throw: no ONVIF device service answering is unknown (no_answer), as is anything else that goes wrong (error).
    R_API r_onvif::reboot_check check_reboot_support(
        const std::string& ipv4,
        const std::string& xaddrs,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        r_utils::r_nullable<int> onvif_port = r_utils::r_nullable<int>(),
        r_utils::r_nullable<std::string> onvif_protocol = r_utils::r_nullable<std::string>()
    );

    // Reboots the camera with its stored login (r_onvif_cam::system_reboot), sent once. Doesn't throw: no ONVIF device
    // service answering is nothing sent (unknown, no_answer), and an error before it went out is nothing sent (error).
    R_API r_onvif::reboot_result reboot_camera(
        const std::string& ipv4,
        const std::string& xaddrs,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        r_utils::r_nullable<int> onvif_port = r_utils::r_nullable<int>(),
        r_utils::r_nullable<std::string> onvif_protocol = r_utils::r_nullable<std::string>()
    );

    // Set the camera's clock to this computer's (r_onvif_cam::sync_system_date_and_time) and return how far off it
    // was and is. Each call opens the camera afresh. Throws r_ptz_error: "unreachable" (no ONVIF device service
    // answers), "not_authorized" (the camera refused the account: changing the time usually needs an admin), or
    // "camera_error" (the camera refused or didn't keep the time; what() says which).
    R_API r_onvif::onvif_time_sync sync_camera_time(
        const std::string& ipv4,
        const std::string& xaddrs,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        r_utils::r_nullable<int> onvif_port = r_utils::r_nullable<int>(),
        r_utils::r_nullable<std::string> onvif_protocol = r_utils::r_nullable<std::string>()
    );

    R_API void interrogate_camera(
        r_stream_config& sc,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        const std::string& preferred_profile_token = "",
        bool force = false, // skip the "skip if already recording" guard; used by background re-interrogation
        std::shared_ptr<r_onvif::r_onvif_interrupt> interrupt = nullptr  // when interrupted, it soon fails
    );

    R_API r_utils::r_nullable<r_stream_config> interrogate_camera(
        const std::string& id,
        const std::string& camera_name,
        const std::string& ipv4,
        const std::string& xaddrs,
        const std::string& address,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        const std::string& preferred_profile_token = "",
        r_utils::r_nullable<int> onvif_port = r_utils::r_nullable<int>(),
        r_utils::r_nullable<std::string> onvif_protocol = r_utils::r_nullable<std::string>()
    );

    // Drop the cached interrogation result for an id so the next
    // interrogate_camera() call re-queries the camera. Used after detecting
    // a network change (IP/port) so we don't return a stale rtsp_url.
    R_API void invalidate_cache(const std::string& id);

    // Empty, or why new cameras may not be appearing (r_discovery_health): cameras answer direct probes and none
    // answers multicast discovery, pass after pass.
    R_API std::string discovery_warning() const { return _discovery_health.warning(); }

private:
    std::vector<r_stream_config> _fetch_configs(const std::string& top_dir, const std::function<bool()>& should_continue);
    std::string _top_dir;
    r_discovery_health _discovery_health;
    r_sweep_backoff _sweep_backoff;
    r_agent* _agent;

    struct _r_onvif_provider_cache_entry
    {
        std::chrono::steady_clock::time_point created;
        std::string preferred_profile_token;    // asked for
        r_stream_config config;
    };

    struct _r_onvif_cam_hints
    {
        r_onvif::soap_version soap_ver;
        r_onvif::auth_mode auth_mode;
    };

    // What a camera answered within the last hour, when that profile (empty: the largest) was asked for. False when it
    // has to be asked.
    bool _cached(const std::string& id, const std::string& preferred_profile_token, r_stream_config& config);
    _r_onvif_cam_hints _hints(const std::string& id);
    void _remember(const std::string& id, const std::string& preferred_profile_token, const r_stream_config& config, const _r_onvif_cam_hints& hints);

    // Cameras are asked from the discovery thread and from workers of the agent at the same time.
    std::mutex _known_lock;
    std::map<std::string, _r_onvif_provider_cache_entry> _cache;
    std::map<std::string, _r_onvif_cam_hints> _negotiated_params;

    // One camera's PTZ session, kept between commands (ptz_control). lock
    // serializes that camera's commands; cam is null until the first command,
    // and again after a failure, so the next one starts over.
    struct _ptz_session
    {
        std::mutex lock;
        std::string credentials;
        std::unique_ptr<r_onvif::r_onvif_cam> cam;
        std::string ptz_service;
        std::string profile_token;
        // Counts this camera's commands, so a Stop scheduled by a move knows
        // whether anything came after it.
        uint64_t commands {0};
        // What GetNodes (or GetConfigurations) said when the session opened: the axes the camera drives.
        r_onvif::onvif_ptz_caps caps;
        // The camera advertises a PTZ service but has no PTZ (no usable node, or it said ActionNotSupported): every PTZ
        // command answers "no_ptz" without asking the camera, until this many ms on the steady clock (ptz_none_valid).
        // 0: not known to be without PTZ.
        int64_t none_since_ms {0};
    };
    void _open_ptz_session(
        _ptz_session& session,
        const std::string& ipv4,
        const std::string& xaddrs,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        r_utils::r_nullable<int> onvif_port,
        r_utils::r_nullable<std::string> onvif_protocol
    );
    r_ptz_result _run_ptz(_ptz_session& session, const r_ptz_command& cmd);
    std::mutex _ptz_sessions_lock;
    std::map<std::string, std::shared_ptr<_ptz_session>> _ptz_sessions;

    // A move's timeout, kept by Revere too: a Stop sent when it runs out,
    // unless another command for the camera came first. A camera that ignores
    // ContinuousMove's Timeout (Tapo), or a client's Stop that never arrives,
    // then still ends the move. One thread, started with the first move.
    struct _ptz_deadline
    {
        std::weak_ptr<_ptz_session> session;
        uint64_t command {0};
        std::string profile_token;
        std::chrono::steady_clock::time_point at;
    };
    void _drop_ptz_stops(const std::shared_ptr<_ptz_session>& session);
    void _schedule_ptz_stop(const std::shared_ptr<_ptz_session>& session, uint64_t command, const r_ptz_command& cmd);
    void _ptz_stopper_loop();
    std::mutex _ptz_deadlines_lock;
    std::condition_variable _ptz_deadlines_cv;
    std::vector<_ptz_deadline> _ptz_deadlines;
    std::thread _ptz_stopper;
    bool _ptz_stopper_done {false};
};

// How long a camera found to have no PTZ is not asked again. A firmware update can add one, so it isn't for ever.
constexpr int64_t PTZ_NONE_TTL_MS = 60LL * 60 * 1000;

// Whether a camera found at none_since_ms (steady clock; 0 never) is still taken to have no PTZ at now_ms.
inline bool ptz_none_valid(int64_t none_since_ms, int64_t now_ms)
{
    return none_since_ms > 0 && now_ms >= none_since_ms && now_ms - none_since_ms < PTZ_NONE_TTL_MS;
}

// The longest ContinuousMove Timeout taken, and its longest text.
constexpr int64_t PTZ_TIMEOUT_MAX_MS = 24LL * 60 * 60 * 1000;
constexpr size_t PTZ_TIMEOUT_MAX_CHARS = 32;

// A ContinuousMove Timeout ("PT1S", "PT1.5S", "PT1M2S", "PT1H") in milliseconds; null
// for an empty or unreadable one, one under a millisecond or over PTZ_TIMEOUT_MAX_MS,
// or one longer than PTZ_TIMEOUT_MAX_CHARS.
R_API r_utils::r_nullable<int64_t> ptz_timeout_ms(const std::string& timeout);

}

#endif
