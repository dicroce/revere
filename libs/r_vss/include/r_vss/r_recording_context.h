
#ifndef __r_vss_r_recording_context_h
#define __r_vss_r_recording_context_h

#include "r_vss/r_restream_track.h"
#include "r_vss/r_live_key_frame.h"
#include "r_vss/r_key_interval.h"
#include "r_vss/r_lag_watchdog.h"
#include "r_vss/r_ts_discipline.h"
#include "r_vss/r_stream_keeper.h"
#include "r_vss/r_live_restream_host.h"
#include "r_vss/r_ws.h"
#include "r_disco/r_camera.h"
#include "r_pipeline/r_gst_source.h"
#include "r_pipeline/r_sample_context.h"
#include "r_pipeline/r_gst_buffer.h"
#include "r_pipeline/r_stream_info.h"
#include "r_storage/r_storage_file.h"
#include "r_storage/r_md_storage_file.h"
#include "r_vss/r_md_writers.h"
#include "r_utils/r_blocking_q.h"
#include "r_utils/r_macro.h"
#include <atomic>
#include <functional>
#include <mutex>
#include <chrono>
#include <cstdint>
#include <deque>
#include <map>
#include <string>
#include <vector>
#include <map>
#include <tuple>
#include <thread>
#include <utility>
#include <deque>
#include <memory>
#include <set>
#include "r_cameras/r_camera_events.h"
#include "r_vss/r_motion_storage_sink.h"

struct _GstRTSPMediaFactory;
typedef _GstRTSPMediaFactory GstRTSPMediaFactory;

struct _GstRTSPMedia;
typedef _GstRTSPMedia GstRTSPMedia;

