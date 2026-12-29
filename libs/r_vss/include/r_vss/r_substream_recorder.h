#ifndef __r_vss_r_substream_recorder_h
#define __r_vss_r_substream_recorder_h

#include "r_disco/r_camera.h"
#include "r_pipeline/r_gst_source.h"
#include "r_pipeline/r_stream_info.h"
#include "r_vss/r_frame_feeds.h"
#include "r_vss/r_live_key_frame.h"
#include "r_pipeline/r_gst_buffer.h"
#include "r_vss/r_key_interval.h"
#include "r_vss/r_storage_ops.h"
#include "r_storage/r_storage_file.h"
#include "r_utils/r_nullable.h"
#include "r_utils/r_macro.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <memory>
#include <mutex>
#include <string>

struct _GstRTSPMediaFactory;
struct _GstRTSPMedia;

namespace r_vss
{

class r_live_restream_host;
class r_live_video_fanout;

// The substream ring: a small storage file of its own beside the camera's recording, kept only for live view.
// 13 blocks of 10 MiB, about 17 minutes at 1 Mbit/s. holds_other_recordings() tells one by these, so if they ever
// change it has to know the old ones too.
constexpr size_t SUBSTREAM_RING_BLOCK_SIZE = 10485760;
constexpr size_t SUBSTREAM_RING_BLOCKS = 13;

// The substream counts as fresh while its newest frame is this recent.
constexpr int64_t SUBSTREAM_FRESH_MS = 5000;
// With no video for this long, the recorder is dead and is started again (as main's recording context).
constexpr int64_t SUBSTREAM_DEAD_MS = 20000;

// The substream ring's path for a camera recording to record_file_path: "front_door.nts" records its substream to
// "front_door_sub.nts" in the same directory.
R_API std::string substream_ring_path(const std::string& record_file_path);

// The path of a camera's substream restream mount, next to its main one ("/<name>", spaces as underscores):
// "/<name>/sub". It is only mounted while the camera's substream recorder is up, and a request for it at any other
// time can reach the main stream (the server takes the longest mount that is a prefix of the path), so consumers
// look at /cameras' sub_mount and sub_fresh first, and check the stream's size.
R_API std::string substream_mount_path(const r_disco::r_camera& camera);

// The path a viewer plays for a camera: the smaller stream's mount for a tile in a grid when revere says it is up
// and fresh (sub_mount and sub_fresh from /cameras), otherwise the main stream's. main_mount is /cameras' `mount`;
// an older revere doesn't send it, and the main path is then the label with its spaces as underscores. The single
// view and anything that isn't a small grid tile play main: they show enough of the picture to want it.
R_API std::string view_mount_path(const std::string& label, const std::string& main_mount, const std::string& sub_mount, bool sub_fresh, bool grid_tile);
// A substream's newest key frame is good for a "now" snapshot for this long after it arrived (a keyframe comes at
// least every 4 s, the longest key interval a substream may have).
constexpr int64_t SUBSTREAM_SNAPSHOT_MAX_AGE_MS = 6000;
// A /jpg for a time within this long of now is a "now" snapshot.
constexpr int64_t SNAPSHOT_NOW_MS = 5000;

// Whether a snapshot in the box w x h can be made from a substream of sub_w x sub_h instead of main (main_w x
// main_h; 0 when unknown). The box bounds the picture, which keeps main's shape, so what main would produce is that
// shape fitted into the box. The substream must be at least that big (give or take the few percent its size is
// rounded to a macroblock by), or the snapshot would be upscaled from the smaller stream; and its own shape must be
// main's (within 4%, the same rounding: 640 x 352 for a 16:9 main is 2.3% off): a squeezed (anamorphic) one, which is
// off by tens of percent, would come out the wrong shape.
R_API bool substream_snapshot_fits(int w, int h, int sub_w, int sub_h, int main_w, int main_h);
// ---- motion detection on the substream ----
//
// Revere finds motion in key frames only. With a camera's sub_analysis on, the smaller stream's key frames can feed
// the motion engine instead of main's, which costs the gateway a fraction of the decoding. The stream keeper asks
// r_motion_source_governor which stream feeds the engine, and moves it when the answer changes.

enum class motion_source { main, sub };

// How much longer than main's the substream's key frames may be apart and still be taken as keeping up.
constexpr int64_t MOTION_KEY_INTERVAL_SLACK_MS = 500;
// The substream must have been usable this long before motion moves to it. It moves back to main at once.
constexpr int64_t MOTION_SUB_STEADY_MS = 10000;

// The main picture's size for motion_source_inputs: from the stream being recorded (the codec name and parameters its
// newest key frame was stored with, "" before the first), and otherwise from the camera's stored description. That
// description is the one the camera gave when it was added, and for a camera that sends its SPS only in the stream it
// has no size in it. 0 x 0 when neither says.
R_API std::pair<uint16_t, uint16_t> motion_main_size(const r_disco::r_camera& camera, const std::string& running_codec, const std::string& running_parameters);

struct motion_source_inputs
{
    // The camera's setting, and whether its smaller stream is in use and getting frames.
    bool sub_analysis {false};
    bool sub_in_use {false};
    bool sub_fresh {false};
    // Motion detection is on, and Revere is the one finding the motion (tier 1; tiers 2 and 3 use the camera's).
    bool do_motion {false};
    bool tier_1 {false};
    // Both pictures' sizes (0 when unknown): the boxes motion finds are in the picture's letterbox, so the smaller
    // stream must have main's shape (within 4%, the macroblock rounding) for them to mean the same on main.
    int sub_w {0};
    int sub_h {0};
    int main_w {0};
    int main_h {0};
    // How far apart each stream's key frames come (r_key_interval); negative when not known. Motion runs on key
    // frames, so the smaller stream's must not be further apart than main's, or detection would slow down.
    int64_t sub_key_interval_ms {-1};
    int64_t main_key_interval_ms {-1};
};

// Why motion can't be found in the smaller stream right now, as a short code for whoever shows it; "" when it can.
// The first that applies: "off" (the camera isn't set to), "substream_off" (its smaller stream isn't in use),
// "substream_down" (that stream isn't getting frames), "motion_off" (motion detection is off), "camera_motion" (the
// camera finds the motion, not Revere), "size_unknown" (a picture's size isn't known), "shape" (the two pictures have
// different shapes), "key_frames" (the smaller stream's key frames are further apart than main's, or not timed yet).
R_API std::string motion_on_sub_blocker(const motion_source_inputs& in);

// Whether motion could be found in the smaller stream right now. Anything missing or doubtful is main.
R_API bool motion_on_sub_possible(const motion_source_inputs& in);

// Where a camera's motion is found, as its status says it: the stream, and, for a camera set to the smaller stream
// whose motion is found in main, why: one of motion_on_sub_blocker's codes, "starting" (it can, and moves once the
// smaller stream has been steady for MOTION_SUB_STEADY_MS), or "not_recording". "" otherwise. "starting" never lasts:
// within seconds it is the smaller stream or another reason.
struct motion_source_view
{
    bool from_sub {false};
    std::string reason;
};

// From a keeper pass: what it had to go on, and the stream it applied.
R_API motion_source_view motion_source_view_of(const motion_source_inputs& in, motion_source applied);

// What is said of a camera whose setting is `sub_analysis` now, from the keeper's last pass (`last`; empty when it
// has made none for the camera). `recording`: the camera is being recorded, or its recording is starting again after
// a change. A setting turned on since the last pass reads as "starting" until the next one, a camera that isn't
// being recorded as "not_recording", and a setting that is off as main with no reason.
R_API motion_source_view motion_source_shown(bool sub_analysis, bool recording, const motion_source_view& last);

// Decides, a pass at a time, which stream feeds a camera's motion engine. It moves to the substream once that has
// been possible for MOTION_SUB_STEADY_MS in a row (a substream that comes and goes would otherwise reset the motion
// engine every time), and back to main the moment it isn't possible. Keeper thread only; no I/O.
class r_motion_source_governor final
{
public:
    R_API motion_source pass(const std::string& camera_id, const motion_source_inputs& in, int64_t now_ms);

