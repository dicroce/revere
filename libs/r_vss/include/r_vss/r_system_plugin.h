
#ifndef _r_system_plugin_h
#define _r_system_plugin_h

#include "r_utils/r_macro.h"
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Opaque handle
typedef void* r_system_plugin_handle;

// The plugin interface: this header's exports and the r_* library functions and classes
// a plugin calls, versioned major.minor. (Not R_SYSTEM_PLUGIN_HOST_API_VERSION below,
// which versions only the live-frame table.)
//   - Major: raised by any change that breaks a plugin built before it (a function
//     removed or changed, a struct's layout, what a call means), and minor back to 0.
//     revere loads only plugins for its own major.
//   - Minor: raised by a change that only adds (a new optional export, function or
//     class). revere loads a plugin for its major and any minor up to its own.
//
// A plugin says which it was built for in two places, so revere can refuse it with a
// clear message ("needs plugin interface v2"), and never open a plugin it can't run:
//   - get_system_plugin_api_version() below, checked once the plugin is opened;
//   - its manifest's "plugin_api" (r_plugin_manifest.h), checked before it's opened.
// A plugin links only revere's libraries (r_*, by @rpath on macOS) and the system's,
// never FFmpeg, GStreamer, OpenCV or another library revere links: those are revere's
// to choose, and differ between builds (a release bundles its own, a self-built
// revere uses the system's), so a plugin linking one loads in only some of them.
#define R_SYSTEM_PLUGIN_API_MAJOR 1
#define R_SYSTEM_PLUGIN_API_MINOR 2
// Both in one number, as get_system_plugin_api_version() returns it: major << 16 | minor.
#define R_SYSTEM_PLUGIN_API_VERSION ((uint32_t)(R_SYSTEM_PLUGIN_API_MAJOR) << 16 | (uint32_t)(R_SYSTEM_PLUGIN_API_MINOR))

// Required exports from each plugin shared library

// Get the plugin's unique identifier (GUID)
// This is called BEFORE load_system_plugin to check for duplicates
// Returns: A unique string identifier for this plugin (e.g., "com.example.myplugin")
// The returned string must remain valid for the lifetime of the loaded library
R_API const char* get_system_plugin_guid();

// Load and initialize the plugin
// Called once at Revere startup
// top_dir: Revere's top-level data directory
// logger_state: Pointer to host's r_logger::logger_state, plugin should call set_logger_state() with this
// Returns: Plugin handle (opaque pointer to plugin instance)
R_API r_system_plugin_handle load_system_plugin(const char* top_dir, void* logger_state);

// Start the plugin's operations
// Called after all plugins are loaded
R_API void start_system_plugin(r_system_plugin_handle plugin);

// Stop the plugin's operations
// Called during Revere shutdown
R_API void stop_system_plugin(r_system_plugin_handle plugin);

// Destroy and cleanup the plugin
// Called after stop, final cleanup before unloading
R_API void destroy_system_plugin(r_system_plugin_handle plugin);

// Check if the plugin is enabled
// Returns: true if enabled, false otherwise
R_API bool system_plugin_enabled(r_system_plugin_handle plugin);

// Enable or disable the plugin
// enabled: true to enable, false to disable
R_API void system_plugin_set_enabled(r_system_plugin_handle plugin, bool enabled);

// Optional for now: the plugin interface the plugin was built for. Return
// R_SYSTEM_PLUGIN_API_VERSION, as this header defines it when the plugin is built.
// Called before load_system_plugin: a plugin for another major, or a later minor, is
// closed again, not loaded. A plugin without this export loads as before, with a warning.
R_API uint32_t get_system_plugin_api_version();

// Optional: Get the plugin's current status string
// Returns: A status string (e.g., "disabled", "authenticating", "connected", "not_connected")
// The returned string must remain valid until the next call to this function
// Plugins that don't implement this export will have no status displayed
R_API const char* system_plugin_get_status(r_system_plugin_handle plugin);

// Optional: Get the plugin's own version (e.g. "0.9.2" or "0.9.2-4-gabc1234"),
// shown in Revere's About box and reported by its local API (/version).
// Called once after loading. The returned string must remain valid for the
// lifetime of the loaded library. Plugins without this export have no version.
R_API const char* get_system_plugin_version();

