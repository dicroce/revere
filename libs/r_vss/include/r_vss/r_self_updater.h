#ifndef _r_vss_r_self_updater_h
#define _r_vss_r_self_updater_h

// Exploratory: the update offer the web UI and the desktop app show, built on r_self_update.h. Off unless
// REVERE_SELF_UPDATE=1. It checks in the background (when Revere starts, once a day after, and when a person asks),
// and installs only an AppImage, only on a person's word: download, check against the signed manifest, swap, then a
// restart starts the new file on trial.

#include "r_utils/r_macro.h"
#include "r_vss/r_self_update.h"
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace r_vss
{

// REVERE_SELF_UPDATE=1, read once.
R_API bool self_update_enabled();

struct r_self_update_status
{
    r_install_kind kind {r_install_kind::unknown};
    std::string running;           // this build's version
    r_update_check check;          // the last check's answer (state off before the first)
    bool checking {false};
    int64_t checked_at_ms {0};     // when the last check ended; 0: none yet
    std::string skipped;           // the version the person chose to skip, if any
    bool installing {false};
    std::string install_error;     // why the last install failed; cleared by the next
    bool restart_needed {false};   // a new version is in place; a restart starts it
    std::string rolled_back;          // a version that was installed and didn't start properly: not offered again
    std::string rolled_back_detail;   // what to tell the person about it
};

class r_self_updater
{
public:
    struct deps
    {
        r_release_fetch fetch;              // http_get, or a fake in tests
        r_release_feed feed;                // release_feed()
        std::vector<std::string> keys;      // release_feed_keys()
        std::string running;                // revere_version()
        r_install_kind kind {r_install_kind::unknown};
        std::string platform;               // plugin_platform()
        std::string arch;                   // plugin_arch()
        std::string appimage;               // $APPIMAGE, when kind is appimage
        std::string state_dir;              // where the skipped version is kept
        std::function<int64_t()> now_ms;    // the clock; empty: the system's
    };

    R_API explicit r_self_updater(const deps& d);
    R_API ~r_self_updater();

    r_self_updater(const r_self_updater&) = delete;
    r_self_updater& operator=(const r_self_updater&) = delete;

    // Starts a check in the background, unless one is running or this kind doesn't check.
    R_API void check();
    // check(), if none has run in the last day.
    R_API void check_if_due();
    R_API r_self_update_status status() const;
    // Starts installing `version`, which must be what the last check offered and could install. False, with why, if
    // it can't start.
    R_API bool install(const std::string& version, std::string& why);
    // Stops offering `version` (persisted), until a newer one is out. Empty: offer everything again.
    R_API bool skip(const std::string& version, std::string& why);
    // Tests: waits until no check or install is running.
    R_API void wait_idle();

private:
    int64_t _now() const;
    void _start(std::function<void()> work);
    void _run_check();
    void _run_install(r_update_check offer);

    deps _d;
    mutable std::mutex _lock;
    std::condition_variable _idle;
    r_self_update_status _status;
    bool _busy {false};
    std::thread _thread;
};

// The AppImage's trial, around a restart into a new version. swap_appimage() left the old file at
// <appimage>.previous; begin_update_trial() then writes <appimage>.trial.
//
// When Revere starts: update_trial_on_start() returns false when there's no trial, or the new version's first start.
// If the trial file says it already started once and never confirmed (it crashed, or hung and was killed), it puts the
// previous version back, removes the trial, notes the version in <appimage>.rolled_back (r_self_updater then tells the
// person, and doesn't offer it again) and returns true: the caller restarts into it.
// Once the new version has run a while, or quits cleanly: update_trial_ok() removes the trial, only if it's for
// running_version. A trial for another version is the next update's, written while this one ran, and stays.
// <appimage>.previous stays, for going back by hand.
//
// What a trial can't catch: a build that never reaches main() (a library missing from the AppImage, a runtime that
// won't mount it) never counts its start, so it is never rolled back; the service manager restarts it as it is. The
// signed size and hash rule out a damaged download, not a broken build.
R_API std::string begin_update_trial(const std::string& appimage, const std::string& from_version, const std::string& to_version);
R_API bool update_trial_on_start(const std::string& appimage, std::string& detail);
R_API void update_trial_ok(const std::string& appimage, const std::string& running_version);

}

#endif
