
#ifndef __r_vss_r_stream_keeper_h
#define __r_vss_r_stream_keeper_h

#include "r_vss/r_md_writers.h"
#include "r_vss/r_settings_change.h"
#include "r_vss/r_restream_track.h"
#include "r_vss/r_motion_engine.h"
#include "r_vss/r_motion_event_plugin_host.h"
#include "r_vss/r_system_plugin_host.h"
#include "r_vss/r_cloud_install.h"
#include "r_vss/r_plugin_store.h"
#include "r_vss/r_ws.h"
#include "r_vss/r_prune.h"
#include "r_vss/r_camera_stats.h"
#include "r_cameras/r_camera_events.h"
#include "r_vss/r_detection_pass.h"
#include "r_vss/r_thumb_maker.h"
#include "r_vss/r_event_pictures.h"
#include "r_vss/r_best_frames.h"
#include "r_vss/r_frame_feeds.h"
#include "r_vss/r_tier_controller.h"
#include "r_vss/r_tier_outputs.h"
#include "r_vss/r_rtsp_transport.h"
#include "r_vss/r_rtsp_login.h"
#include "r_vss/r_restart_backoff.h"
#include "r_vss/r_lag_watchdog.h"
#include "r_vss/r_pressure.h"
#include "r_vss/r_keep_awake.h"
#include "r_vss/r_teardown_queue.h"
#include "r_vss/r_network_watch.h"
#include "r_vss/r_frame_tap.h"
#include "r_vss/r_substream_recorder.h"
#include "r_vss/r_live_restream_host.h"
#include <functional>
#include "r_disco/r_devices.h"
#include "r_vss/r_doorbell_rings.h"
#include "r_vss/r_mail_rings.h"
#include "r_vss/r_press_check.h"
#include "r_disco/r_camera.h"
#include "r_utils/r_nullable.h"
#include "r_utils/r_work_q.h"
#include "r_utils/r_macro.h"
#include "r_pipeline/r_stream_info.h"
#include <atomic>
#include <map>
#include <set>
#include <vector>
#include <cstdint>
#include <thread>
#include <mutex>
#include "r_vss/r_rtsp_logins.h"
#include <memory>
#include <functional>
#include "r_vss/r_audio_policy.h"
#include "r_vss/r_recording_access.h"
#include <chrono>

R_THIRD_PARTY_HEADERS_BEGIN
#include "r_vss/r_camera_events_keeper.h"
#include <future>
#include <list>
#include "r_vss/r_talk_manager.h"
#include <gst/gst.h>
#include <gst/rtsp-server/rtsp-server.h>
R_THIRD_PARTY_HEADERS_END

struct _GMainContext;
typedef struct _GMainContext GMainContext;
struct _GMainLoop;
typedef struct _GMainLoop GMainLoop;
struct _GstRTSPServer;
typedef struct _GstRTSPServer GstRTSPServer;
struct _GstRTSPMountPoints;
typedef struct _GstRTSPMountPoints GstRTSPMountPoints;
struct _GstRTSPMediaFactory;
typedef struct _GstRTSPMediaFactory GstRTSPMediaFactory;
struct _GstRTSPMedia;
typedef _GstRTSPMedia GstRTSPMedia;

namespace r_av
{
class r_audio_decoder;
}

namespace r_vss
{

// The audio half of create_restream_opus_launch_string, without its appsrc or
// payloader's name and pt: the camera's audio decoded and encoded to Opus, then
// RTP-payloaded. Empty for an encoding it doesn't decode, or when GStreamer is
// missing one of its elements. AAC arrives already decoded (see restream_pcm),
// so its branch starts at the PCM.
R_API std::string restream_opus_audio_branch(r_pipeline::r_encoding audio_encoding);

// The Opus restream's AAC is decoded by revere's own FFmpeg (r_av), not by
// GStreamer's gst-libav, which links whatever FFmpeg the system has and would
// bring a second (GPL) copy into the process. Its appsrc, named pcmsrc, takes
// this PCM. restream_pcm decodes one AAC frame to it; empty while the decoder
// has nothing to give.
#define R_RESTREAM_PCM_CAPS "audio/x-raw,format=S16LE,layout=interleaved,rate=16000,channels=1"
R_API std::vector<uint8_t> restream_pcm(r_av::r_audio_decoder& decoder, const uint8_t* data, size_t size);

struct live_restreaming_state;

// Types of queue overflow that can occur
enum class r_overflow_type
{
    none = 0,
    live_restream = 1,      // Live RTSP restreaming queue overflow
    playback_restream = 2,  // Playback restreaming queue overflow
    motion_detection = 4    // Motion detection queue overflow
};

// Bitwise operators for r_overflow_type
inline r_overflow_type operator|(r_overflow_type a, r_overflow_type b) {
    return static_cast<r_overflow_type>(static_cast<int>(a) | static_cast<int>(b));
}
inline r_overflow_type operator&(r_overflow_type a, r_overflow_type b) {
    return static_cast<r_overflow_type>(static_cast<int>(a) & static_cast<int>(b));
}
inline r_overflow_type& operator|=(r_overflow_type& a, r_overflow_type b) {
    a = a | b;
    return a;
}
inline bool has_overflow(r_overflow_type flags, r_overflow_type check) {
    return static_cast<int>(flags & check) != 0;
}

struct r_stream_status
{
    r_disco::r_camera camera;
    uint32_t bytes_per_second;
    bool receiving_video {false};
    // The camera's live restream mounts, empty until each is up: the main stream's, and the substream's (only while
    // its recorder is up). A request for the substream's path when it isn't mounted can reach main's.
    std::string mount;
    std::string sub_mount;
    // The same two by camera id (restream_id_mount_path), empty with them.
    std::string id_mount;
    std::string sub_id_mount;
    // Its substream recorder wrote a frame within SUBSTREAM_FRESH_MS (r_substream_recorder::fresh).
    bool sub_fresh {false};
    int64_t storage_write_lag_ms {0}; // how far storage persistence trails reception
    int64_t storage_timeline_lag_ms {0}; // how far the written timeline trails the wall clock
    // The camera's clock against ours, which the recording is corrected for (r_ts_discipline): how far it has
    // drifted (ms, negative: fast), since when (ms since the epoch; 0 before the first frame), and its jumps.
    int64_t clock_drift_ms {0};
    int64_t clock_anchored_at_ms {0};
    int clock_jumps {0};
    r_overflow_type overflow_flags {r_overflow_type::none};
    size_t dropped_frames {0};  // Total frames dropped since last check