namespace r_vss
{

// Maximum frames to buffer for live restreaming before dropping old frames
// At 30fps, 300 frames = 10 seconds of buffer
constexpr size_t LIVE_RESTREAM_MAX_QUEUE_SIZE = 300;

// Maximum frames to buffer for playback restreaming
// Increased from 120 to 300 to accommodate 5-second fetches without dropping frames
// Video at 30fps: ~150 frames per 5 seconds
// Audio at 50fps: ~250 frames per 5 seconds
// 300 frame buffer ensures no drops for both streams
constexpr size_t PLAYBACK_RESTREAM_MAX_QUEUE_SIZE = 300;

// Safety cap for the per-camera video GOP cache used for fast-start of new
// live RTSP viewers. The cache is normally cleared on every keyframe, so it
// only grows beyond a typical GOP if a source stops producing keyframes.
constexpr size_t GOP_CACHE_MAX_FRAMES = 300;

// Live-edge catch-up. Transmission to a live viewer is paced at 1x by the
// outgoing timestamps, so any backlog that builds in that viewer's queue (a
// client stall, transient load, a storage-write hiccup upstream) would
// otherwise persist forever as a standing extra latency — and viewers that
// stalled differently end up seconds apart on the same camera. While a
// viewer's video queue depth is above the high water mark we compress its
// outgoing timestamps by CATCHUP_RATE (the client plays that much faster
// than real time, so the queue drains smoothly — no visible jump); the slew
// disengages at the low water mark. The same accumulated skew is applied to
// the session's audio timestamps so A/V stay in sync.
constexpr size_t LIVE_RESTREAM_CATCHUP_HIGH_WATER_FRAMES = 30;
constexpr size_t LIVE_RESTREAM_CATCHUP_LOW_WATER_FRAMES = 8;
constexpr double LIVE_RESTREAM_CATCHUP_RATE = 0.10;

class r_recording_context;

// Prefix for a camera's GStreamer element names (its pipeline, depayloaders,
// appsinks): the friendly name, or the camera id when it has none, then "_".
R_API std::string recording_source_name_prefix(const r_disco::r_camera& camera);

// The camera's SDP media as a session uses them: without its audio when the session doesn't record audio
// (r_audio_policy.h), so nothing downstream (storage, the RTSP restream, the plugins' feeds) has an audio track.
R_API std::map<std::string, r_pipeline::r_sdp_media> recording_sdp_medias(const std::map<std::string, r_pipeline::r_sdp_media>& medias, bool records_audio);

// One audio sample from the camera, as the session's sinks take it.
struct r_audio_sample
{
    const uint8_t* data {nullptr};
    size_t size {0};
    bool key {false};
    int64_t ts {0};    // the stream's time, ms
    int64_t pts {0};
};

// Where a kept audio sample goes: the recording's storage, the plugins' frame feeds and the live restream sessions,
// after prepare (the first sample's write context, the session's counts; false drops the sample).
struct r_audio_sinks
{
    std::function<bool()> prepare;
    std::function<void(const r_audio_sample&)> store;
    std::function<void(const r_audio_sample&)> feed;
    std::function<void(const r_audio_sample&)> restream;
};

// The audio callback's gate: with the session's audio off (r_audio_policy.h) the sample goes nowhere and prepare
// isn't called; on, it's prepared and goes to storage, the feeds and the restream, in that order. Whether it went.
R_API bool route_audio_sample(bool records_audio, const r_audio_sample& sample, const r_audio_sinks& sinks);

// The camera's audio encoding as the session's RTSP restream gets it: none when the session doesn't record audio, so
// the restream has video only, even though the camera still sends audio.
R_API r_utils::r_nullable<r_pipeline::r_encoding> recording_audio_encoding(const r_utils::r_nullable<r_pipeline::r_encoding>& encoding, bool records_audio);

// The audio encoding the camera's SDP announces (none when it announces no audio, or one we don't know). The source knows
// it only once a packet has come (sample_context::audio_encoding), which for a sound that is quiet may be never.
R_API r_utils::r_nullable<r_pipeline::r_encoding> announced_audio_encoding(const std::map<std::string, r_pipeline::r_sdp_media>& medias);

// The codec parameters a stream's video is stored with: the SDP's (sdp_codec_parameters), plus the source's caps
// (encoded_video_sample_caps), its frame rate, and the H.264 or H.265 parameter sets it saw.
R_API std::string stored_video_codec_parameters(const std::string& video_codec_name, const std::string& sdp_codec_parameters,
                                                r_pipeline::r_gst_source& source, const r_pipeline::sample_context& sc);

struct _frame_context
{
    uint64_t gst_pts;
    uint64_t gst_dts;
    bool key;
    r_pipeline::r_gst_buffer buffer;
};

// The need-data handler for a live restream appsrc: waits for the next frame
// on `q` and pushes it. It keeps waiting (in short slices) until a frame comes
// or the appsrc is being shut down. Returning without pushing would leave the
// appsrc waiting for a push that nothing makes (it asks for data again only
// after one), so a source that paused for a few seconds stalled the track for
// the rest of the session while its queue filled.
// audio: send DISCONT only where the track's times break (r_restream_track_gate::breaks); video buffers keep their flags.
R_API void restream_feed(GstElement* appsrc, r_utils::r_blocking_q<_frame_context>& q, r_restream_track_gate& gate, bool audio = false);

// One entry in the per-camera GOP cache. Stores the original source pts
// (in milliseconds, as delivered by the gst source) so the relative spacing
// can be reconstructed when bursting into a newly-connected viewer's queue.
// (The newest video key frame as received, for the detection pass's first look, is r_live_key_frame.)

struct _gop_cache_entry
{
    int64_t pts;
    bool key;
    r_pipeline::r_gst_buffer buffer;
    // The time storage gave the frame, set once write_frame() returns. A frame whose
    // write threw keeps the sentinel, and a feed's start at the newest key frame
    // (r_frame_feeds) isn't given a GOP with one.
    int64_t stored_ts {NOT_STORED};
    static constexpr int64_t NOT_STORED = INT64_MIN;
};

// The cache's newest frame (the one just written) gets the time storage gave it.
R_API void stamp_newest_gop_frame(std::deque<_gop_cache_entry>& cache, int64_t stored_ts);

// The cached GOP as a frame feed takes it, each frame mapped for reading into maps,
// which must outlive the result. A frame never stamped is marked not stored.
R_API std::vector<r_gop_frame> gop_for_feeds(const std::deque<_gop_cache_entry>& cache, std::vector<r_pipeline::r_gst_buffer::r_map_info>& maps);

// What a viewer's sound is counted from (taken off its pts), asked with the first sound it gets: the viewer's picture, so
// that sound which begins later is as far behind the picture as it was sent, not at its start. Sound from before the
// picture began, or less than the skew after it, starts at 0 as it comes: the times are unsigned.
inline uint64_t restream_sound_base(uint64_t pts_ns, uint64_t skew_ns, uint64_t picture_base_ns)
{
    return pts_ns >= picture_base_ns + skew_ns ? picture_base_ns : pts_ns - skew_ns;
}
// The time a viewer gets for its sound at pts_ns. Never below 0: sound from before the picture's start, or moved back
// (r_sound_place) in a viewer's first seconds.
inline uint64_t restream_sound_time(uint64_t pts_ns, uint64_t base_ns, uint64_t skew_ns)
{
    return pts_ns > base_ns + skew_ns ? pts_ns - base_ns - skew_ns : 0;
}

struct live_restreaming_state
{
    r_recording_context* rc {nullptr};
    r_live_restream_host* sk {nullptr};  // For cleanup callback to safely access the map
    GstRTSPMedia* media {nullptr};
    std::string camera_id;  // To identify which camera this state belongs to

