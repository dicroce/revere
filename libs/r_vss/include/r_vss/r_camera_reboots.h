#ifndef __r_vss_r_camera_reboots_h
#define __r_vss_r_camera_reboots_h

#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include "r_utils/3rdparty/json/json.h"
#include <cstdint>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

// Rebooting a camera whose stream is stuck (ONVIF SystemReboot, r_onvif_session.h): what Revere keeps about it.
//
// Each camera's auto-reboot preference and the reboots it was sent are kept in one JSON file (config/camera_reboots.json),
// so the limit holds across a restart. Whether its login may reboot it is kept in memory only, and found again after a
// restart. r_reboot_keeper.h acts on all of it; the state each camera reports is the one the cloud plugin passes on
// (revere_cloud's camera_reboot.h):
//
//   {support: "supported" | "not_supported" | "unknown", reason: <one word>,
//    auto: {setting: true | false | null, on: <bool>, after_min: <int>, paused: <bool>},
//    last: null | {at_ms, trigger: "auto" | "manual", result: <one word>, video_back_ms: <int> | null},
//    wait_s: <int, 0 when a reboot may go now>}

namespace r_vss
{

// One reboot per camera per 30 minutes, auto and manual alike. A reboot that video didn't come back after doubles the
// wait after the next one (30 minutes, 1 hour, 2 hours, ...), up to 6 hours; video coming back puts it back to 30.
constexpr int64_t REBOOT_WAIT_MS = 30LL * 60 * 1000;
constexpr int64_t REBOOT_MAX_WAIT_MS = 6LL * 60 * 60 * 1000;

// Auto-reboot is off unless someone turns it on for the camera. It reboots a camera whose stream has delivered no video
// for after_min minutes (AUTO_REBOOT_AFTER_MIN unless set, from 5 to 60), and pauses after AUTO_REBOOT_PAUSE_AFTER
// reboots in a row that video didn't come back after.
constexpr int AUTO_REBOOT_AFTER_MIN = 10;
constexpr int AUTO_REBOOT_MIN_AFTER_MIN = 5;
constexpr int AUTO_REBOOT_MAX_AFTER_MIN = 60;
constexpr int AUTO_REBOOT_PAUSE_AFTER = 3;

// An unknown answer to "may this login reboot the camera" is asked again after this long. A supported or not_supported
// answer holds until the camera's login changes.
constexpr int64_t REBOOT_UNKNOWN_RECHECK_MS = 10LL * 60 * 1000;

// How many reboots are kept for each camera.
constexpr size_t REBOOT_HISTORY = 20;

struct camera_reboot_record
{
    int64_t at_ms {0};
    std::string trigger;      // "auto" or "manual"
    std::string result;       // one word: the camera's answer (r_onvif::reboot_check's reason: rebooted, no_answer, ...)
    std::string message;      // the camera's own words, if it said any (at most r_onvif::REBOOT_MAX_MESSAGE bytes)
    r_utils::r_nullable<int64_t> video_back_ms;   // how long after at_ms video came back; null until it has
};

struct camera_reboot_support
{
    std::string support {"unknown"};   // "supported", "not_supported" or "unknown"
    std::string reason {"not_checked"}; // one word (r_onvif::reboot_check's reason), or not_checked before any check
};

class r_camera_reboots
{
public:
    // Reads the file at path; a missing or unreadable one is a start with nothing kept.
    R_API explicit r_camera_reboots(const std::string& path);

    // What identifies a camera's login without keeping it: a hash of the user name and password. A support verdict
    // holds only while this is the same.
    R_API static std::string login_key(const r_utils::r_nullable<std::string>& username, const r_utils::r_nullable<std::string>& password);

    // The auto-reboot preference: true (on), false (off) or null (the default, off). Anything but on clears a pause, so
    // turning it off and on again restarts it after a pause.
    R_API void set_auto(const std::string& camera_id, r_utils::r_nullable<bool> setting);
    R_API r_utils::r_nullable<bool> auto_setting(const std::string& camera_id) const;
    R_API bool auto_on(const std::string& camera_id) const;
    // The stuck window in minutes: null for the default. False, and nothing changes, outside 5 to 60.
    R_API bool set_after_min(const std::string& camera_id, r_utils::r_nullable<int> after_min);
    R_API int after_min(const std::string& camera_id) const;
    // Auto-reboot held back after AUTO_REBOOT_PAUSE_AFTER auto-reboots in a row without video. Cleared by video coming
    // back after a reboot (a manual one too), or by the preference being set to anything but on.
    R_API void pause(const std::string& camera_id);
    R_API bool paused(const std::string& camera_id) const;

    // How long, in ms, until the camera may be rebooted again; 0 when it may be now.
    R_API int64_t wait_ms(const std::string& camera_id, int64_t now_ms) const;
    // A reboot that was sent. The oldest past REBOOT_HISTORY go.
    R_API void record(const std::string& camera_id, const camera_reboot_record& r);
    // Video came back at now_ms: noted on the camera's last reboot if it hasn't been (true then), and a pause cleared.
    R_API bool video_back(const std::string& camera_id, int64_t now_ms);
    R_API r_utils::r_nullable<camera_reboot_record> last(const std::string& camera_id) const;
    // How many of the camera's latest reboots video hasn't come back after.
    R_API int without_video_in_a_row(const std::string& camera_id) const;
    // The same, counting only auto-reboots, and only those since auto-reboot was last set to anything but on (so a
    // pause cleared that way starts the count again): what pauses auto-reboot at AUTO_REBOOT_PAUSE_AFTER.
    R_API int auto_without_video_in_a_row(const std::string& camera_id) const;

    // The camera's support as last found, for the login it was found with. support() is null when it's due to be
    // asked: never asked, unknown for REBOOT_UNKNOWN_RECHECK_MS, or asked with another login. known_support() is what
    // was found last whatever its age, or not_checked.
    R_API void set_support(const std::string& camera_id, const camera_reboot_support& s, const std::string& login_key, int64_t now_ms);
    R_API r_utils::r_nullable<camera_reboot_support> support(const std::string& camera_id, const std::string& login_key, int64_t now_ms) const;
    R_API camera_reboot_support known_support(const std::string& camera_id) const;

    // The camera's state, in the shape above.
    R_API nlohmann::json state(const std::string& camera_id, int64_t now_ms) const;

    // Drops what's kept for cameras that aren't in ids (removed ones).
    R_API void keep_only(const std::set<std::string>& ids);

private:
    struct camera
    {
        r_utils::r_nullable<bool> setting;
        r_utils::r_nullable<int> after_min;
        bool paused {false};
        int64_t streak_from_ms {0};                  // auto_without_video_in_a_row counts reboots from here on
        std::vector<camera_reboot_record> history;   // oldest first
    };
    struct support_seen
    {
        camera_reboot_support support;
        std::string login_key;
        int64_t at_ms {0};
    };

    void _load();
    void _save() const;    // with _m held
    int64_t _wait_ms(const camera& c, int64_t now_ms) const;
    int _without_video(const camera& c) const;

    std::string _path;
    mutable std::mutex _m;
    std::map<std::string, camera> _cameras;
    std::map<std::string, support_seen> _support;
};

}

#endif
