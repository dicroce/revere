
#ifndef _r_system_plugin_host_h
#define _r_system_plugin_host_h

#include "r_vss/r_system_plugin.h"
#include "r_vss/r_plugin_notifier.h"
#include "r_vss/r_call_gate.h"
#include "r_vss/r_plugin_manifest.h"
#include "r_vss/r_plugin_states.h"
#include "r_utils/r_dynamic_library.h"
#include "r_utils/r_macro.h"

#include <chrono>
#include <array>
#include <deque>
#include <functional>
#include <atomic>
#include <list>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace r_vss
{

class r_motion_event_plugin_host;
class r_frame_feeds;
class r_talk_manager;
struct r_detection;

typedef void (*system_plugin_post_detection_func)(r_system_plugin_handle, const char*, int64_t, const char*, float, float, float, float, float);
typedef void (*system_plugin_post_detection_v2_func)(r_system_plugin_handle, const char*, int64_t, const char*, float, float, float, float, float, int64_t);

typedef void (*system_plugin_post_motion_func)(r_system_plugin_handle, const char*, int, int64_t);
typedef void (*system_plugin_camera_state_func)(r_system_plugin_handle, const char*, int, int);
typedef void (*system_plugin_doorbell_ring_func)(r_system_plugin_handle, const char*, int64_t);

// The calls a plugin's system_plugin_post_motion and system_plugin_camera_state get; nothing when the plugin has
// no handle or no such function.
R_API void post_motion_to_plugin(r_system_plugin_handle plugin, system_plugin_post_motion_func fn,
                                 const std::string& camera_id, bool started, int64_t ts_ms);
R_API void post_camera_state_to_plugin(r_system_plugin_handle plugin, system_plugin_camera_state_func fn,
                                       const std::string& camera_id, bool receiving_video, bool stream_failed);

// Hands one detection to a system plugin: by its system_plugin_post_detection_v2
// with posted_at_ms when it has one, else by system_plugin_post_detection, else not at all.
R_API void post_detection_to_plugin(r_system_plugin_handle plugin, system_plugin_post_detection_func v1,
                                    system_plugin_post_detection_v2_func v2, const r_detection& det, int64_t posted_at_ms);

// Where system plugins are looked for, in order; the first copy of a filename wins.
struct r_system_plugin_dirs
{
    std::vector<std::string> load;
    // A folder plugins may still sit in from before, but that can't load them
    // (the user data folder under the Snap); empty if none. Never loaded from,
    // only checked so a plugin found there gets a hint in the log.
    std::string unloadable;
};

// exe_dir: the folder with the executable. top_dir: the user data folder
// (~/Documents/revere/revere, LocalAppData/Revere). snap, snap_user_common: the
// $SNAP and $SNAP_USER_COMMON environment variables, or null when unset.
//
// The Snap's home plug lets it read the user data folder but not map code from
// it (AppArmor allows mmap exec only under ~/snap/revere), so under the Snap
// plugins are loaded from $SNAP_USER_COMMON/system_plugins instead.
R_API r_system_plugin_dirs system_plugin_dirs(const std::string& exe_dir,
                                              const std::string& top_dir,
                                              const char* snap,
                                              const char* snap_user_common);

// Whether this build loads only system plugins whose signed manifest checks out
// (check_system_plugin()): the REVERE_REQUIRE_SIGNED_PLUGINS build option, on for
// release tag builds. Off, a plugin that fails its check still loads, as before.
R_API bool signed_system_plugins_required();

// One plugin file's copies, in the order the folders are scanned (the exe's first),
// with what each copy's check found. The copy to load: the last that passed, so a
// verified copy in a user folder wins over the exe folder's; else, when signatures
// aren't required, the first, as before; else -1, none.
R_API int choose_system_plugin_copy(const std::vector<r_plugin_check_result>& checks, bool require_signed);

// A system plugin found but not loaded: no copy of it passed its check, or the copy chosen
// is for a plugin interface it doesn't load or couldn't be opened.
struct r_skipped_system_plugin
{
    std::string name;              // its file name without the extension, as get_loaded_plugins() names plugins
    std::string path;              // the copy reported: the last found, a user folder's if there is one
    r_plugin_check_result check;   // what that copy's check found

    // No manifest (an older installer), built for another revere or a plugin interface it doesn't load, or it can't
    // be opened here (it needs a library this revere doesn't have): "needs updating", and an
    // install of the matching build fixes it. Anything else failed its integrity check.
    bool needs_update() const
    {
        return check.status == r_plugin_check::no_manifest || check.status == r_plugin_check::wrong_version ||
               check.status == r_plugin_check::wrong_plugin_api || check.status == r_plugin_check::wont_load;
    }
};

// Whether path is somewhere a plugin called plugin_id may keep data that goes with it when it is removed: a plain
// relative path under the data folder, 1 to 200 characters, '/' between names, no empty, "." or ".." name, none that
// ends in a dot or a space (Windows drops those, so "a. " would be "a"), no ':' or '\\' or control character, and
// either
//   - inside the plugin's own folder: the first name is the id, or the id without its "revere_" ("homekit"), in any case; or
//   - one file of the shared config folder that is the plugin's own: "config/<id>_...".
// So a catalog entry can't name another plugin's data, revere's own, or the data folder itself.
R_API bool plugin_data_path_ok(const std::string& path, const std::string& plugin_id);

// What the user's uninstall mark remembers: whether the plugin was enabled (undo puts that back), and the
// plugin's data paths under the data folder (the catalog's), which go with it at the next start.
struct r_uninstall_mark
{
    std::string id;   // the catalog id the data paths were checked against (plugin_data_path_ok); empty in an old mark
    bool was_enabled {true};
    std::vector<std::string> data;
};

// The mark file's contents: json {"id":"revere_homekit","was_enabled":true,"data":["homekit"]}. An old mark ("uninstall\n"), or one that
// doesn't read, gives the defaults: enabled, no data.
R_API std::string uninstall_mark_text(const r_uninstall_mark& mark);
R_API r_uninstall_mark read_uninstall_mark(const std::string& plugin_path);

// Deletes a plugin the user uninstalled (marked by mark_for_uninstall()): its manifest,
// signature and file, then the data its mark lists (under top_dir, when given), then the mark. False, with why,
// if the plugin file is still there, in which case the mark stays, the plugin isn't loaded, and the next start tries again.
R_API bool remove_uninstalled_system_plugin(const std::string& plugin_path, std::string& why, const std::string& top_dir = std::string());

// What change_plugin_setup() did with a change: queued for the plugin, or refused with an HTTP-like status and why
// (r_setup_change::error's words: never a value).
struct r_plugin_setup_result
{
    bool queued {false};
    int status {0};       // 200 queued; 400 refused by the check; 404 no such plugin, or it declares no setup;
                          // 409 the plugin is off; 429 too many changes too quickly
    std::string error;
};

class r_system_plugin_host
{
public:
    // Loads the plugins in system_plugin_dirs(), checked when signed_system_plugins_required().
    R_API r_system_plugin_host(const std::string& top_dir);
    // The same from dirs, checked when require_signed: for tests.
    R_API r_system_plugin_host(const std::string& top_dir, const r_system_plugin_dirs& dirs, bool require_signed);
    R_API ~r_system_plugin_host();

    // Loads one more plugin while revere runs (one just installed), checked as at start
    // and started if start_all() has run. False, with why, if it isn't loaded: it failed
    // its check, it's for a plugin interface this revere doesn't load or couldn't be opened (these three also
    // reported by get_skipped_plugins()), a plugin by its file name or GUID is already
    // loaded, or it isn't a system plugin. Nothing is ever unloaded:
    // dlclose under a plugin's own threads isn't safe.
    R_API bool load_and_start(const std::string& path, std::string& why);

    // The plugins found but not loaded, for the UI's "needs updating" or "failed its
    // integrity check": no copy passed its check (only when signatures are required), or,
    // in any build, the copy chosen is for a plugin interface it doesn't load or couldn't be opened.
    R_API std::vector<r_skipped_system_plugin> get_skipped_plugins() const;

    // The folder an in-app install writes to: the last plugin folder, the user's
    // (the data folder, or $SNAP_USER_COMMON under the Snap). A verified copy
    // there wins over one next to the exe.
    R_API std::string user_plugin_dir() const { return _user_dir; }

    // Whether the user can uninstall plugin_name from revere: its copy in the user's
    // plugin folder (where in-app installs go) is the one loaded, or the one skipped.
    // A copy anywhere else came from an installer, and is removed the same way.
    R_API bool can_uninstall(const std::string& plugin_name) const;

    // Marks that copy to be deleted, with its manifest and signature, at the next start
    // (plugin_uninstall_marker_path()); it isn't loaded then. Nothing is unloaded now: the
    // caller restarts revere. False, with why, if it can't be marked.
    R_API bool mark_for_uninstall(const std::string& plugin_name, std::string& why, const r_uninstall_mark& mark = r_uninstall_mark());

    // Start all loaded plugins
    R_API void start_all();

    // Stop all loaded plugins
    R_API void stop_all();

    // Get list of loaded plugin names
    R_API std::vector<std::string> get_loaded_plugins() const;

    // Check if a plugin is enabled by name
    R_API bool is_plugin_enabled(const std::string& plugin_name) const;

    // Enable or disable a plugin by name
    R_API void set_plugin_enabled(const std::string& plugin_name, bool enabled);

    // Get a plugin's current status JSON (empty if plugin doesn't support status reporting)
    R_API std::string get_plugin_status(const std::string& plugin_name) const;

    // Get a plugin's current status message JSON (empty if no message)
    R_API std::string get_plugin_status_message(const std::string& plugin_name) const;

    // Get a plugin's version (empty if the plugin doesn't export get_system_plugin_version)
    R_API std::string get_plugin_version(const std::string& plugin_name) const;

    // Run an action from a plugin's status message (system_plugin_action).
    // False if the plugin isn't loaded or has no actions.
    R_API bool run_plugin_action(const std::string& plugin_name, const std::string& action);

    // For an action asked for from a thread that isn't the UI's (the web's): system_plugin_action is only ever
    // called on the UI thread, so such a request is queued here and the UI thread runs it (a headless Revere has a
    // thread of its own do the same). queue_plugin_action is safe from any thread; false, and nothing queued, if the
    // plugin isn't loaded or has no actions. run_queued_plugin_actions runs what is queued, in order, on the calling
    // thread, and says how many it ran: call it from the UI thread's loop.
    R_API bool queue_plugin_action(const std::string& plugin_name, const std::string& action);
    R_API size_t run_queued_plugin_actions();

    // Wire up detection events from the motion plugin host to all system plugins
    // that implement system_plugin_post_detection. Call after construction, before start_all().
    R_API void connect_detection_bus(r_motion_event_plugin_host& meph);

    // How long stop_all() waits for a plugin's calls that are still running (notifications, detections) before it
    // logs the plugin and goes on. Default 5 s.
    void set_stop_wait(std::chrono::milliseconds wait) { _stop_wait = wait; }

    // Hands a detection to every plugin on the calling thread (what the detection bus calls, so public for a test that
    // has no bus): returns when each plugin has returned from it.
    R_API void dispatch_detection(const r_detection& det, int64_t posted_at_ms);

    // Set the callback invoked when a plugin delivers a cloud API result.
    // result_type identifies the payload; json is the raw result.
    R_API void set_api_result_fn(std::function<void(const std::string&, const std::string&)> fn);

    // Notify every plugin that implements system_plugin_cameras_changed that the
    // camera set changed (added / removed / re-assigned), so it can sync right
    // away instead of waiting for its next poll. Safe to call from the stream
    // keeper's reconciliation thread; plugins that don't implement it are skipped.
    R_API void notify_cameras_changed();

    // A camera's motion window opened (started) or closed, at ts_ms (r_system_plugin.h: system_plugin_post_motion).
    // Queues the call for each plugin that exports it and returns at once: safe from any thread, and a slow
    // plugin never holds the caller up.
    R_API void notify_motion(const std::string& camera_id, bool started, int64_t ts_ms);

    // A camera's receiving_video or stream_failed, as it is now (system_plugin_camera_state). Queued like
    // notify_motion. Remembered, so a plugin that starts later is told each camera's latest.
    R_API void notify_camera_state(const std::string& camera_id, bool receiving_video, bool stream_failed);

    // A doorbell rang at ts_ms (system_plugin_doorbell_ring). Queued like notify_motion.
    R_API void notify_doorbell_ring(const std::string& camera_id, int64_t ts_ms);

    // A camera is gone: its state is no longer given to plugins that start later.
    R_API void forget_camera_state(const std::string& camera_id);

    // Gives plugins that export system_plugin_set_host_api the live-frame functions,
    // reading from feeds; camera_recording says whether a camera is recording here.
    // Call after construction, before start_all(). stop_all() closes their feeds.
    R_API void set_frame_source(r_frame_feeds* feeds, std::function<bool(const std::string&)> camera_recording);

    // The talk functions (version 5) plugins are given with the live-frame ones: talk to cameras through talk. Call
    // before set_frame_source(). stop_all() closes the talks a plugin left open.
    R_API void set_talk_manager(r_talk_manager* talk);

    // What plugins have said about themselves (set_plugin_state, host API version 6), as get_plugin_states() gives it:
    // {"version", "plugins": {"<GUID>": <state>}}. The version rises with every change.
    R_API std::string get_plugin_states_json() const { return _states.json(); }
    R_API int64_t plugin_states_version() const { return _states.version(); }

    // Queues an action for the loaded plugin with this GUID (queue_plugin_action: it runs on the UI's thread, as its
    // panel's button does); the result is {"ok": true} once queued, or {"ok": false, "error": "..."} when it could not be
    // (the host API's plugin_action).
    R_API std::string plugin_action(const std::string& plugin_guid, const std::string& action_json);

    // A change to a plugin's setup ({"set"|"do"|"add"|"edit"|"remove": ...}, r_plugin_setup.h), checked against the
    // setup its manifest declares, its current state and revere's cameras, then queued for system_plugin_action as
    // queue_plugin_action does, written again with "from": "remote" when it came through the cloud (from_cloud) or
    // "local" from the recorder's own screens. A setting or action that says "remote": false is refused from the cloud.
    // Safe from any thread. Only the change's kind and ids are logged, never a value.
    R_API r_plugin_setup_result change_plugin_setup(const std::string& plugin_name, const std::string& change_json, bool from_cloud);

    // A plugin's setup for its screens: {"name", "setup_api", "understood", "setup": <the manifest's setup object>,
    // "state": <its state, or null>}. Empty if it isn't loaded or declares no setup.
    R_API std::string get_plugin_setup(const std::string& plugin_name) const;

    // Whether revere has a camera, for a change to a camera's setting (change_plugin_setup). Call after construction,
    // before start_all(). Without it, the cameras whose state the host was given (notify_camera_state) are the ones
    // it knows.
    R_API void set_camera_lookup(std::function<bool(const std::string&)> camera_exists);

    // The most changes to one plugin's setup in SETUP_CHANGE_WINDOW_MS from the cloud, and the most from this recorder's
    // own screens; more are refused (429). The two are counted apart, and a change the check refuses counts too.
    static constexpr size_t SETUP_CHANGES_PER_WINDOW = 5;
    static constexpr int64_t SETUP_CHANGE_WINDOW_MS = 1000;
    // Where get_pressure() (host API version 7) reads revere's pressure JSON from. Without one, or when it answers with
    // an empty string (pressure is off), get_pressure returns -1. Call it
    // after set_frame_source(): a plugin's table is made once, by whichever of the two comes first.
    R_API void set_pressure_source(std::function<std::string()> pressure);

private:
    struct plugin_info;
    std::string _uninstallable_path(const std::string& plugin_name) const;
    bool _load(const std::string& path, std::string& why);
    void _give_frames(plugin_info& p);
    void _skip(const r_skipped_system_plugin& skipped);
    std::vector<plugin_info*> _snapshot();
    std::vector<const plugin_info*> _snapshot() const;
    const plugin_info* _find(const std::string& plugin_name) const;
    plugin_info* _find(const std::string& plugin_name);

    bool _may_publish_state(const std::string& guid);
    // Loaded, on (as _note_enabled last heard) and not stopping. Never calls the plugin.
    bool _plugin_on(const std::string& guid);
    bool _camera_known(const std::string& camera_id);
    bool _setup_change_allowed(const std::string& plugin_name, bool from_cloud);
    std::function<bool(const std::string&)> _camera_exists;
    std::mutex _setup_lock;
    // plugin name -> its recent changes' times (ms): [0] from this recorder, [1] from the cloud
    std::map<std::string, std::array<std::deque<int64_t>, 2>> _setup_changes;
    // Whether the plugin is on, as the host last knew it (read when it loaded, and kept by set_plugin_enabled), so that a
    // plugin's own set_plugin_state call never calls back into the plugin.
    void _note_enabled(const std::string& guid, bool enabled);
    std::mutex _enabled_lock;
    std::map<std::string, bool> _enabled_by_guid;
    void _on_api_result(const char* name, const char* json);
    static void _api_result_bridge(const char* result_type, const char* json, void* user_data);
    struct frame_api;
    // What a plugin's API result callback is given: the way back to the host. Like frame_api, a stuck plugin's is closed
    // and never freed.
    struct result_sink
    {
        r_call_gate calls;
        r_system_plugin_host* host {nullptr};
    };
    struct plugin_info
    {
        std::unique_ptr<r_utils::r_dynamic_library> library;
        r_system_plugin_handle plugin_handle;
        void (*start_func)(r_system_plugin_handle);
        void (*stop_func)(r_system_plugin_handle);
        void (*destroy_func)(r_system_plugin_handle);
        bool (*enabled_func)(r_system_plugin_handle);
        void (*set_enabled_func)(r_system_plugin_handle, bool);
        const char* (*status_func)(r_system_plugin_handle);          // Optional - nullptr if not supported
        const char* (*status_message_func)(r_system_plugin_handle);  // Optional - nullptr if not supported
        system_plugin_post_detection_func post_detection_func;        // Optional - nullptr if not supported
        system_plugin_post_detection_v2_func post_detection_v2_func;  // Optional - nullptr if not supported; preferred over v1
        void (*set_api_result_cb_func)(r_system_plugin_handle, system_plugin_api_result_cb, void*);                   // Optional - nullptr if not supported
        void (*cameras_changed_func)(r_system_plugin_handle);        // Optional - nullptr if not supported
        void (*action_func)(r_system_plugin_handle, const char*);    // Optional - nullptr if not supported
        std::string name;
        std::string guid;
        std::string version;   // Empty if the plugin doesn't report one
        void (*set_host_api_func)(r_system_plugin_handle, const r_system_plugin_host_api*) = nullptr;   // Optional
        system_plugin_post_motion_func post_motion_func = nullptr;        // Optional
        system_plugin_camera_state_func camera_state_func = nullptr;      // Optional
        system_plugin_doorbell_ring_func doorbell_ring_func = nullptr;    // Optional
        // Calls the three above on a thread of its own; only for a plugin that has any of them.
        std::shared_ptr<r_plugin_notifier> notifier {};
        // Detections inside this plugin right now (a stuck one is still counted after stop_all() gave up on it).
        std::shared_ptr<std::atomic<int>> detections_inside = std::make_shared<std::atomic<int>>(0);
        std::shared_ptr<frame_api> frames;   // its live-frame functions, once set_frame_source() gave them
        std::shared_ptr<result_sink> results = std::make_shared<result_sink>();
        std::string path;   // the file it was loaded from
        std::shared_ptr<const r_plugin_setup> setup;   // its manifest's setup declaration; null if it has none
    };

    std::mutex _action_lock;
    std::vector<std::pair<std::string, std::string>> _queued_actions;   // plugin name, action: queue_plugin_action's

    std::string _top_dir;
    std::string _user_dir;
    bool _require_signed {false};

    // _list_lock guards _plugins and _skipped. _plugins is only ever appended to (until the
    // destructor), and a std::list's elements never move, so a snapshot of pointers taken
    // under the lock stays good: plugins are called without it held.
    mutable std::mutex _list_lock;
    std::list<plugin_info> _plugins;
    std::vector<r_skipped_system_plugin> _skipped;

    // _ops_lock makes loading, start_all(), stop_all() and the setters one at a time, and
    // guards what only they touch.
    std::mutex _ops_lock;
    bool _started {false};
    // Detections inside a plugin are counted here; stop_all() closes it and waits (a while, not forever) for them.
    // Shared with the calls inside it: one that returns after the host is gone leaves a gate that is still there.
    std::shared_ptr<r_call_gate> _dispatch_gate = std::make_shared<r_call_gate>();
    std::chrono::milliseconds _stop_wait {5000};
    // The latest receiving_video and stream_failed of each camera, for a plugin that starts after they were
    // given. _state_lock also keeps a notification and a replay from passing each other.
    std::mutex _state_lock;
    std::map<std::string, std::pair<bool, bool>> _camera_states;
    void _replay_camera_states(plugin_info& p);
    std::set<std::string> _loaded_guids;       // Track loaded plugin GUIDs to prevent duplicates
    std::set<std::string> _loaded_filenames;   // Track loaded plugin filenames (dedupe BEFORE dlopen)
    std::function<void(const std::string&, const std::string&)> _api_result_fn;
    r_frame_feeds* _feeds {nullptr};
    r_talk_manager* _talk {nullptr};
    std::function<bool(const std::string&)> _camera_recording;
    r_plugin_states _states;
    std::function<std::string()> _pressure;
};

}

#endif