    // The camera is no longer recording here.
    R_API void forget(const std::string& camera_id);

private:
    struct state
    {
        motion_source current {motion_source::main};
        bool possible {false};
        int64_t possible_since_ms {0};
    };
    std::map<std::string, state> _cameras;
};

// Whether a camera's substream works: the camera has one chosen (sub_mode on) and found (sub_status "ok").
R_API bool substream_usable(const r_disco::r_camera& camera);
// Whether the camera records from its substream now (r_camera::record_from): set to it, and it works, with an address.
// When it isn't (the substream is away), the camera records from main and the setting stays as it is.
// `away`: the keeper has found the smaller stream not delivering (r_sub_record_governor) and has the camera on main for
// a while, with the setting kept.
R_API bool recording_from_sub(const r_disco::r_camera& camera, bool away = false);
// The camera as its recording context should see it: when it records from its substream, the substream's address and
// stream details stand in for main's (credentials, names and paths are the camera's own), so that the recording, live
// view, motion, detection and snapshots all come from the one stream and main is never opened. Otherwise the camera
// as it is. Never saved: the stored camera keeps main's.
R_API r_disco::r_camera recording_camera(const r_disco::r_camera& camera, bool away = false);
// Whether a separate second stream is in use alongside the recording: the substream works and is not what records.
// Everything that reads a second stream (its recorder, its live mount, motion on it) asks this.
R_API bool substream_in_use(const r_disco::r_camera& camera);
// The ids of the running recording cameras that are not on the stream they should be on now: `running` says, for each
// one, whether its recording context was built on the camera's smaller stream; `cameras` are the stored cameras, as
// they are now. A camera set to the smaller stream that was started on main (the stream was away) and one started on
// the smaller stream that has since gone away both change streams. A camera that is not running is left to the code that starts it.
// `away` are the cameras the keeper has found the smaller stream not delivering for: they are on main for now.
R_API std::vector<std::string> cameras_on_the_wrong_stream(const std::map<std::string, bool>& running,
                                                           const std::vector<r_disco::r_camera>& cameras,
                                                           const std::set<std::string>& away = std::set<std::string>());
// What a camera that keeps falling behind is told (LAG_FLAG_MESSAGE): to use its substream when it has one that works
// and isn't recording, in its properties here; the plain message otherwise.
R_API std::string lag_flag_message(const r_disco::r_camera& camera);
// Whether a recorder should run for it: in use, with an address to read and a recording path to keep the ring by.
R_API bool substream_wanted(const r_disco::r_camera& camera);

// What r_stream_keeper does about a camera's substream recorder on a pass.
enum class substream_step { none, start, stop };

// wanted: the camera has a usable substream chosen (sub_mode on, sub_status ok, a URL, a recording path).
// main_receiving: its main recording is getting video, which comes first on a camera that limits sessions.
// running / running_dead: a recorder exists, and whether it's dead. backoff_over: long enough since the last start.
// A running recorder stops when it's dead or no longer wanted, or when main isn't receiving; one starts when
// wanted, main is receiving and the backoff is over.
R_API substream_step substream_next_step(bool wanted, bool main_receiving, bool running, bool running_dead, bool backoff_over);

// A substream is started again at most this often.
constexpr int64_t SUBSTREAM_RESTART_BACKOFF_MS = 30000;
// After this many recorders in a row ended without a single frame (the camera refused the stream, at DESCRIBE or at
// SETUP), or this many times main's recording was dropped soon after one started (a camera that closes its older
// session), the camera is taken to allow one stream at a time and the substream is given up.
constexpr int SUBSTREAM_REFUSALS_TO_GIVE_UP = 2;
// Main's recording is taken to have been cut by a substream recorder when its newest video frame arrived no sooner
// than SUBSTREAM_MAIN_DROP_SLACK_MS before the recorder started and less than SUBSTREAM_MAIN_DROP_WINDOW_MS after.
// (It isn't noticed until main has had no video for 20 s, so the time it is noticed says nothing.)
constexpr int64_t SUBSTREAM_MAIN_DROP_WINDOW_MS = 10000;
constexpr int64_t SUBSTREAM_MAIN_DROP_SLACK_MS = 2000;
// What the camera's settings say when it's given up (r_disco::substream_clear adds "none: ").
constexpr const char* SUBSTREAM_REFUSED_REASON = "camera allows one stream at a time";

// What the stream keeper knows about one camera's substream on a pass.
struct r_substream_pass
{
    // The recording context's copy of the camera has a usable substream chosen (sub_mode on, sub_status ok, a URL,
    // a recording path). That copy is as old as the context: see r_substream_governor.
    bool wanted {false};
    // The recording context that copy belongs to.
    std::shared_ptr<const void> context;
    // Main's recording is getting video, which comes first on a camera that limits sessions.
    bool main_receiving {false};
    // A recorder exists, whether it is dead, and how many frames it wrote.
    bool running {false};
    bool dead {false};
    int64_t frames_written {0};
    // The recorder's ring isn't where the camera's recording file now says it should be (it was moved).
    bool ring_moved {false};
    // Milliseconds since main's newest video frame (r_recording_context::video_age_ms).
    int64_t main_video_age_ms {0};
    int64_t now_ms {0};
};

struct r_substream_decision
{
    substream_step step {substream_step::none};
    // The camera was just taken to allow one stream at a time: the caller saves that (substream_clear with
    // SUBSTREAM_REFUSED_REASON) and the substream isn't started again until the camera's context is replaced.
    bool gave_up {false};
};

// Decides what to do about each camera's substream recorder, and remembers what it has seen: when each last started,
// how many recorders in a row never got a frame, how often main dropped soon after a start, and the cameras given
// up. A give-up is saved to the camera, but the stream keeper's copy of it only changes with its recording context
// (a settings Save replaces that), so a given-up camera is held off for as long as that same context lives; the
// next context is built from the saved camera. Keeper thread only; no I/O.
class r_substream_governor final
{
public:
    R_API r_substream_decision pass(const std::string& camera_id, const r_substream_pass& in);