    GstElement* v_appsrc {nullptr};
    GstElement* a_appsrc {nullptr};
    // An Opus (/opus) session's AAC decoder: its appsrc is pcmsrc and takes the
    // audio as R_RESTREAM_PCM_CAPS (see restream_pcm). Null for every other session.
    std::shared_ptr<r_av::r_audio_decoder> pcm_decoder;
    // Names the session in logs: "<camera> session <n>".
    uint64_t session_id {0};
    std::string camera_name;
    // Whether each track's pipeline branch is asking for data; audio is only
    // queued while it is (see r_restream_track_gate).
    r_restream_track_gate video_gate;
    r_restream_track_gate audio_gate;
    bool audio_unread {false}; // source thread only: audio is being left out
    bool has_sound {false};    // was offered a sound track (r_restream_offer); set before the state is shared
    std::chrono::steady_clock::time_point created_at {std::chrono::steady_clock::now()};
    // The viewer has its first picture, and the times it is counted from (first_restream_v_*) are set. The sound's thread
    // reads them once this is true, hence atomic and set after them.
    std::atomic<bool> live_restream_key_sent {false};
    // Set true at LRS creation; the source thread drains the recording
    // context's GOP cache into this LRS on the next video frame, then clears
    // the flag. This lets a new viewer get frames immediately instead of
    // waiting for the source's next IDR.
    bool needs_gop_replay {true};
    bool first_restream_v_times_set {false};
    uint64_t first_restream_v_pts {0};
    uint64_t first_restream_v_dts {0};
    bool first_restream_a_times_set {false};
    uint64_t first_restream_a_pts {0};
    uint64_t first_restream_a_dts {0};
    // Live-edge catch-up state (see LIVE_RESTREAM_CATCHUP_* above). The bool
    // and last-pts fields are touched only by the video source thread;
    // catchup_skew_ns is also read by the audio thread, hence atomic. The skew
    // is subtracted from every outgoing pts/dts and only ever grows — it is a
    // permanent shift of the session's timeline, which is fine because only
    // deltas pace transmission.
    bool catching_up {false};
    bool last_catchup_v_pts_set {false};
    uint64_t last_catchup_v_pts_ns {0};
    std::atomic<uint64_t> catchup_skew_ns {0};
    // Bounded queues - drop oldest frames when full to prevent memory exhaustion
    r_utils::r_blocking_q<struct _frame_context> video_samples{LIVE_RESTREAM_MAX_QUEUE_SIZE};
    r_utils::r_blocking_q<struct _frame_context> audio_samples{LIVE_RESTREAM_MAX_QUEUE_SIZE};
};

// One camera stream's video to its live restream viewers: a cache of the newest GOP, which a viewer that connects is
// brought up to date from (a burst of compressed timestamps, so it plays them as fast as it can and doesn't stay a GOP
// behind), then each frame to every viewer's queue with the catch-up slew. Used by a recording context for the main
// stream and by a substream recorder for the smaller one. Called from the stream's source thread only.
class r_live_video_fanout final
{
public:
    // Calls fn on each viewer of the stream.
    typedef std::function<void(const std::function<void(live_restreaming_state&)>& fn)> for_each_viewer_t;