// Optional: Get additional status detail (e.g., user code, URL during auth)
// Returns: A detail string, empty if no details available
R_API const char* system_plugin_get_status_message(r_system_plugin_handle plugin);

// Defined when an early person detection is posted together with the other people in its frame (r_early_alerts
// frame_people): a plugin can count the people in an alert's frame from the detections it has been given, before it
// sends the alert. Earlier revere posted only the first.
#define R_SYSTEM_PLUGIN_EARLY_FRAME_WHOLE 1

// Optional: Receive a detection event emitted by a motion plugin
// Implement this if your system plugin wants to consume detection events.
// Boxes are in 640x640 letterbox space. A class the camera reported itself
// ("person", "vehicle", "animal") has no box and no confidence: x1, y1, x2, y2
// and confidence are all 0. Treat such a box as none (no area, no overlap),
// not as a point at the corner.
R_API void system_plugin_post_detection(r_system_plugin_handle plugin,
    const char* camera_id, int64_t ts, const char* class_name,
    float confidence, float x1, float y1, float x2, float y2);

// Optional: system_plugin_post_detection plus posted_at_ms, the gateway wall
// clock (epoch ms) when the detection was put on the detection bus. The host
// calls this instead of system_plugin_post_detection when the plugin exports
// it, so a plugin can export both and still load in an older host.
R_API void system_plugin_post_detection_v2(r_system_plugin_handle plugin,
    const char* camera_id, int64_t ts, const char* class_name,
    float confidence, float x1, float y1, float x2, float y2,
    int64_t posted_at_ms);

// Optional: a camera's motion window opened (started = 1) or closed (started = 0). ts_ms is the window's own time
// (epoch ms): the same start and end that /motion_events reports for it, which for a window that opens is the
// time of the motion's first frame, not when the host heard of it. Every window that opens closes, except that a
// camera taken out of Revere mid-motion never sends its close. Calls for a plugin come one at a time, in order, from a
// thread of the host's own, so returning slowly delays this plugin's later calls and nothing else; a plugin that
// falls more than a thousand calls behind loses the oldest.
R_API void system_plugin_post_motion(r_system_plugin_handle plugin,
    const char* camera_id, int started, int64_t ts_ms);

// Optional: a camera's state changed: receiving_video (its stream is delivering frames) or stream_failed (Revere has
// given up reconnecting to it for now), the values /cameras reports as receiving_video and stream_failed. Called once
// for each camera when the plugin starts (or, for a camera Revere finds later, when it first has a state), so a
// plugin begins knowing every camera's state, and again whenever either value changes. Delivered like
// system_plugin_post_motion, in order with it.
R_API void system_plugin_camera_state(r_system_plugin_handle plugin,
    const char* camera_id, int receiving_video, int stream_failed);

// Optional (plugin interface 1.2): a doorbell's button was pressed (a camera whose kind is "doorbell",
// r_disco::camera_kind, reported its visitor event), at ts_ms, epoch ms on the host's clock. One call per press: presses
// of the same doorbell within 5 s of the last ring are one ring. Sent whatever the camera's motion detection setting or
// motion tier. Delivered like system_plugin_post_motion, in order with it.
R_API void system_plugin_doorbell_ring(r_system_plugin_handle plugin,
    const char* camera_id, int64_t ts_ms);

// Callback type the plugin invokes to deliver API results back to the host.
// name: identifies the payload (e.g. "camera_answers")
// json: the result payload as a JSON string
typedef void (*system_plugin_api_result_cb)(const char* name, const char* json, void* user_data);

// Optional: host calls this after loading the plugin to give it the callback.
// Implement this if your plugin needs to deliver results back to the host.
R_API void system_plugin_set_api_result_cb(r_system_plugin_handle plugin,
    system_plugin_api_result_cb cb, void* user_data);

// Optional: the host calls this when the set of cameras changes (a camera is
// added, removed or re-assigned) so the plugin can act immediately instead of
// waiting for its next periodic poll. Implement this if your plugin mirrors the
// camera/device list to an external service (e.g. the cloud device sync).
R_API void system_plugin_cameras_changed(r_system_plugin_handle plugin);