    // Set when the camera has an assigned configuration but the recording
    // context failed to construct (e.g. legacy nanots v1 file). The UI uses
    // these to show a meaningful error in place of "N/A".
    bool failed {false};
    std::string failure_message;
    int failure_attempt_count {0};

    // The camera's ONVIF event subscription, when it has one.
    bool has_camera_events {false};
    r_cameras::r_camera_events_status camera_events;

    // Where its motion and object classes come from.
    r_tier_status motion_tier;

    // The RTSP transport the recorder is using ("TCP" or "UDP"), and whether
    // that's UDP standing in for a TCP setting the camera refused.
    std::string rtsp_transport;
    bool rtsp_transport_fallback {false};

    // Which logins the camera's RTSP server offered when its stream was last started (r_rtsp_login.h); known only
    // once it has answered. In the clear: Basic is the best it offers, so the password crosses the network readable.
    bool rtsp_login_known {false};
    std::vector<std::string> rtsp_login_schemes;
    bool rtsp_login_in_the_clear {false};

    // How far its frames reach us behind live (see r_lag_watchdog), its lag
    // reconnects in the last hour, and whether that flags it as more than its
    // network can carry (LAG_FLAG_MESSAGE).
    r_lag_snapshot ingest_lag;
    int lag_reconnects_1h {0};
    bool falling_behind {false};
    // Set to record from the smaller stream, which is not delivering: on main for now, and tried again later.
    bool sub_away {false};
    int64_t sub_retry_in_ms {0};
    // Why its smaller stream isn't recorded, when the file it needs is another camera's (substream_file_check); or "".
    std::string sub_file_note;
    // Where its motion is found as of the keeper's last pass, and why that is main for a camera set to the smaller
    // stream (motion_source_view_of).
    motion_source_view motion_view;
};

// Passes MOG2's events on to the motion plugins, and tells the stream keeper
// about each one (the tier controller compares them with the camera's own).
// Each event's frame is also offered to the event picture keeper, once there
// is one (r_event_pictures.h).
class r_motion_event_tee final : public r_motion_event_sink
{
public:
    using event_fn = std::function<void(r_motion_event evt, const std::string& camera_id, int64_t ts)>;

    r_motion_event_tee(r_motion_event_sink& next, event_fn on_event) :
        _next(next),
        _on_event(std::move(on_event))
    {
    }

    // Any thread; null for none.
    void set_pictures(r_event_picture_keeper* pictures) { _pictures.store(pictures); }

    void post(r_motion_event evt, const std::string& camera_id, int64_t ts,
              const std::vector<uint8_t>& frame_data, uint16_t width, uint16_t height,
              const motion_region& motion_bbox) override
    {
        _offer(evt, camera_id, ts, frame_data, width, height);
        if(_on_event)
            _on_event(evt, camera_id, ts);
        _next.post(evt, camera_id, ts, frame_data, width, height, motion_bbox);
    }

    void post(r_motion_event evt, const std::string& camera_id, int64_t ts,
              const std::vector<uint8_t>& frame_data, uint16_t width, uint16_t height,
              const motion_region& motion_bbox,
              const std::vector<motion_region>& motion_regions) override
    {
        _offer(evt, camera_id, ts, frame_data, width, height);
        if(_on_event)
            _on_event(evt, camera_id, ts);
        _next.post(evt, camera_id, ts, frame_data, width, height, motion_bbox, motion_regions);
    }

private:
    void _offer(r_motion_event evt, const std::string& camera_id, int64_t ts,
                const std::vector<uint8_t>& frame_data, uint16_t width, uint16_t height)
    {
        auto pictures = _pictures.load();
        if(pictures == nullptr)
            return;
        // The frames are square letterboxes; one that isn't has no picture to take, but an end still ends its event.
        static const std::vector<uint8_t> none;
        const bool square = width == height && width > 0;
        pictures->offer(camera_id, ts, square ? frame_data : none, square ? width : (uint16_t)0,
                        evt == motion_event_end ? event_frame_end : (evt == motion_event_update ? event_frame_update : event_frame_start));
    }

    r_motion_event_sink& _next;
    event_fn _on_event;
    std::atomic<r_event_picture_keeper*> _pictures {nullptr};
};

enum r_stream_keeper_commands
{
    R_SK_FETCH_STREAM_STATUS,
    R_SK_IS_RECORDING,
    R_SK_STOP,
    R_SK_SUSPEND,
    R_SK_RESUME,
    R_SK_CREATE_PLAYBACK_MOUNT
};

struct r_stream_keeper_cmd
{
    r_stream_keeper_commands cmd;
    std::string id;

    // for R_SK_ADD_PLAYBACK_RESTREAM_MOUNT
    std::string friendly_name;
    uint64_t start_ts;
    uint64_t end_ts;
    std::string url;
};

struct r_stream_keeper_result
{
    bool is_recording;
    // R_SK_SUSPEND: it wasn't suspended before.
    bool suspended_now {false};
    std::vector<r_stream_status> stream_infos;
};

class r_recording_context;

class r_stream_keeper final : public r_live_restream_host
{
public:
    // rtsp_port: where the restream (live and playback video) is served.
    R_API r_stream_keeper(r_disco::r_devices& devices, r_disco::r_agent& agent, const std::string& top_dir, int rtsp_port = 8554);
    R_API ~r_stream_keeper() noexcept;

    R_API void start();

    // Revere's own pressure as JSON (r_pressure_monitor::json): what plugins get from get_pressure() and /system_load serves.
    // Empty while pressure is off (pressure_enabled): plugins then get none.
    R_API std::string pressure_json() const;