    // Main's recording for the camera ended (a reconnect), noticed at now_ms, whose newest video frame was
    // main_video_age_ms old. True when its video stopped soon after a substream recorder started, again: the camera
    // closes its older session, which would cut gaps into main's recording. The caller saves the give-up before
    // main's context is built again.
    R_API bool main_dropped(const std::string& camera_id, int64_t now_ms, int64_t main_video_age_ms);

    // The camera is no longer recording here, or was suspended.
    R_API void forget(const std::string& camera_id);

private:
    struct state
    {
        bool started {false};
        int64_t started_ms {0};
        int refusals {0};
        int main_drops {0};
        std::weak_ptr<const void> given_up_context;
        bool given_up {false};
    };
    std::map<std::string, state> _cameras;
};

// A camera set to record from its smaller stream whose stream stops delivering (it is still described, so nothing
// about the stored camera changes) would reconnect for ever and record nothing. This notices: a camera set to the
// smaller stream that gets no video from it for SUB_RECORD_FAIL_MS is "away" and the keeper puts it on main; the
// smaller stream is tried again after SUB_RECORD_RETRY_FIRST_MS, then twice as long each time it fails again, up to
// SUB_RECORD_RETRY_MAX_MS. A smaller stream that delivers for SUB_RECORD_OK_MS has its failures forgotten. The stored
// setting is never changed. Thread-safe (the keeper's pass writes it and /cameras reads it); no I/O.
constexpr int64_t SUB_RECORD_FAIL_MS = 2 * 60 * 1000;
constexpr int64_t SUB_RECORD_OK_MS = 60 * 1000;
// A smaller stream counts as delivering only with a frame no older than SUB_RECORD_FRESH_MS (a context that once got a
// frame and has stalled since still "has video"), and it clears the "no video" clock only after delivering without a
// gap for SUB_RECORD_STABLE_MS: one that gives a frame or two after each connect and then stalls never does.
constexpr int64_t SUB_RECORD_FRESH_MS = 5 * 1000;
constexpr int64_t SUB_RECORD_STABLE_MS = 15 * 1000;
constexpr int64_t SUB_RECORD_RETRY_FIRST_MS = 5 * 60 * 1000;
constexpr int64_t SUB_RECORD_RETRY_MAX_MS = 60 * 60 * 1000;

class r_sub_record_governor final
{
public:
    // One pass for a camera that is set to record from its smaller stream and whose smaller stream works as stored.
    // recording_on_sub: it has a recording context built on the smaller stream; receiving_video: that context is
    // getting a recent frame now (SUB_RECORD_FRESH_MS). Returns whether it should record from the smaller stream (false:
    // away, on main for now).
    R_API bool pass(const std::string& camera_id, bool recording_on_sub, bool receiving_video, int64_t now_ms);
    // Whether the camera is away at now_ms.
    R_API bool away(const std::string& camera_id, int64_t now_ms) const;
    // The cameras that are away at now_ms.
    R_API std::set<std::string> away_cameras(int64_t now_ms) const;
    // Milliseconds until the smaller stream is tried again; 0 when it isn't away.
    R_API int64_t retry_in_ms(const std::string& camera_id, int64_t now_ms) const;
    // The camera is not set to the smaller stream (or is gone): nothing is remembered about it.
    R_API void forget(const std::string& camera_id);

private:
    struct state
    {
        int64_t trying_since_ms {-1};   // no video from the smaller stream since this time; -1 when it has some
        int64_t healthy_since_ms {-1};
        int64_t away_until_ms {-1};
        int failures {0};
    };
    mutable std::mutex _m;
    std::map<std::string, state> _cameras;
};

// Allocates the ring at ring_path unless a file is already there.
R_API void ensure_substream_ring(const std::string& ring_path);
// Whether the file there was made as a camera's recording, not as a ring. False when it can't be told.
R_API bool holds_other_recordings(const std::string& path);

// Keeps the answers (r_storage_ops.h, substream_file_check) for the keeper, which asks on every pass while a smaller
// stream isn't running: asked again only for another path or after SUBSTREAM_RESTART_BACKOFF_MS, as it reads the
// stored cameras. Thread-safe.
class r_substream_file_guard final
{
public:
    R_API bool may_record(const std::string& camera_id, const std::string& ring, int64_t now_ms, const std::function<substream_file_answer()>& ask);
    R_API std::string note(const std::string& camera_id) const;
    R_API void forget(const std::string& camera_id);

private:
    struct state
    {
        std::string ring;
        int64_t asked_ms {0};
        substream_file_answer answer;
    };
    mutable std::mutex _m;
    std::map<std::string, state> _cameras;
};

// A smaller stream that is wanted and hasn't been recorded for this long, while the main one is, is said. What is normal
// has to fit in it: a stream that ended is noticed after SUBSTREAM_DEAD_MS, opened again after
// SUBSTREAM_RESTART_BACKOFF_MS, and may need a second try.
constexpr int64_t SUBSTREAM_MISSING_MS = 120000;

// Notices a camera whose smaller stream isn't recorded, whatever the cause: its main recording carries on, so nothing
// else would show it. The keeper reports each pass; anyone may read the note. Thread-safe.
class r_substream_absence final
{
public:
    // wanted, main_receiving: as in r_substream_pass. fresh: r_substream_recorder::fresh(), false without a recorder.
    R_API void pass(const std::string& camera_id, bool wanted, bool main_receiving, bool fresh, int64_t now_ms);
    // What to tell the person, or "" while there's nothing to say.
    R_API std::string note(const std::string& camera_id, int64_t now_ms) const;
    // Forgets the cameras that aren't among these.
    R_API void keep(const std::set<std::string>& camera_ids);

private:
    mutable std::mutex _m;
    std::map<std::string, int64_t> _missing_since;
};

// A camera's substream (r_camera::sub_*), recorded into its ring. It has its own RTSP session and storage file and
// records video only, so whatever happens to it, main's recording carries on. It starts on construction and stops on
// destruction; r_stream_keeper replaces it when it's dead.
class r_substream_recorder final
{
public:
    // feeds: where the frames also go, as the camera's "sub" stream (r_frame_feeds); null for none.
    // host: where its restream mount is added and its viewers are found (null for none: it only records).
    // on_key_frame: called with each key frame it records, on its source thread (null for none).
    // on_motion_key_frame: called with each key frame it records (the buffer, its stored time, the codec's name and
    // parameters) while set_feeds_motion(true), on its source thread: the motion engine is fed from here then.
    typedef std::function<void(const r_pipeline::r_gst_buffer&, int64_t, const std::string&, const std::string&)> motion_key_frame_cb;
    R_API r_substream_recorder(const r_disco::r_camera& camera, const std::string& ring_path, const std::string& rtsp_protocols, r_frame_feeds* feeds = nullptr, r_live_restream_host* host = nullptr, std::function<void(const r_live_key_frame&)> on_key_frame = std::function<void(const r_live_key_frame&)>(), motion_key_frame_cb on_motion_key_frame = motion_key_frame_cb());
    R_API ~r_substream_recorder() noexcept;
    R_API r_substream_recorder(const r_substream_recorder&) = delete;
    R_API r_substream_recorder& operator=(const r_substream_recorder&) = delete;