    // A frame as the source delivered it (pts in ms): into the cache, and to every viewer.
    R_API void post(int64_t pts, bool key, const r_pipeline::r_gst_buffer& buffer, const for_each_viewer_t& for_each_viewer);

    // Frames in the cache.
    R_API size_t cached_frames() const { return _gop_cache.size(); }

    // For frame feeds that start at the newest key frame (r_frame_feeds): the newest cached frame (the one just
    // written) gets the time storage gave it, and the cached GOP as a feed takes it (gop_for_feeds()).
    void stamp_newest(int64_t stored_ts) { stamp_newest_gop_frame(_gop_cache, stored_ts); }
    std::vector<r_gop_frame> gop_for_feeds(std::vector<r_pipeline::r_gst_buffer::r_map_info>& maps) const
    {
        return r_vss::gop_for_feeds(_gop_cache, maps);
    }

private:
    std::deque<_gop_cache_entry> _gop_cache;
};

// Sets up one viewer session of a video-only live restream mount (a substream's): its appsrc with `caps`, and its
// state, registered with the keeper under `key` (the camera's id and "/sub", so r_live_video_fanout finds it). `name`
// names the session in logs.
R_API void live_restream_configure_video_only(r_live_restream_host* sk, GstRTSPMedia* media, const std::string& key, const std::string& name, const r_pipeline::r_gst_caps& caps);

// How long a camera's picture may stay away before its stream counts as dead.
constexpr std::chrono::seconds STREAM_DEAD_AFTER {20};

// Whether a recording's stream is dead, so the stream keeper starts it again: it `ended` (the camera closed it, or it
// failed), or no picture has come for longer than STREAM_DEAD_AFTER. Sound that stays away says nothing: some cameras
// announce sound and send it only while there is some, or never, and starting those again every 20 s left holes in a
// recording whose picture was fine.
R_API bool recording_stream_dead(bool ended, std::chrono::system_clock::duration since_video);

// What storage_timeline_lag_ms() answers, from whether video has arrived, the newest video timestamp written (-1: none
// since the recording was opened) and the time now, both in ms since the epoch.
R_API int64_t recording_timeline_lag_ms(bool got_video, int64_t written_video_ts, int64_t now_ms);

class r_recording_context
{
public:
    // `md_writers`: where the camera's analytics writer is kept across its reconnects (the stream keeper's); without
    // one, this context makes its own.
    R_API r_recording_context(r_stream_keeper* sk, const r_disco::r_camera& camera, const std::string& top_dir, r_ws& ws, uint32_t sim_mttf_seconds = 0, const std::string& rtsp_protocols = "TCP", r_md_writers* md_writers = nullptr);
    R_API r_recording_context(const r_recording_context&) = delete;
    R_API r_recording_context(r_recording_context&&) = delete;
    R_API ~r_recording_context() noexcept;

    R_API r_recording_context& operator=(const r_recording_context&) = delete;
    R_API r_recording_context& operator=(r_recording_context&&) noexcept = delete;

    // 20 s without video, the camera ended the stream or it failed, or drop() (recording_stream_dead). Never because of
    // sound that is quiet; sound that ran for an hour and broke off is worth one drop() (r_sound_watch).
    R_API bool dead() const;
    // Marks this stream dead now, so the stream keeper ends it (a TEARDOWN, the sockets closed) and starts it again,
    // without waiting for it to go quiet: the network it was on changed.
    R_API void drop() { _die = true; }

    R_API r_disco::r_camera camera() const;

    R_API int32_t bytes_per_second() const;

    R_API bool receiving_video() const;
    // The path of the camera's live restream mount ("/<name>"), once it has one; empty before.
    R_API std::string restream_mount_path() const { std::lock_guard<std::mutex> g(_restream_mount_lock); return _restream_mount_path; }
    // Motion detection's key frames come from the camera's smaller stream, not from here (the stream keeper decides:
    // see r_motion_source_governor). This context then posts none to the motion engine.
    R_API void set_motion_from_sub(bool from_sub) { _motion_from_sub = from_sub; }
    R_API bool motion_from_sub() const { return _motion_from_sub; }
    // How far apart its key frames come (r_key_interval); negative until it has had two.
    R_API int64_t key_interval_ms() const { return _key_interval.interval_ms(); }
    // Milliseconds since the newest video frame arrived; a very large number when none has.
    R_API int64_t video_age_ms() const;
    // The same, but since the context was made when no frame has come yet: a stream just started isn't a silent one.
    R_API int64_t quiet_ms() const;
    // From the first video frame to the newest; zero before the first.
    R_API std::chrono::milliseconds streamed_for() const;