    // Whether revere measures its pressure: on by default, kept in config/pressure.json (r_pressure.h). Turning it on
    // starts the CPU sampling (once start() has run); off stops it. Saved on each change. Safe from any thread. Set
    // from the local API (POST /system_load_enabled) and the desktop's Settings menu; a cloud or app toggle later
    // would go through that same local API, as the audio policy does.
    R_API bool pressure_enabled() const { return _pressure_enabled; }
    R_API void set_pressure_enabled(bool enabled);
    // A camera's reboot state as /cameras has it, asking the camera nothing; and a POST /reboot body run as the route
    // runs it (r_reboot_keeper::request). For the desktop's camera properties: set_auto asks the camera nothing either.
    R_API nlohmann::json camera_reboot_state(const std::string& camera_id) const;
    R_API reboot_reply camera_reboot_request(const std::string& body);
    // False when a camera's teardown was still stuck at the bound and was left
    // running (r_teardown_queue::finish): the caller should exit without
    // freeing anything more.
    R_API bool stop();

    R_API std::vector<r_stream_status> fetch_stream_status();    // The camera's substream's newest key frame, when it arrived recently enough for a "now" snapshot
    // (SUBSTREAM_SNAPSHOT_MAX_AGE_MS); null when the camera has none. Callable from any thread.
    R_API r_utils::r_nullable<r_live_key_frame> latest_substream_key_frame(const std::string& camera_id) const;


    // How many of each event's best frames are kept at full size (r_best_frames.h); 0, as it starts, keeps none. Set by
    // whatever has the events described by a model, which then reads them with /jpg at the times of what was found.
    // Not remembered over a restart. Any thread.
    R_API void set_best_frames(size_t per_event);
    R_API size_t best_frames() const;
    static constexpr size_t BEST_FRAMES_MAX = 12;

    R_API bool is_recording(const std::string& id);
    // What is_recording() answers, on the caller's thread: a stream up, an ended one still closing its files, or (for a
    // camera no longer assigned) its analytics writer still open, which this lets go of. is_recording() asks it on the
    // keeper's thread, where a stream taken out of the list is always already counted as closing.
    R_API bool recording_now(const std::string& id);
    // Each camera's analytics writer (r_md_writers): what its recording contexts write through.
    R_API r_md_writers& md_writers() { return _md_writers; }
    // The reconnect step of the keeper's pass, over `streams` (its own, with _streams_mutex held): each stream that died,
    // or fell too far behind live, is taken out into `doomed`, to be started again on a later pass. A reconnect keeps the
    // camera's analytics writer (r_md_writers). Cameras whose substream should be given up go in substreams_to_give_up.
    // `lagging` says whether a stream is too far behind live to keep (and may reconnect now); without one, the keeper's
    // own lag watchdog says. For the keeper and its tests.
    R_API void reap_reconnects(std::map<std::string, std::shared_ptr<r_recording_context>>& streams, int64_t now_steady_ms,
                               std::vector<std::shared_ptr<r_recording_context>>& doomed,
                               std::vector<std::string>& substreams_to_give_up,
                               const std::function<bool(const std::string&, const r_recording_context&)>& lagging = nullptr);

    // bounce()'s part of the keeper's thread, over `streams` (its own, _streams_mutex not held): the camera's recording is
    // stopped, taken out and closed, to be started again in the next pass, when what was saved differs from what it was
    // started from in anything it depends on. True when it was. For the keeper and its tests.
    R_API bool settings_saved(std::map<std::string, std::shared_ptr<r_recording_context>>& streams, const std::string& camera_id);
    // The camera, as saved, that a recording is being started from. For the keeper and its tests.
    R_API void starting_from(const r_disco::r_camera& saved) { _started_from.started(saved); }

    // Camera-reported event spans since since_ms (ONVIF, shadow mode); empty
    // for a camera that isn't recording or has no subscription.
    R_API std::vector<r_cameras::r_camera_span> camera_spans(const std::string& camera_id, int64_t since_ms);

    // A camera's event subscription reporting a start or end (any thread).
    R_API void camera_transition(const std::string& camera_id, const r_cameras::r_camera_transition& t);
    // A recording context going away: its camera's events stop reaching it (r_camera_events_keeper::detach), and it's
    // told the events open now end. Called first in its destructor.
    R_API void camera_events_detach(const std::string& camera_id, const r_recording_context* rc);

    // A doorbell's presses as revere sees them, for its setup: its press source, when each source last reported a
    // press (since revere started), whether to suggest ONVIF again, and its press test.
    struct doorbell_press_status
    {
        std::string press_source;
        r_utils::r_nullable<int64_t> last_onvif_ms;
        r_utils::r_nullable<int64_t> last_email_ms;
        bool suggest_onvif {false};
        r_press_test test;
        // The doorbell's clock less this box's (r_camera_events_status::clock_offset_ms), null until its event
        // subscription has read it: an email's times are on it.
        r_utils::r_nullable<int64_t> clock_offset_ms;
    };
    // Null when the camera isn't a doorbell (or is gone).
    R_API r_utils::r_nullable<doorbell_press_status> doorbell_presses(const std::string& camera_id);

    // Revere just set the camera's clock (Sync Camera Time): its events subscription reads the clock again, so the
    // offset a doorbell's email rings are corrected by is the new one, not the one from before the sync.
    R_API void camera_clock_set(const std::string& camera_id);

    // A Reolink doorbell's email setup (r_mail_setup: what to type in its app) and the listener's counts. The login is
    // made here if it isn't yet, so setup can show it before the press source is saved. listening: the listener is up
    // and takes this doorbell's mail (its press source is saved as reolink_email). Null for a camera that isn't a
    // doorbell, or has no address. with_login false leaves the password out (and the login file unread), for
    // a status read made every few seconds.
    struct doorbell_mail_status
    {
        r_mail_setup setup;
        bool listening {false};
        r_mail_rings::counts counts;
        // How long the doorbell's email login stays refused for its wrong passwords (r_mail_rings::locked_for_ms); 0
        // when it isn't.
        int64_t locked_for_ms {0};
    };
    R_API r_utils::r_nullable<doorbell_mail_status> doorbell_mail_setup(const std::string& camera_id, bool with_login = true);
    // A new password for the doorbells' mail login (make_new_mail_login), and the setup to show with it; null as
    // doorbell_mail_setup's, with nothing changed. The listener takes the new password within a few seconds (the keeper's
    // thread restarts it); a doorbell's mail is refused until the new password is typed in its app.
    R_API r_utils::r_nullable<doorbell_mail_status> new_doorbell_mail_login(const std::string& camera_id);
    // "Press the doorbell now": a TEST_MS window in which each source's report of a press is noted; its press rings the
    // phones only if ring_phones. Null when the camera isn't a doorbell (or is gone).
    R_API r_utils::r_nullable<r_press_test> start_doorbell_press_test(const std::string& camera_id, bool ring_phones);

