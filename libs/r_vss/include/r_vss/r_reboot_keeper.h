#ifndef __r_vss_r_reboot_keeper_h
#define __r_vss_r_reboot_keeper_h

#include "r_vss/r_camera_reboots.h"
#include "r_disco/r_camera.h"
#include "r_onvif/r_onvif_session.h"
#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include "r_utils/3rdparty/json/json.h"
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

// Rebooting cameras: POST /reboot, each camera's reboot state for /cameras, and the work behind them (r_camera_reboots.h
// for what is kept). A camera is rebooted only with its stored login, only if the camera hasn't refused that login the
// right, and only once per r_camera_reboots' wait. In the background, one camera at a time, it finds out which cameras'
// logins may reboot them, notes when video comes back after a reboot, and reboots a stuck camera that has auto-reboot on.
//
// Stuck: the camera is recording (added and assigned, and not stopped by someone), its stream has had no video for the camera's after_min (from 5
// minutes, so the stream keeper has already tried it again several times, r_restart_backoff.h), with the same stream
// settings throughout and counted from this keeper's start (so never in Revere's first minutes), and its ONVIF device
// service answers an authenticated call now. A camera that's off or unreachable isn't stuck: a reboot couldn't reach it.
// After AUTO_REBOOT_PAUSE_AFTER auto-reboots in a row that video didn't come back after, auto-reboot pauses for the
// camera, with a warning, until someone turns it off and on again or a reboot brings the video back.

namespace r_vss
{

// What it needs from the rest of Revere; tests give their own.
struct r_reboot_keeper_deps
{
    std::function<std::vector<r_disco::r_camera>()> cameras;                                // the added cameras
    std::function<r_utils::r_nullable<r_disco::r_camera>(const std::string&)> camera_by_id;
    std::function<bool(const std::string&)> address_held;    // a different device answers at the camera's address
    std::function<r_onvif::reboot_check(const r_disco::r_camera&)> check;     // r_agent::check_reboot_support
    std::function<r_onvif::reboot_result(const r_disco::r_camera&)> reboot;   // r_agent::reboot_camera
    std::function<std::map<std::string, bool>()> receiving_video;              // by camera id (r_stream_status)
    // Cameras whose recording couldn't be set up at all (r_stream_status::failed): a reboot wouldn't help. Optional.
    std::function<std::set<std::string>()> failed_streams;
    std::function<int64_t()> now_ms;
};

// An answer to POST /reboot: the HTTP status and the JSON body.
struct reboot_reply
{
    int status {200};
    nlohmann::json body;
};

// How often the background pass runs.
constexpr int64_t REBOOT_KEEPER_PASS_MS = 5000;
// Video counts as back after a reboot once the stream is seen without video and then with it, or, for a camera whose
// stream wasn't seen to drop (it came back between two looks), once it has video this long after the reboot.
constexpr int64_t REBOOT_VIDEO_UP_AFTER_MS = 3LL * 60 * 1000;
// A reboot that video hasn't come back after in this long is left at that (it counts as one without video).
constexpr int64_t REBOOT_VIDEO_WATCH_MS = 2LL * 60 * 60 * 1000;

class r_reboot_keeper
{
public:
    R_API r_reboot_keeper(r_camera_reboots& store, r_reboot_keeper_deps deps);
    R_API ~r_reboot_keeper() noexcept;

    R_API void start();
    R_API void stop();

    // POST /reboot {camera_id, action?, auto?, after_min?}. action "get" (the default) answers the camera's state,
    // finding out first whether its login may reboot it if that's due; "set_auto" sets the preference (auto: true, false
    // or null for the default, off) and, if given, after_min (5 to 60, or null); "reboot" reboots it now (reboot()).
    // A failure is {error, code}: 400 bad_request (an empty object too: the cloud plugin asks that to find the route),
    // 404 unknown_camera, 409 address_held or not_supported (with reason), 429 rate_limited (with wait_s), 502
    // camera_error (with reason).
    R_API reboot_reply request(const std::string& body);

    // Reboots the camera if it may be: not within its wait, not a camera whose login was refused the right (nor, for
    // "auto", one not known to have it). The answer is its state plus {sent: true, result, message}, or a failure as
    // request()'s. A reboot that went out is kept (r_camera_reboots::record) and logged, and so is a SystemReboot
    // that got no answer, since the camera may be restarting.
    R_API reboot_reply reboot(const r_disco::r_camera& camera, const std::string& trigger);

    // Whether the camera's login may reboot it: what was found, or asked now if that's due. A camera with no ONVIF
    // address or no stored login is not_supported without asking (no_onvif, no_credentials).
    R_API camera_reboot_support support_now(const r_disco::r_camera& camera);

    // The camera's state as kept, asking the camera nothing (for /cameras).
    R_API nlohmann::json state(const std::string& camera_id) const;

    // One background pass: notes video back after reboots, reboots a stuck camera with auto-reboot on (at most one a
    // pass), asks one camera whose support is due, and forgets removed cameras. The thread runs it every
    // REBOOT_KEEPER_PASS_MS; tests call it. One pass at a time.
    R_API void pass();

private:
    static reboot_reply _failure(int status, const std::string& code, const std::string& error);
    void _run();

    r_camera_reboots& _store;
    r_reboot_keeper_deps _deps;

    std::mutex _reboot_m;                      // one reboot decision at a time, so two can't both pass the wait
    std::mutex _seen_m;
    std::map<std::string, bool> _seen_down;    // since the camera's last reboot: its stream was seen without video
    size_t _next_check {0};                    // where the background checks go on from

    // A camera with auto-reboot on, while its stream has no video (pass() only).
    struct stuck
    {
        int64_t since {0};       // no video since then, with these settings
        std::string config;      // its stream_config_hash
        int64_t next_try {0};    // its ONVIF service didn't answer, or the reboot failed: not before then
    };
    std::map<std::string, stuck> _stuck;
    void _auto_reboots(const std::vector<r_disco::r_camera>& cameras, std::map<std::string, bool>& receiving, bool fetched, int64_t now);

    std::mutex _run_m;
    std::condition_variable _run_cv;
    bool _running {false};
    std::thread _thread;
};

}

#endif