    // The camera answered: its SDP arrived, so it is reachable and speaks RTSP
    R_API bool answered() const { return _answered; }

    // The RTSP transport this attempt uses ("TCP" or "UDP")
    R_API const std::string& rtsp_protocols() const { return _rtsp_protocols; }

    // Whether this session records the camera's audio: the audio policy when it started (r_audio_policy.h)
    R_API bool records_audio() const { return _records_audio; }

    // How far storage persistence trails frame reception, in ms: the newest
    // video frame received versus when the newest one written to storage was
    // received. ~0 when healthy; it's the queue's delay while frames wait
    // behind a slow disk (writes happen on the storage file's writer thread),
    // and grows steadily while writes fail. Reception-based signals like
    // receiving_video() and dead() can't see either, because the frames still
    // arrive from the camera.
    R_API int64_t storage_write_lag_ms() const;

    // How far the written video timeline trails the wall clock, in ms: now
    // minus the newest video timestamp actually written to storage. ~0 when
    // healthy. Grows when the recorded timeline detaches from real time (e.g.
    // a source timestamp discontinuity), a state in which writes succeed —
    // storage_write_lag_ms() stays 0 — but time-based queries find no recent
    // video. -1 while video arrives but none of it has been written since the
    // recording was opened: not known, rather than up to now. 0 before any
    // video has arrived.
    R_API int64_t storage_timeline_lag_ms() const;

    // The camera's clock against ours (r_ts_discipline): how far it has drifted
    // in ms (negative: fast), since when (ms since the epoch, 0 before the first
    // frame), and how many times it jumped. The recording is corrected for it.
    R_API int64_t clock_drift_ms() const { return _ts_discipline.drift_ms(); }
    R_API int64_t clock_anchored_at_ms() const { return _ts_discipline.anchored_at_ms(); }
    R_API int clock_jumps() const { return _ts_discipline.jumps(); }

    // How far this camera's frames reach us behind live (see r_lag_watchdog).
    // wants_reconnect: far enough behind, for long enough, that the stream
    // keeper should reconnect it to drop the backlog (it decides, with backoff).
    R_API r_lag_snapshot ingest_lag() const;
    // Takes the current lag as live (r_lag_watchdog::reanchor).
    R_API void accept_ingest_lag();

    R_API r_storage::r_md_storage_file& metadata_storage();

    R_API void write_metadata(const std::string& stream_tag, const std::string& json_data, int64_t timestamp_ms);

    R_API void live_restream_media_configure(GstRTSPMediaFactory* factory, GstRTSPMedia* media);

    R_API void stop();

    // One of its camera's event transitions, from the stream keeper's subscription (r_camera_events_keeper), while
    // attached. Tiers 2 and 3: the camera's motion goes to the motion ring (.mdb) in place of MOG2's: a run of 1s when
    // an event ends, 0 each second between.
    R_API void on_camera_transition(const r_cameras::r_camera_transition& t);

    // The newest key frame received (null before the first).
    R_API r_utils::r_nullable<r_live_key_frame> latest_key_frame() const;

    // The codec name and parameters the newest key frame was stored with (both "" before the first). Unlike the
    // camera's stored description, these carry the running stream's SPS.
    R_API std::pair<std::string, std::string> latest_key_codec() const;

private:
    void _camera_motion_tick(int64_t ts);
    void _close_camera_motion_ring();
public:

private:
    static void _live_restream_cleanup_cbs(live_restreaming_state* lrs);
    // For each picture, and each sound packet, of a camera that announces sound: makes its live address (again) when
    // that has to change (r_restream_offer).
    void _offer_restream_for_picture(const r_pipeline::sample_context& sc, int64_t steady_ms);
    void _offer_restream_for_sound(const r_pipeline::sample_context& sc);