    // The detection pass's finished sessions for a camera.
    R_API std::vector<r_detection_session> detection_sessions(const std::string& camera_id, int64_t since_ms);

    // A camera's motion tier now (1 when unknown), and why.
    R_API int motion_tier(const std::string& camera_id);
    R_API r_tier_status motion_tier_status(const std::string& camera_id) const;

    // A camera's motion window opened (started) or closed, at ts_ms: handed to the system plugins that want it
    // (system_plugin_post_motion). Returns at once. With take_picture, a picture of the camera is made for the event
    // pictures too (r_event_pictures.h take): for a camera nothing here decodes a frame of.
    R_API void notify_motion(const std::string& camera_id, bool started, int64_t ts_ms, bool take_picture = false);

    // Again for a camera that is mounted: new viewers get the new one, those connected stay. sound_quiet: the camera's
    // sound is announced but quiet (r_restream_offer), so the picture alone, at the same paths, its <path>/opus included.
    R_API std::string add_restream_mount(const std::map<std::string, r_pipeline::r_sdp_media>& sdp_medias, const r_disco::r_camera& camera, r_recording_context* rc, r_utils::r_nullable<r_pipeline::r_encoding> video_encoding, r_utils::r_nullable<r_pipeline::r_encoding> audio_encoding, bool sound_quiet = false);
    R_API void remove_restream_mount(const std::string& path) override;   // and its <path>/opus
    // The camera's substream mount ("<main mount>/sub", video only) for its substream recorder; the recorder removes
    // it with remove_restream_mount. Throws when the SDP has no video.
    R_API std::string add_substream_mount(const r_disco::r_camera& camera, const std::map<std::string, r_pipeline::r_sdp_media>& sdp_medias, r_utils::r_nullable<r_pipeline::r_encoding> video_encoding, r_substream_recorder* recorder) override;

    R_API void post_frame_to_motion_engine(r_pipeline::r_gst_buffer buffer, int64_t ts, const std::string& video_codec_name, const std::string& video_codec_params, const std::string& camera_id, bool is_key_frame, int64_t ingest_lag_ms = 0);

    R_API std::vector<uint8_t> get_jpg(const std::string& camera_id, int64_t ts, uint16_t w, uint16_t h);

    // PTZ view: a camera's newest decoded picture (r_frame_taps), for pictures that
    // show a move as it happens. Null when the camera isn't recording here.
    R_API r_utils::r_nullable<r_frame_tap_result> ptz_view_frame(const std::string& camera_id, uint16_t long_edge, int64_t after);
    // Whether the camera's recording has had a video frame in the last RECEIVING_NOW_MS: the camera is answering at the
    // address it records from now (discovery's MAC noting, for a camera added by its RTSP URL).
    R_API bool receiving_video_now(const std::string& camera_id);
    static constexpr int64_t RECEIVING_NOW_MS = 5000;

    // Every frame a camera records goes here too; only a tapped camera's are kept.
    R_API void post_frame_to_frame_taps(const std::string& camera_id, const uint8_t* data, size_t size, bool key, int64_t ts, const std::string& codec_name, const std::string& codec_params)
    {
        _frame_taps.post(camera_id, data, size, key, ts, codec_name, codec_params);
    }

    // Every recorded video and audio frame goes to plugins' frame feeds too (one atomic
    // load while none is open; r_frame_feeds).
    R_API void post_video_to_feeds(const std::string& camera_id, const uint8_t* data, size_t size, bool key, int64_t ts, const std::string& codec_name, const std::string& codec_params, const std::vector<r_gop_frame>* gop = nullptr)
    {
        _frame_feeds.post_video(camera_id, "main", data, size, key, ts, codec_name, codec_params, gop);
    }
    // Whether one of the camera's feeds waits to start at the newest key frame (r_frame_feeds::gop_wanted).
    R_API bool feeds_want_gop(const std::string& camera_id) const { return _frame_feeds.gop_wanted(camera_id); }
    R_API void post_audio_to_feeds(const std::string& camera_id, const uint8_t* data, size_t size, int64_t ts, const std::string& codec_name, const std::string& codec_params)
    {
        _frame_feeds.post_audio(camera_id, data, size, ts, codec_name, codec_params);
    }

    R_API std::chrono::hours get_retention_hours(const std::string& camera_id);

    // Keeps the recordings in dir to the account Revere runs as, now, and what a person should know when they aren't
    // (r_recording_access.h); the keeper looks at every camera's folders itself, every 5 minutes.
    R_API void keep_folder_private(const std::string& dir) { _recording_access.tend({dir}); }
    R_API std::string recording_folder_note(const r_disco::r_camera& camera) const;

    // The camera's settings were saved: its recording starts again with them, unless nothing that it depends on changed
    // (r_settings_change.h). Returns once the old one has stopped; it closes its files after that, and the next starts then.
    // Not a fault: it counts as no reconnect and no stream failure.
    R_API void bounce(const std::string& camera_id);

    // Whether each camera's audio is recorded (r_audio_policy.h), as the cloud last said. set_audio_policy keeps it
    // in config/audio.json; a camera whose session no longer matches starts again on the next pass.
    R_API void set_audio_policy(const r_audio_policy& policy);
    // The same values, managed by this computer again (audio_policy_released).
    R_API void release_audio_policy();
    R_API r_audio_policy audio_policy() const;
    R_API bool records_audio(const std::string& camera_id) const;

    // Streams lost and restarted (dead contexts replaced), in memory since
    // revere started; see reconnect_log.
    R_API const reconnect_log& reconnects() const { return _reconnects; }
    // What each camera's stream went through over the last day (lag reconnects, stream failures, stalls), in memory
    // since revere started; see health_event_log.
    R_API const health_event_log& health_events() const { return _health_events; }