    // The camera answered (its SDP arrived).
    R_API bool answered() const { return _answered; }
    // A frame reached the ring within SUBSTREAM_FRESH_MS.
    R_API bool fresh() const;
    // No video for SUBSTREAM_DEAD_MS: since it started, or since its last frame.
    R_API bool dead() const;
    // Frames written to the ring so far.
    R_API int64_t frames_written() const { return _frames_written; }
    // Where it writes.
    R_API const std::string& ring_path() const { return _ring_path; }
    // The path of its live restream mount once it has one (it has video caps from its first frame); empty before.
    R_API std::string mount_path() const;

    // Writes one video frame into the ring (ts: the camera's time for it; the write context is made from the codec on
    // the first one) and hands it on, at the time the ring stored it. It is what the recorder's source thread calls
    // for each frame; public so a test can give it a camera clock that jumps.
    R_API void store_video_frame(const r_pipeline::r_gst_buffer& buffer, bool key, int64_t ts, int64_t pts, const std::string& codec_name, const std::string& codec_parameters);

    // One viewer connected to its mount (the keeper's media-configure callback calls this).
    R_API void live_restream_media_configure(_GstRTSPMediaFactory* factory, _GstRTSPMedia* media);
    // Whether its key frames go to the motion engine, and how far apart they come (r_key_interval).
    R_API void set_feeds_motion(bool feeds) { _feeds_motion = feeds; }
    R_API bool feeds_motion() const { return _feeds_motion; }
    R_API int64_t key_interval_ms() const { return _key_interval.interval_ms(); }

private:
    int64_t _ms_since_video() const;

    r_disco::r_camera _camera;
    std::string _ring_path;
    r_frame_feeds* _feeds;
    r_live_restream_host* _sk;
    std::unique_ptr<r_live_video_fanout> _fanout;
    mutable std::mutex _mount_lock;
    std::string _mount_path;
    r_utils::r_nullable<r_pipeline::r_gst_caps> _video_caps;
    std::function<void(const r_live_key_frame&)> _on_key_frame;
    r_storage::r_storage_file _ring;
    r_utils::r_nullable<r_storage::r_storage_write_context> _write_context;
    std::mutex _sdp_lock;
    std::map<std::string, r_pipeline::r_sdp_media> _sdp_medias;
    std::atomic<bool> _answered {false};
    std::atomic<int64_t> _frames_written {0};
    // steady_clock ms of the newest frame written, or of the start before there is one.
    std::atomic<int64_t> _last_video_ms {0};
    motion_key_frame_cb _on_motion_key_frame;
    std::atomic<bool> _feeds_motion {false};
    r_key_interval _key_interval;
    // Last, so it's destroyed first: its callbacks stop before the write context and ring go.
    r_pipeline::r_gst_source _source;
};

}

#endif