// Optional: run an action the user chose in the plugin's status message. A line
// {"text", "action": "<id>", "action_label": "<button>", "confirm": "<question>"?}
// draws a button under the text; choosing it (and confirming, if the line has
// a "confirm" question) calls this with the line's "action" id. Called on the
// UI thread, so return promptly and do any slow work on the plugin's own thread.
// Only a plugin that exports this should put "action" in its lines.
//
// A line can also carry a choice, drawn under its text as a radio list (in the desktop's plugin panel and the web's):
//   {"text": "<summary>", "choice": {"value": "<selected option's value>", "action": "<prefix>",
//     "options": [{"value", "name", "subtitle", "cost", "warn"}]}}
// Picking an option calls this with the choice's "action" followed by the option's "value" ("mode:cam1:" and "live"
// call "mode:cam1:live"); picking the selected option calls nothing. Names, subtitles and cost lines wrap; an option
// with "warn": true shows its cost line in the warning tone, and a line with "warn": true shows its text in it. A host
// from before choice lines draws only the text, so a plugin that needs a way to choose there also sends a button for
// each option. The plugin gets only actions its own lines offered.
//
// From host API version 4 (the version in the table below), a line can be a list instead, a row for each item, as a
// plugin with several things to show (a camera each) draws them:
//   {"list": {"back": "<label>", "rows": [{"id", "name", "value", "state", "tone", "detail": [<lines>]}]}}
// A row shows its name over its value (what it's set to), its state on the right in its tone ("ok", "warn", "bad",
// anything else neutral), and a chevron. Opening a row shows its name and state under a Back button (labelled by
// "back"), then its detail: lines of any of the kinds above, a list again too. A row with no id or name, or one whose id
// came before, is left out; a list with no row is not drawn. A host before 4 drops a list line (and with it all its
// rows), so a plugin sends one only to a host whose version is 4 or more, and plain lines before that.
R_API void system_plugin_action(r_system_plugin_handle plugin, const char* action);

// ---- Live frames ----
// A plugin can read cameras' encoded frames as they're recorded. It pulls them on
// its own thread: the host never calls into the plugin with frames.

// The table's version is also what a plugin reads of the host's status lines: 4 and up draws a list line (see
// system_plugin_action's lines above). The table itself gained nothing in 4, so a version is a floor and not a promise
// of the fields: a plugin reads a field only after checking that struct_size covers it.
// 5 adds talking to cameras (talk_capable, talk_open, talk_push, talk_close), at the table's end.
// 6 adds what plugins say about themselves (set_plugin_state, get_plugin_states, plugin_action), after those.
// 7 adds revere's own pressure (get_pressure), after those.
#define R_SYSTEM_PLUGIN_HOST_API_VERSION 7

typedef struct r_frame_subscription* r_frame_subscription_handle;

// ---- Talking to a camera (version 5) ----
// A person's audio played on a camera's speaker, over its ONVIF RTSP backchannel. Today only doorbells
// (r_disco::camera_kind) whose backchannel takes G.711 can.
typedef struct r_talk* r_talk_handle;

// Why talk_open refused.
enum
{
    R_TALK_UNSUPPORTED = 1,   // the camera can't talk: no backchannel (or, not a doorbell, it hasn't said it has one)
    R_TALK_BUSY        = 2,   // someone is already talking to it
    R_TALK_UNAVAILABLE = 3    // not now: the camera isn't one revere has, or has no stream address
};

// Why a talk is over, as talk_push returns it (always negative).
enum
{
    R_TALK_ENDED_CAMERA_UNREACHABLE = -1,   // its backchannel couldn't be opened, or was lost
    R_TALK_ENDED_CAP                = -2,   // it reached revere's cap on a talk's length (300 s)
    R_TALK_ENDED_ERROR              = -3,   // the camera answered without a backchannel after all, or another fault
    R_TALK_ENDED_CLOSED             = -4    // talk_close was called (or the handle is unknown)
};

enum
{
    R_FRAME_VIDEO         = 1 << 0,
    R_FRAME_AUDIO         = 1 << 1,
    R_FRAME_KEY           = 1 << 2,   // a video key frame
    R_FRAME_CODEC_CHANGED = 1 << 3,   // the first frame of its media, or its codec name or params changed
    R_FRAME_GAP           = 1 << 4    // frames of this media were dropped before this one
};