    // Stops recording the camera until resume(). When it returns, nothing of the keeper's has the camera's files open: they
    // may be moved or deleted: true. False when a recording of it (this one, or one that ended before) hasn't closed them
    // after `wait`, or when give_up said so first; the camera is then not suspended, and records on by itself once they are
    // closed. It can't before that: closing, once begun, isn't taken back.
    // One at a time: while another caller has the camera suspended, or waits for that, it throws what refuse_suspended()
    // does, and changes nothing. Only the caller that suspended it resumes it.
    R_API bool suspend(const std::string& camera_id, std::chrono::milliseconds wait, const std::function<bool()>& give_up);
    R_API void resume(const std::string& camera_id);
    // Throws "Another storage operation is still running." while the camera is suspended. Asking first gives no right to it
    // (suspend() does): it's for saying so before anything else is said about the camera's files.
    R_API void refuse_suspended(const std::string& camera_id) const;

    R_API static std::string create_restream_launch_string(r_pipeline::r_encoding video_encoding, int video_format, r_utils::r_nullable<r_pipeline::r_encoding> maybe_audio_encoding, int audio_format);

    // The restream with its audio as Opus, mounted beside the camera's own at
    // <mount>/opus for viewers that take only Opus (Apple Home through go2rtc):
    // the same video, the audio decoded and encoded to Opus (16 kHz mono, 20 ms
    // frames) while someone pulls that track. Empty when there's no audio, an
    // encoding it doesn't decode (AAC-LATM), or GStreamer lacks an element.
    R_API static std::string create_restream_opus_launch_string(r_pipeline::r_encoding video_encoding, int video_format, r_utils::r_nullable<r_pipeline::r_encoding> maybe_audio_encoding);

    R_API r_disco::r_devices& get_devices();

    // The assigned cameras that keep their event subscription, their stream up or not: all but one held for a different
    // device at its address (its subscription is made again once its recording starts again).
    R_API std::set<std::string> cameras_with_events();

    // Talks to cameras (r_talk_manager.h): none with a camera held for a different device at its address.
    R_API r_talk_manager& talks() { return *_talk; }

    // Whether a camera can talk (r_talk_manager::talk_capable): 1 yes, 0 no, -1 not known yet.
    R_API int talk_capable(const std::string& camera_id) const;

    // System-password administration from the trusted local (desktop) admin UI.
    // These bypass /set_password's appliance rule (r_vss/r_appliance.h: only the
    // local token sets an appliance's password). That's deliberate: they're
    // reached only from the desktop window, which a headless appliance never
    // shows, so the cloud stays the only owner of an appliance's password.
    R_API void set_system_password(const std::string& password);
    R_API bool system_password_set() const;
    R_API void clear_system_password();

    // False when the web API's loopback port could not be had (see r_ws.h).
    R_API bool local_api_listening() const;

    // Remote access to the web API over HTTPS (see r_ws.h).
    R_API bool remote_access_configured() const;
    R_API bool remote_access_active() const;
    R_API void set_remote_access(bool enabled);
    // SHA-256 of the HTTPS certificate, "AB:CD:..." ("" if TLS is unavailable).
    R_API std::string tls_fingerprint() const;

    // The restream's RTSP credential (r_vss/r_rtsp_auth.h): user
    // r_rtsp_auth::RTSP_USER with this password, by Digest.
    R_API std::string rtsp_password() const { return _rtsp_password; }
    // Extra RTSP logins for local plugins (r_rtsp_logins.h), added and removed while running.
    R_API r_rtsp_logins& rtsp_logins() { return *_rtsp_logins; }

    R_API void write_metadata(const std::string& camera_id, const std::string& stream_tag, const std::string& json_data, int64_t timestamp_ms);

    R_API std::vector<std::string> get_loaded_system_plugins() const;
    R_API bool is_system_plugin_enabled(const std::string& plugin_name) const;
    R_API void set_system_plugin_enabled(const std::string& plugin_name, bool enabled);
    // Runs an action from a plugin's status message; false if it has none.
    R_API bool run_system_plugin_action(const std::string& plugin_name, const std::string& action);
    // From a thread other than the UI's: queued for the UI thread, which calls run_queued_system_plugin_actions.
    R_API bool queue_system_plugin_action(const std::string& plugin_name, const std::string& action);
    R_API size_t run_queued_system_plugin_actions();
    // A change to a plugin's setup from this recorder's own screens (r_system_plugin_host::change_plugin_setup), and
    // the plugin's setup and state for them to draw (get_plugin_setup).
    R_API r_plugin_setup_result change_system_plugin_setup(const std::string& plugin_name, const std::string& change_json);
    R_API std::string get_system_plugin_setup(const std::string& plugin_name) const;
    // Uninstalling a plugin the user installed in revere (r_system_plugin_host::can_uninstall):
    // marked now, deleted at the next start, so the caller restarts revere.
    R_API bool can_uninstall_system_plugin(const std::string& plugin_name) const;
    R_API bool mark_system_plugin_for_uninstall(const std::string& plugin_name, std::string& why);
    R_API std::string get_system_plugin_status(const std::string& plugin_name) const;
    R_API std::string get_system_plugin_status_message(const std::string& plugin_name) const;
    R_API std::string get_system_plugin_version(const std::string& plugin_name) const;

    // Revere Cloud's in-app install (r_vss/r_cloud_install.h), for the desktop and web UIs.
    R_API r_cloud_install_status get_cloud_install_status() const;
    R_API bool start_cloud_install(const std::string& accepted_terms_version, std::string& why);

    // The Plugins page's engine (r_vss/r_plugin_store.h), for the desktop and web UIs.
    R_API r_plugin_store& plugin_store() { return _plugin_store; }
    // The Plugins page's "Restart now" (a removal waits for the next start): asked for from any thread, and taken by
    // the program's main loop, which restarts revere the way it does for an uninstall.
    R_API void request_restart() { _restart_requested = true; }
    // Whether this run can restart itself: the program says (the desktop app can; a headless one only under a service
    // manager that starts it again). The Plugins page shows "Restart now" only when it can.
    R_API void set_can_restart(bool can) { _can_restart = can; }
    R_API bool can_restart() const { return _can_restart; }
    R_API bool take_restart_request() { return _restart_requested.exchange(false); }

