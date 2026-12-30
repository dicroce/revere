#ifndef _r_vss_r_talk_manager_h
#define _r_vss_r_talk_manager_h

#include "r_disco/r_camera.h"
#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace r_vss
{

class r_backchannel;

// Talking to doorbells and cameras with a speaker (r_system_plugin.h's talk_* host functions): which cameras can, and
// each talk's backchannel.
//
//   - Which can: every camera with a stream address is asked once, with one DESCRIBE for the ONVIF backchannel
//     (probe_backchannel), when it's paired (first seen), and again whenever its stream address, login or model
//     changes. A clean answer is kept with the camera (set_store: cameras.db's camera_talk), so a restart asks nothing
//     it answers; a camera with nothing kept (one paired before this) is asked once. A doorbell (r_disco::camera_kind) that didn't answer is asked again after
//     probe_retry_ms. Any other camera is asked within probe_timeout_ms: one that says it has no backchannel can't talk
//     (final); one that doesn't answer can't talk for now, and is asked again after camera_retry_ms (1 min, 5 min, then
//     every 30). Until it has said it can, a talk on it is refused.
//   - A talk: one per camera; a second open is refused (busy). Its backchannel (r_backchannel) opens as the talk
//     opens, so the first words go out at once, and closes idle_close_ms after its last audio (or after the open, with
//     none), so a doorbell isn't held in talk mode (Reolink's keep their chime quiet while one is open) between a
//     person's words; the next audio opens it again. What it sends goes at the pace it plays (r_talk_pacer). A talk ends at max_talk_ms
//     (the cap), when the camera can't be reached, or when it's closed. Each backchannel open looks the camera up
//     again: one that's been removed, or moved or given another login, ends the talk instead of being sent audio at
//     its old address. Closing a talk, or stopping, cuts a backchannel that's still opening short at once, and lets
//     an open one tear down (about a second) before interrupting it, so neither waits out the camera's timeouts. A talk that ended and was replaced by the next open is closed then.
class r_talk_manager final
{
public:
    struct options
    {
        uint64_t idle_close_ms {10000};
        // Before any audio in the talk: the backchannel, opened as the talk opened, closes this soon if nobody speaks
        // (never later than idle_close_ms), so a talk nobody speaks in doesn't hold the doorbell in talk mode (its
        // chime quiet, a second press muted) for long.
        uint64_t first_idle_close_ms {4000};
        uint64_t max_talk_ms {300000};
        // While the backchannel is open, how often it's checked that the camera is still the one it was opened to.
        uint64_t camera_check_ms {2000};
        uint64_t io_timeout_ms {5000};
        uint64_t probe_every_ms {60000};
        uint64_t probe_retry_ms {300000};
        // A camera that isn't a doorbell is asked within this (never longer than io_timeout_ms): most have no
        // backchannel, so their asking stays short.
        uint64_t probe_timeout_ms {2000};
        // A camera that isn't a doorbell and didn't answer (it may still be starting, after a power cut) is asked again
        // after these waits in turn, the last repeating. A clean answer, backchannel or not, is final.
        std::vector<uint64_t> camera_retry_ms {60000, 300000, 1800000};
        // Input packets kept while the backchannel opens; older ones are dropped. 50 is a second of 20 ms packets.
        size_t max_queued_packets {50};
    };

    using camera_lookup = std::function<r_utils::r_nullable<r_disco::r_camera>(const std::string&)>;
    using camera_list = std::function<std::vector<r_disco::r_camera>()>;
    // Where each camera's capability is kept (r_devices' camera_talk), so it's asked once, when it's paired.
    using capability_load = std::function<std::map<std::string, r_disco::r_camera_talk>()>;
    using capability_save = std::function<void(const std::string&, const r_disco::r_camera_talk&)>;

    R_API r_talk_manager(camera_lookup lookup, camera_list list);
    R_API r_talk_manager(camera_lookup lookup, camera_list list, const options& opts);
    r_talk_manager(const r_talk_manager&) = delete;
    r_talk_manager& operator=(const r_talk_manager&) = delete;
    // stop()s.
    R_API ~r_talk_manager() noexcept;

    // Keeps capabilities in store (before start): one stored for the camera as it is now is used, not asked again.
    R_API void set_store(capability_load load, capability_save save);
    // Starts asking cameras whether they can talk.
    R_API void start();
    // Ends every talk and the asking.
    R_API void stop() noexcept;

    // Whether camera_id can talk: 1 yes, 0 no, -1 not known yet (not asked, or it didn't answer).
    R_API int talk_capable(const std::string& camera_id) const;

    // A new talk on camera_id: its id (never 0), or 0 with error set to R_TALK_UNSUPPORTED, R_TALK_BUSY or
    // R_TALK_UNAVAILABLE (r_system_plugin.h).
    R_API uint64_t open(const std::string& camera_id, int& error);

    // Audio for talk (r_talk_encoder::push's codecs: "opus", or "s16le" at rate). 0 if taken, or the
    // R_TALK_ENDED_* reason the talk is over (r_system_plugin.h); an unknown talk is R_TALK_ENDED_CLOSED.
    R_API int push(uint64_t talk, const std::string& codec, int rate, const uint8_t* data, size_t size);

    // Ends talk at once (its backchannel torn down). An unknown talk is fine.
    R_API void close(uint64_t talk) noexcept;

    // For tests: whether talk's backchannel is open now, and how many backchannel sessions it has had.
    R_API bool backchannel_open(uint64_t talk) const;
    R_API int backchannel_sessions(uint64_t talk) const;

    // For tests: asks the doorbells now (as the background asking does), and returns once done.
    R_API void probe_now();

    struct talk;

private:
    void _probe_entry();
    void _probe_once();
    static void _ask_to_finish(talk& t) noexcept;
    static void _wait_finished(talk& t, std::chrono::steady_clock::time_point deadline) noexcept;

    camera_lookup _lookup;
    camera_list _list;
    capability_load _load;
    capability_save _save;
    std::map<std::string, r_disco::r_camera_talk> _stored;
    bool _stored_loaded {false};
    options _opts;

    mutable std::mutex _lock;
    std::map<uint64_t, std::shared_ptr<talk>> _talks;
    std::map<std::string, uint64_t> _talk_by_camera;
    uint64_t _next_id {1};

    struct capability
    {
        std::string key;        // kind, address and login it was found for
        int can {-1};
        uint64_t retry_at_ms {0};   // set: asked again then (a doorbell or camera that didn't answer)
        size_t failures {0};        // a camera's unanswered asks in a row, for its next wait (camera_retry_ms)
    };
    std::map<std::string, capability> _capable;

    std::mutex _probe_lock;      // one probe pass at a time
    std::condition_variable _probe_cond;
    bool _running {false};
    bool _stopping {false};
    std::thread _probe_thread;
    r_backchannel* _probing {nullptr};   // the probe's DESCRIBE under way, for stop() to interrupt; under _lock
};

}

#endif