// Flags for subscribe_frames_from (version 2).
enum
{
    // Start the feed's video at the camera's newest key frame, not its next: the frames
    // recorded since that key frame come first, then the live ones. Without a whole GOP
    // the host can give (its frames weren't all stored, or they don't fit the bound),
    // the feed starts at the next key frame, as without the flag.
    R_SUBSCRIBE_FROM_NEWEST_KEY = 1 << 0
};

typedef struct r_frame
{
    uint32_t struct_size;             // the plugin sets it to sizeof(r_frame) as it knows it; the host writes only fields that fit
    uint32_t flags;                   // R_FRAME_*
    int64_t ts;                       // the stored time, epoch ms
    const uint8_t* data;              // the encoded frame as stored
    size_t size;
    const char* codec_name;           // e.g. "h264", "aac"
    const char* codec_params;         // as storage keeps them
    const char* stream;               // "main" or "sub": the stream this frame came from
} r_frame;

typedef struct r_system_plugin_host_api
{
    uint32_t struct_size;
    uint32_t version;                 // R_SYSTEM_PLUGIN_HOST_API_VERSION
    void* host;                       // passed back as the first argument below

    // Starts a feed of one camera's frames. media is R_FRAME_VIDEO, R_FRAME_AUDIO or both.
    // stream is null or "main", or "sub" (served from main while the camera has no fresh
    // substream; each frame's stream says which). Queued up to max_queued_bytes: 0 is 4 MB,
    // and less than 1 MB is raised to 1 MB, so a key frame always fits. Null if the camera
    // isn't recording here, for other media bits or stream names, or past 16 feeds for the
    // plugin. One reader per feed.
    r_frame_subscription_handle (*subscribe_frames)(void* host, const char* camera_id, const char* stream, uint32_t media, size_t max_queued_bytes);

    // Waits up to timeout_ms for the next frame. 1: a frame, its data valid until the next
    // call on this feed or unsubscribe. 0: none in time. -1: the feed is closed (the camera
    // was removed or stopped recording here, or the plugin is stopping); unsubscribe it, and
    // subscribe again when system_plugin_cameras_changed says the camera is back.
    int (*next_frame)(void* host, r_frame_subscription_handle sub, int timeout_ms, r_frame* frame);

    // Ends the feed; a next_frame waiting on it returns -1. From any thread.
    void (*unsubscribe)(void* host, r_frame_subscription_handle sub);

    // Version 2. As subscribe_frames, with flags (R_SUBSCRIBE_*): null for a flag the host
    // doesn't know. A plugin checks version >= 2 before calling it.
    r_frame_subscription_handle (*subscribe_frames_from)(void* host, const char* camera_id, const char* stream, uint32_t media, size_t max_queued_bytes, uint32_t flags);

    // Version 5: talking to a camera. A plugin calls these only when version >= 5 and struct_size covers them.
    //
    // Whether camera_id can talk: 1 yes, 0 no, -1 not known yet. Revere asks each camera (doorbell or not) once when
    // it first sees it, and again when its kind, address or login changes.
    int (*talk_capable)(void* host, const char* camera_id);
    // Starts a talk on camera_id: its handle, or null with *error set to an R_TALK_* reason. One talk per camera. The
    // backchannel opens on the talk's first audio, and closes 10 s after its last (the next audio opens it again):
    // Reolink doorbells keep their chime quiet while one is open. A talk lasts at most 300 s.
    r_talk_handle (*talk_open)(void* host, const char* camera_id, int* error);
    // Audio for the talk, from any one thread: codec "opus" (one Opus packet as WebRTC sends it, 48 kHz; rate is
    // ignored) or "s16le" (16-bit little-endian mono PCM at rate). Revere decodes, resamples and encodes it for the
    // backchannel. 0 when taken; otherwise the talk is over and this is its R_TALK_ENDED_* reason: close it.
    int (*talk_push)(void* host, r_talk_handle talk, const char* codec, int rate, const uint8_t* data, size_t size);
    // Ends the talk and frees its handle; its backchannel is torn down at once. Every talk_open that returned a
    // handle needs one, ended or not.
    void (*talk_close)(void* host, r_talk_handle talk);

    // Version 6: what plugins say about themselves, for screens beyond revere's own panel (the cloud's app and portal). A
    // plugin calls these only when version >= 6 and struct_size covers them.
    //
    // set_plugin_state: the plugin hands revere its whole state, a JSON object, on every change; it replaces the last
    // one. Returns 0, or -1 when the text isn't a JSON object or is over 256 KB (the last state then stays). The same
    // state again (the same JSON, however written) changes nothing, so a plugin may call it on every change. It
    // never holds anything secret: a state is shown on other screens and sent to the cloud.
    int (*set_plugin_state)(void* host, const char* state_json);

    // get_plugin_states: every plugin's state, as {"version": 41, "plugins": {"<plugin GUID>": <state>}}, copied
    // snprintf-style (the full length is returned; capacity or more means it was cut; no buffer asks the length). The
    // version rises by one with every change of any plugin's state, so a reader that wants to know whether anything
    // changed reads the version. Only the cloud plugin (GUID com.revere.cloud) may call it; any other plugin gets -1. A
    // plugin's state is dropped, and the version rises, when the plugin is disabled, stopped or unloaded; and
    // set_plugin_state from a disabled plugin returns -1.
    int (*get_plugin_states)(void* host, char* buf, size_t capacity);

    // plugin_action: asks for an action on the plugin with this GUID, as a button in its panel does. The action is a
    // JSON object, handed to the plugin's system_plugin_action as its string, which is only ever called on the UI's
    // thread: the action is queued for it, and the result, copied snprintf-style, says only that it was queued:
    // {"ok": true}, or {"ok": false, "error": "..."} (no such plugin, it takes no actions, the action isn't a JSON object,
    // it could not be queued, or "not allowed"). It never waits for the action, and never calls the plugin on the
    // caller's thread. The action the plugin gets has "from": "remote" in it, set by the host over anything the caller
    // wrote there, so a plugin can tell a change that came this way from one made on the recorder's own screen (a button
    // in its panel sends no "from"): a setting that is only for the recorder's own screen is the plugin's to refuse. Returns the result's full length, or negative when it can't say. Only the cloud plugin
    // (com.revere.cloud) may call it; any other gets {"ok": false, "error": "not allowed"}.
    int (*plugin_action)(void* host, const char* plugin_guid, const char* action_json, char* result, size_t capacity);

    // Version 7. Revere's own pressure: whether its features are slipping, so a plugin that can wait (a conversion, say)
    // gives way before revere's recording and detection do. Writes JSON, NUL-terminated, into buf (capacity bytes) and
    // returns its length, as snprintf does: a return of capacity or more means the text was cut, and the plugin calls
    // again with a bigger buffer. A negative return means revere has no pressure to report, as while its pressure is
    // turned off, the default (a plugin then carries on as if the level were ok). buf may be null with capacity 0, to ask the length. Cheap to call; the level changes at most
    // every 2 s, so a plugin reads it about that often.
    //   {"level": "ok|elevated|high",
    //    "reasons": [{"signal": "motion_drop", "text": "motion detection is dropping frames"}],
    //    "signals": [{"id": "motion_drop", "state": "unknown|ok|elevated|high"}, ...],
    //    "cpu": 0.62, "cpu_p95_24h": 0.71, "cores": 8, "hw_sessions": {"used": 1, "limit": 3}}
    // cpu and cpu_p95_24h are null until known; hw_sessions is null when revere has no count of them (a signal that is
    // unknown never raises the level and never has a reason). A plugin checks that api->struct_size covers
    // this field (offsetof + sizeof) before calling it: a newer host's table only ever grows.
    int (*get_pressure)(void* host, char* buf, size_t capacity);
} r_system_plugin_host_api;

// Optional: the host calls this once after load_system_plugin, before start, with the
// functions above. The table stays valid until destroy_system_plugin returns. A plugin
// stopping unsubscribes its feeds; the host closes any it left.
R_API void system_plugin_set_host_api(r_system_plugin_handle plugin, const r_system_plugin_host_api* api);

// Convenience: call this to post a result — null-safe wrapper around the callback.
static inline void system_plugin_post_api_result(system_plugin_api_result_cb cb, void* user_data,
    const char* name, const char* json)
{
    if(cb)
        cb(name, json, user_data);
}

#ifdef __cplusplus
}
#endif

#endif