    // "Keep this computer awake": the setting, the OS request and power events.
    R_API r_keep_awake& keep_awake() { return _keep_awake; }

    // Live restreaming state management (owned by r_stream_keeper for safe cleanup)
    R_API void add_live_restreaming_state(GstRTSPMedia* media, std::shared_ptr<live_restreaming_state> lrs) override;
    R_API void remove_live_restreaming_state(GstRTSPMedia* media) override;
    R_API void iterate_live_restreaming_states(const std::string& camera_id, std::function<void(live_restreaming_state&)> fn) override;

    // Queue overflow monitoring
    R_API size_t get_motion_engine_dropped_count();
    R_API size_t get_motion_engine_queue_size() const;
    R_API r_overflow_type get_current_overflow_flags() const;
    R_API size_t get_total_dropped_frames() const;

    // Simulated failure for leak testing. 0 = disabled. Must be set before streams start.
    R_API void set_sim_mttf_seconds(uint32_t mttf) { _sim_mttf_seconds = mttf; }

    R_API void set_motion_tuning_fn(r_motion_tuning_fn fn);
    R_API void set_system_plugin_api_result_cb(std::function<void(const std::string&, const std::string&)> fn);

private:
    void _entry_point();
    void _rtsp_server_entry_point();
    std::vector<r_disco::r_camera> _get_current_cameras();
    // True when one was left out only because its old recording is still closing, and hasn't been for long.
    bool _add_recording_contexts(const std::vector<r_disco::r_camera>& cameras);
    // Takes the cameras' contexts out of _streams and returns them, for the
    // caller to destroy after releasing _streams_mutex.
    std::vector<std::shared_ptr<r_recording_context>> _remove_recording_contexts(const std::vector<r_disco::r_camera>& cameras);
    void _tend_substreams();
    void _give_up_substream(const std::string& camera_id);
    void _forget_substream_key_frame(const std::string& camera_id);
    std::vector<r_stream_status> _fetch_stream_status() const;
    void _update_status_cache();
    void _publish_camera_states(const std::vector<r_stream_status>& status);
    void _update_retention_cache();
    // Keeps the cameras' recordings to the account Revere runs as: when a stream starts, then every 5 minutes.
    void _tend_recording_access();
    static void _live_restream_media_configure(GstRTSPMediaFactory* factory, GstRTSPMedia* media, gpointer user_data);
    void _remove_mount(const std::string& mount_path);
    void _stop(const std::string& id);
    void _release_pictures(const std::string& camera_id);
    // Closes the camera's thumbnail strip and pictures, and gives a stopped context to _teardowns. Not under
    // _streams_mutex: the strips' worker takes that under its own lock.
    void _tear_down(std::shared_ptr<r_recording_context> rc);
    static void _client_connected_cbs(GstRTSPServer* server, GstRTSPClient* client, r_stream_keeper* sk);
    static void _options_cbs(GstRTSPClient * client, GstRTSPContext * ctx, r_stream_keeper* sk);
    void _options_cb(GstRTSPClient * client, GstRTSPContext * ctx);
    void _create_playback_mount(const std::string& friendly_name, const std::string& url, uint64_t start_ts, uint64_t end_ts);

    friend struct r_stream_keeper_closing;   // the tests': a camera's files that take long to close
    friend struct r_stream_keeper_streams;   // the tests': a running keeper's recordings

    r_disco::r_devices& _devices;
    r_disco::r_agent& _agent;
    std::string _top_dir;
    mutable std::mutex _audio_policy_mutex;
    r_audio_policy _audio_policy;
    std::thread _th;
    uint32_t _sim_mttf_seconds {0};
    bool _running;
    mutable std::mutex _streams_mutex;  // Protects _streams and _suspended_cameras
    std::map<std::string, std::shared_ptr<r_recording_context>> _streams;
    std::set<std::string> _suspended_cameras;

    // Each camera's event subscription, kept across its stream's reconnects; its recording context attaches while
    // it's up. Contexts made under _streams_mutex are attached, and subscriptions of cameras that were changed or
    // removed are ended, after the lock is let go: those tell the context what's open, and it tells the plugins.
    r_camera_events_keeper _camera_events {
        [](const r_disco::r_camera& camera, r_cameras::r_camera_events::transition_fn t) { return r_cameras::make_camera_events(camera, std::move(t)); },
        [this](const std::string& camera_id, const r_cameras::r_camera_transition& t) { camera_transition(camera_id, t); },
        [this](const std::string& camera_id, const std::string& ipv4) { return _devices.may_contact_at(camera_id, ipv4); }
    };
    std::vector<std::weak_ptr<r_recording_context>> _events_to_attach;   // under _streams_mutex
    std::vector<r_disco::r_camera> _events_to_ensure;                      // under _streams_mutex
    std::vector<std::string> _events_to_drop;                            // under _streams_mutex
    // Ended subscriptions being destroyed (each waits for its thread, perhaps a request), off the keeper's thread.
    std::list<std::future<void>> _events_reaping;
    void _reap_events(std::vector<r_camera_events_keeper::events_ptr> events);
    void _settle_camera_events();

    // Each recording camera's substream recorder, when it has one (r_substream_recorder.h), and what to do about
    // them; keeper thread only.
    std::map<std::string, std::unique_ptr<r_substream_recorder>> _substreams;
    r_substream_governor _substream_governor;
    // Each camera's substream recorder's newest key frame and when it arrived (steady ms), for "now" snapshots; the
    // recorders write them on their source threads, the web server reads them.
    struct _sub_key_slot { r_live_key_frame key_frame; int64_t at_ms {0}; };
    mutable std::mutex _sub_key_frames_lock;
    std::map<std::string, _sub_key_slot> _sub_key_frames;
    // Which stream feeds each camera's motion engine (r_motion_source_governor) and which has been applied to it.
    r_motion_source_governor _motion_governor;
    std::map<std::string, motion_source> _motion_applied;
    // The same as each camera's status says it (r_stream_status::motion_view).
    std::map<std::string, motion_source_view> _motion_views;

