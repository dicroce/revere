#ifndef __r_vss_r_substream_setup_h
#define __r_vss_r_substream_setup_h

#include "r_disco/r_camera.h"
#include "r_utils/r_nullable.h"
#include "r_utils/r_macro.h"
#include <chrono>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <thread>

namespace r_vss
{

// A camera's smaller stream, changed from elsewhere than this computer's own window (POST /camera_substream): turned
// on or off, the stream to record from, and whether motion is found in the smaller stream (sub_analysis). Turning it
// on, or choosing to record from it while it isn't working, sets it up: the camera is asked for its smaller stream, the stream is tested, and what was found is saved. That takes
// seconds, so it runs behind the request, which is answered at once; the camera reads as sub_status "pending" until
// it is done.

// What was asked: sub_mode "on" or "off", record_from "main" or "sub", sub_analysis (motion found in the smaller
// stream); any may be left out, not all.
struct substream_change
{
    r_utils::r_nullable<std::string> sub_mode;
    r_utils::r_nullable<std::string> record_from;
    r_utils::r_nullable<bool> sub_analysis;
};

// What it comes to for a camera as stored.
struct substream_change_plan
{
    // false: nothing is done, and `code` says why: "invalid" (not a change that can be asked), "busy" (a setup is
    // under way for the camera), "no_substream" (the camera can't be asked for one: it was added by its address),
    // "substream_off" (motion in the smaller stream was asked of a camera whose smaller stream isn't on and working,
    // without asking for the stream too), "no_camera".
    bool ok {true};
    std::string code;
    // The smaller stream is turned off. A camera set to record from it goes back to its main stream.
    bool turn_off {false};
    // The smaller stream has to be found and tested first.
    bool set_up {false};
    // The stream to record from, when that changes. "sub" with set_up is stored once the setup has found a stream
    // that works, and not at all when it hasn't; anything else is stored at once.
    r_utils::r_nullable<std::string> record_from;
    // Motion found in the smaller stream, when that was asked. On with set_up is stored once the setup has found a
    // stream that works, and not at all when it hasn't; anything else is stored at once.
    r_utils::r_nullable<bool> sub_analysis;
};

// `busy`: a setup is under way for the camera.
R_API substream_change_plan plan_substream_change(const r_disco::r_camera& camera, const substream_change& change, bool busy);

// The part of a plan that is stored at once, on `camera`. Returns whether anything changed.
R_API bool apply_substream_change(r_disco::r_camera& camera, const substream_change_plan& plan);

// When the setup is done: what it found (`probed`, as r_agent::find_camera_substream left it) goes onto `camera`, as
// stored now, with the plan's record_from and sub_analysis when a stream that works was found.
R_API void finish_substream_setup(r_disco::r_camera& camera, const r_disco::r_camera& probed, const substream_change_plan& plan);

// The camera as it reads while a setup is under way for it: sub_mode "on", sub_status "pending", and set to record
// from the stream, and to find motion where, the setup was asked for.
R_API r_disco::r_camera substream_pending_view(const r_disco::r_camera& camera, const substream_change_plan& plan);

// What r_substream_setups needs from the recorder.
struct substream_setup_hooks
{
    // The camera as stored now; null when there is none.
    std::function<r_utils::r_nullable<r_disco::r_camera>(const std::string& camera_id)> get_camera;
    // Whether a different device answers at the camera's address (r_disco/r_address_check.h): it isn't asked then, and
    // a change that needs asking is refused ("address_held"). None: never.
    std::function<bool(const std::string& camera_id)> address_held;
    // Looks for the camera's smaller stream and records the outcome on it (r_agent::find_camera_substream with the
    // camera's credentials). Blocks for seconds. May throw: the camera then has none ("couldn't ask the camera").
    std::function<void(r_disco::r_camera& camera)> find;
    std::function<void(const r_disco::r_camera& camera)> save_camera;
    // After a save: the camera's recording is started again on its settings as they are now.
    std::function<void(const std::string& camera_id)> changed;
};

// How long after a change here a camera's recording is taken to be starting again: substream_setup_hooks::changed
// stops it, and the stream keeper starts it on its next pass, a couple of seconds later.
constexpr std::chrono::seconds SUBSTREAM_RESTART_GRACE {10};

// The setups under way, one at most for a camera.
class r_substream_setups final
{
public:
    R_API r_substream_setups(const substream_setup_hooks& hooks);
    // As stop().
    R_API ~r_substream_setups() noexcept;

    r_substream_setups(const r_substream_setups&) = delete;
    r_substream_setups& operator=(const r_substream_setups&) = delete;

    // Does what was asked for the camera: stores what can be stored at once, and starts a setup when one is needed.
    // The plan says what was done, or why nothing was. One change at a time for a camera: another meanwhile is
    // "busy", and so is any after stop(). The hooks are called without the setups' lock held, so a slow save or
    // restart doesn't hold up view().
    R_API substream_change_plan request(const std::string& camera_id, const substream_change& change);

    // The camera as it reads now: as given, or its pending view while a setup is under way for it.
    R_API r_disco::r_camera view(const r_disco::r_camera& camera) const;

    R_API bool busy(const std::string& camera_id) const;

    // Whether a change made here restarted the camera's recording within SUBSTREAM_RESTART_GRACE before `now`: for
    // that long the camera may have no recording to ask, and is starting, not stopped.
    R_API bool restarting(const std::string& camera_id, std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now()) const;

    // Returns when no setup is under way.
    R_API void wait();

    // For the recorder's shutdown, while what the hooks call still answers: no setup is started after it, the ones
    // under way are waited for, and one that finishes looking after it saves nothing and calls no hook (the
    // recording it would start again is being stopped).
    R_API void stop();

private:
    // A camera's change under way: claimed by request() while it stores what it can, then, for a setup, its worker.
    struct setup
    {
        substream_change_plan plan;
        // The camera reads as pending (a setup, from the moment it is known to be one).
        bool pending {false};
        std::thread worker;
        bool done {false};
    };

    void _run(const std::string& camera_id, r_disco::r_camera camera, const substream_change_plan& plan);
    // Joins the setups that are done; the caller holds _m.
    void _reap();
    void _release(const std::string& camera_id);
    // After hooks.changed, without _m held.
    void _restarted(const std::string& camera_id);

    substream_setup_hooks _hooks;
    mutable std::mutex _m;
    std::map<std::string, setup> _setups;
    // When each camera's recording was last restarted by a change here.
    std::map<std::string, std::chrono::steady_clock::time_point> _restarted_at;
    bool _stopped {false};
};

}

#endif