    r_stream_keeper* _sk;
    r_disco::r_camera _camera;
    std::string _top_dir;
    r_pipeline::r_gst_source _source;
    r_storage::r_storage_file _storage_file;
    std::shared_ptr<r_storage::r_md_storage_file> _md_storage_file;
    r_utils::r_nullable<r_storage::r_storage_write_context> _maybe_video_storage_write_context;
    r_utils::r_nullable<r_storage::r_storage_write_context> _maybe_audio_storage_write_context;
    std::chrono::system_clock::time_point _last_v_time;
    std::chrono::system_clock::time_point _last_v_write_time; // creation: storage_write_lag_ms() before the first write
    bool _has_audio;
    bool _records_audio {true};
    std::chrono::system_clock::time_point _stream_start_ts;
    bool _stream_start_ts_set;
    uint64_t _v_bytes_received;
    uint64_t _a_bytes_received;
    std::map<std::string, r_pipeline::r_sdp_media> _sdp_medias;
    r_utils::r_nullable<r_pipeline::r_gst_caps> _video_caps;
    r_utils::r_nullable<r_pipeline::r_gst_caps> _audio_caps;
    mutable std::mutex _restream_mount_lock;
    std::string _restream_mount_path;
    r_restream_offer _restream_offer;       // with the path, under its lock
    bool _restream_closed {false};          // the destructor took the address away: it isn't made again
    bool _restream_quiet_said {false};
    bool _got_first_audio_sample;
    std::atomic<bool> _got_first_video_sample;
    std::chrono::system_clock::time_point _first_v_time {};   // set before _got_first_video_sample
    std::atomic<bool> _motion_from_sub {false};
    r_key_interval _key_interval;
    std::atomic<bool> _answered {false};
    std::string _rtsp_protocols;

    // Sliding-window bitrate tracking. Samples are (timestamp, cumulative bytes).
    // Appended at most once every 500ms from the packet receive paths; trimmed to
    // a 30s retention so bytes_per_second() can compute rate over the last ~10s.
    mutable std::mutex _byte_rate_mutex;
    // Fed from the video sample callback, read by the stream keeper.
    mutable std::mutex _lag_lok;
    r_lag_watchdog _lag;
    // Keeps the recorded timeline on the wall clock. Fed from the video sample
    // callback; the audio callback reads its correction.
    r_ts_discipline _ts_discipline;
    // Where sound belongs whose own time can't be right: told of each picture, asked for each sound packet.
    r_sound_place _sound_place;
    int64_t _sound_placed_said_ms {0};   // the sound callback's
    // Tells the log of announced sound that stays away for long, and of its return.
    r_sound_watch _sound_watch;
    mutable std::deque<std::pair<std::chrono::system_clock::time_point, uint64_t>> _byte_rate_samples;

    void _record_byte_sample();
    // Feeds the lag watchdog one video frame and logs what it found; returns its lag, ms.
    int64_t _watch_lag(int64_t pts);
    std::atomic<bool> _die;
    r_ws& _ws;
    // Per-camera rolling cache of video frames since the last keyframe.
    // Only touched by the source thread inside the video sample callback —
    // no mutex needed. Drained into a new live RTSP viewer's queue when
    // their LRS appears with needs_gop_replay set.
    r_live_video_fanout _video_fanout;

    std::mutex _camera_motion_lock;
    std::unique_ptr<r_ring_storage_sink> _camera_motion_ring;
    std::set<std::string> _camera_motion_sources;   // sources in motion now
    bool _camera_motion_notified {false};          // a window the system plugins were told opened (tiers 2 and 3)
    bool _camera_motion_pictures {false};          // that window's first and last pictures are made on purpose (tier 2)
    int64_t _camera_motion_start_ms {0};
    int64_t _camera_motion_first_ts {0};
    int64_t _camera_motion_last_s {-1};

    // A reference to the newest key frame (set on the GStreamer thread, read by
    // the detection pass).
    mutable std::mutex _latest_key_lock;
    bool _has_latest_key {false};
    int64_t _latest_key_ts {0};
    r_pipeline::r_gst_buffer _latest_key_buffer;
    std::string _latest_key_codec_name;
    std::string _latest_key_codec_parameters;
};

}

#endif