    // Last-seen set of assigned camera ids, to notify system plugins only when
    // the assignment actually changes (a camera added or forgotten) — not on the
    // stream reconnects that leave the assigned set intact.
    std::set<std::string> _last_assigned_camera_ids;

    // Removed recording contexts are destroyed here, off the keeper's thread
    // (see r_teardown_queue); a camera isn't started again while its old one
    // is still pending. _stuck_warned: per camera, the 30 s steps of a stuck
    // teardown already logged (keeper thread only).
    r_teardown_queue _teardowns;
    // What the last pass's _add_recording_contexts said: the next pass comes soon.
    std::atomic<bool> _restart_soon {false};
    r_camera_network_watches _network_watches;
    // PTZ view pictures (ptz_view_frame).
    r_frame_taps _frame_taps;
    // Before _system_plugin_host, which reads from it until it's destroyed.
    r_frame_feeds _frame_feeds;
    // Talking to doorbells (r_talk_manager.h), for plugins. Before _system_plugin_host, which closes its plugins' talks.
    std::unique_ptr<r_talk_manager> _talk;
    std::map<std::string, int64_t> _stuck_warned;

    // Per-camera backoff state for cameras whose r_recording_context construction
    // throws (e.g. legacy nanots v1 .nts files that the v2 lib can't open).
    // Without this, the main loop retries every iteration with no sleep, flooding
    // logs and starving other work. Exponential backoff: 1s, 2s, 4s, ..., capped.
    // friendly_name + last_error are kept here so fetch_stream_status() can
    // surface failure info to the UI without re-resolving the camera object.
    struct _failed_camera_state
    {
        std::chrono::steady_clock::time_point next_retry_time;
        int attempt_count {0};
        std::string friendly_name;
        std::string last_error;
    };
    std::map<std::string, _failed_camera_state> _failed_cameras;
    // Cameras whose shared recording file has been logged (once each, not on every poll).
    std::set<std::string> _record_file_clash_logged;
    // Per camera, kept across reconnects; protected by _streams_mutex
    std::map<std::string, r_rtsp_transport> _rtsp_transports;
    // The settings each camera's recording was started from (keeper thread only).
    r_started_from _started_from;
    // Asks each camera which logins its stream offers, on its own thread (r_rtsp_login.h).
    r_rtsp_login_watch _login_watch;
    // Per camera: how soon a stream that died may start again (r_restart_backoff).
    std::map<std::string, r_restart_backoff> _restart_backoffs;
    // Each camera's analytics writer, kept across its stream's reconnects so a reconnect doesn't take a fresh block of
    // the analytics ring (r_md_writers). Released whenever a camera stops for anything else.
    r_md_writers _md_writers;
    // Set as stop() begins: the cameras are stopped first, and none is reaped or started again after.
    std::atomic<bool> _stopping {false};
    reconnect_log _reconnects;
    health_event_log _health_events;
    // New lagging episodes in each camera's watchdog count, and runs of stream failures (both keeper thread only).
    stall_counter _stall_episodes;
    failure_runs _failure_runs;
    // Reconnects asked for by a camera's lag watchdog, with their backoff.
    r_lag_reconnects _lag_reconnects;
    // Logs a teardown stuck past TEARDOWN_STUCK_MS, once per 30 s of it.
    void _warn_stuck_teardowns();
    bool _lag_reconnect(const std::string& camera_id, r_recording_context& rc);
    r_utils::r_work_q<r_stream_keeper_cmd, r_stream_keeper_result> _cmd_q;

    // Cached stream status for non-blocking reads from GUI thread
    // What the system plugins were last told of each camera: receiving_video, stream_failed. Keeper thread only.
    std::map<std::string, std::pair<bool, bool>> _published_camera_states;
    mutable std::mutex _status_cache_mutex;
    std::vector<r_stream_status> _status_cache;

    // Cached retention hours for non-blocking reads from GUI thread (updated hourly)
    mutable std::mutex _retention_cache_mutex;
    std::map<std::string, std::chrono::hours> _retention_cache;
    std::chrono::steady_clock::time_point _last_retention_update;

    r_recording_access _recording_access;
    // Only on the keeper's thread.
    std::chrono::steady_clock::time_point _last_recording_access;
    bool _recording_access_due{true};

    std::thread _rtsp_server_th;
    // The RTSP server thread's loop, published for stop() to quit it.
    std::mutex _rtsp_loop_mutex;
    GMainContext* _rtsp_context {nullptr};
    GMainLoop* _rtsp_loop {nullptr};
    GMainLoop* _loop;
    GstRTSPServer* _server;
    GstRTSPAuth* _rtsp_auth {nullptr};
    std::string _rtsp_password;
    std::unique_ptr<r_rtsp_logins> _rtsp_logins;
    GstRTSPMountPoints* _mounts;
    std::vector<GstRTSPMediaFactory*> _factories;
    r_motion_tuning_fn _motion_tuning_fn;
    r_motion_event_plugin_host _meph;
    r_doorbell_rings _doorbell_rings;
    r_press_check _press_check;

    // The mail listener for doorbells that send rings by email (r_mail_rings), running only while one is set to:
    // keeper thread only, but for _mail_doorbells, which its connections read.
    std::unique_ptr<r_mail_rings> _mail_rings;
    std::string _mail_rings_bind;
    // Guards _mail_rings and _mail_rings_bind for readers on other threads (doorbell_mail_setup); the keeper thread
    // replaces them through _set_mail_rings.
    mutable std::mutex _mail_rings_lock;
    void _set_mail_rings(std::unique_ptr<r_mail_rings> rings, const std::string& bind);
    mutable std::mutex _mail_doorbells_lock;
    std::map<std::string, std::string> _mail_doorbells;   // by address, to the camera's id
    // A new login was made (new_doorbell_mail_login, any thread): _tend_mail_rings restarts the listener with it.
    std::atomic<bool> _mail_login_changed {false};
    void _tend_mail_rings(const std::vector<r_disco::r_camera>& assigned);
    r_motion_event_tee _motion_tee;
    r_motion_engine _motionEngine;
    // Revere's own pressure (r_pressure.h), made in the constructor with its sources. Stopped before the engine and the
    // plugin host go (a plugin reads it).
    std::unique_ptr<r_pressure_monitor> _pressure;
    std::atomic<bool> _pressure_enabled {false};
    // Turning pressure on or off, and start(): one at a time, so the monitor's thread is started or stopped once.
    std::mutex _pressure_switch_lock;
    bool _pressure_may_run {false};   // start() has run; under _pressure_switch_lock
    r_system_plugin_host _system_plugin_host;
    r_cloud_install _cloud_install;   // after _system_plugin_host, which it loads into: destroyed first
    r_plugin_store _plugin_store;     // the same: it loads into _system_plugin_host
    std::atomic<bool> _restart_requested {false};
    std::atomic<bool> _can_restart {false};
    r_keep_awake _keep_awake;
    r_ws _ws;
    r_prune _prune;

    // Live restreaming states - owned here so cleanup callback can safely access them
    // even after r_recording_context is destroyed
    mutable std::mutex _live_restreaming_states_lok;
    std::map<GstRTSPMedia*, std::shared_ptr<live_restreaming_state>> _live_restreaming_states;

    // Overflow tracking
    std::chrono::steady_clock::time_point _last_overflow_log_time;
    std::chrono::steady_clock::time_point _last_overflow_time;
    size_t _total_motion_dropped {0};
    size_t _total_restream_dropped {0};
    // Live restream drops per session since the last overflow warning.
    std::map<uint64_t, restream_overflow> _restream_overflow_since_log;
    std::chrono::steady_clock::time_point _restream_overflow_window_start {std::chrono::steady_clock::now()};
    r_overflow_type _current_overflow_flags {r_overflow_type::none};

    // Runs over tier 3 cameras' motion when a motion plugin offers object
    // detection. Kept (stopped) after stop() so late transitions are harmless.
    mutable std::mutex _detection_pass_lock;
    std::unique_ptr<r_detection_pass> _detection_pass;
    // Each recording camera's thumbnail strip, kept by one thread of its own (r_thumb_maker.h).
    std::unique_ptr<r_thumb_maker> _thumb_maker;
    // Each motion-detecting camera's event pictures: the frames motion and object detection decoded anyway, kept by one
    // thread of its own (r_event_pictures.h).
    std::unique_ptr<r_event_picture_keeper> _event_pictures;
    // Each event's best frames at full size (r_best_frames.h), for a recorder whose events are described by a model:
    // off until set_best_frames says how many an event keeps. Only of cameras object detection looks at here (tier 3).
    std::unique_ptr<r_best_frame_keeper> _best_frames;
    // One write to a best-frame file at a time, and none while a camera's files are let go (_release_best_frames).
    std::mutex _best_frames_file_lock;
    // When each camera was last said to have no room for its file (steady ms), so it is said once a day.
    std::map<std::string, int64_t> _best_frames_no_room;
    // Keeps one frame in the camera's best-frame file, making the file first when the disk has room for it.
    bool _keep_best_frame(const std::string& camera_id, const r_best_frame& frame);
    // The longer side of the larger picture a look at the camera also makes; 0 when its best frames aren't kept.
    uint16_t _best_frame_edge(const std::string& camera_id);
    // What is held of the camera is dropped, and a frame of its being written is written before this returns: what
    // stops a camera's stream may delete or move its files next.
    void _release_best_frames(const std::string& camera_id);
    // The camera of a stream that is up, as the stream holds it (no read of the cameras database); null for none.
    r_utils::r_nullable<r_disco::r_camera> _stream_camera(const std::string& camera_id);
    std::set<std::string> _no_detector_logged;     // tier-3 cameras already warned about, under _detection_pass_lock

    // Motion tiers (milestone 5).
    void _on_mog2_event(r_motion_event evt, const std::string& camera_id, int64_t ts);
    static void _on_detection_bus(void* userdata, const r_detection& det, int64_t posted_at_ms);
    void _tier_tick();
    void _remove_motion_work_context(const std::string& camera_id);
    // Whether each running recording context was built on the camera's smaller stream (r_camera::record_from).
    std::map<std::string, bool> _recording_from_sub;
    // Cameras set to the smaller stream that it is not delivering for: on main for a while (r_sub_record_governor).
    r_sub_record_governor _sub_record_governor;
    // Whether each smaller stream may be recorded to its file, or that is another camera's recording.
    r_substream_file_guard _substream_files;
    std::vector<r_disco::r_camera> _cameras_on_the_wrong_stream();
    std::vector<r_disco::r_camera> _cameras_held_for_address(const std::vector<r_disco::r_camera>& running);
    std::vector<r_disco::r_camera> _cameras_stopped(const std::vector<r_disco::r_camera>& running);
    void _camera_class_output(const std::string& camera_id, const r_cameras::r_camera_transition& t, int64_t now_ms);
    // A doorbell's press (a visitor event going active on a camera whose kind is "doorbell"): a ring, unless it's
    // within r_doorbell_rings::DEBOUNCE_MS of the last. Stored in the camera's metadata and handed to plugins.
    // A press of a doorbell at press_ms, as source reported it ("onvif", "reolink_email").
    void _doorbell_press(const std::string& camera_id, int64_t press_ms, const std::string& source = "onvif");
    void _pass_found(const std::string& camera_id, const std::vector<r_detection>& detections, const std::vector<r_detection>& frame);
    void _pass_session(const r_detection_session& session);
    bool _motion_detection_on(const std::string& camera_id);
    std::string _camera_name(const std::string& camera_id);

    mutable std::mutex _tier_lock;
    r_tier_controller _tiers;
    std::map<std::string, int64_t> _mog2_starts;                       // camera id -> its MOG2 event's start
    std::map<std::string, int64_t> _camera_class_starts;               // camera id + "|" + class -> start (tier 2)
    r_pass_sent _emitted_first;                                        // camera id -> every find of its session already on the bus (tier 3)
    // Tier 3's parked cars (r_tier_outputs' pass_*): the detection pass's own static anchors, kept across restarts in
    // the top dir's detection_pass_static_anchors.json. The YOLO plugin's are its own (tier 1). Thread-safe.
    r_early_alerts _pass_anchors;
    std::string _pass_anchors_path() const;
    void _save_pass_anchors();
    std::set<std::string> _tiers_restored;                             // cameras whose saved verification was given back
};

}

#endif
