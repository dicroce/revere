
#ifndef __vision_pipeline_host_h
#define __vision_pipeline_host_h

#include "r_utils/r_nullable.h"
#include <string>
#include <map>
#include <deque>
#include <set>
#include <vector>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <chrono>
#include <atomic>
#include <SDL.h>
#include "layouts.h"
#include "configure_state.h"
#include "stream_info.h"
#include "sample.h"
#include "timerange.h"
#include "render_context.h"
#include "frame.h"
#include "control_bar.h"
#include "r_ui_utils/view_status.h"
#include "r_vss/r_display_key_frame.h"

namespace vision
{

// Presentation pacing (see pipeline_host::load_video_textures)
constexpr size_t PRESENTATION_MAX_QUEUE = 12;           // decoded frames buffered per stream; must
                                                        // hold PRESENTATION_MAX_DESIRED_BUFFER_MS of
                                                        // content at typical frame rates (12 ≈ 480ms
                                                        // at 25fps)
constexpr int64_t PRESENTATION_CUSHION_MS = 50;         // initial buffer target for a new stream
constexpr int64_t PRESENTATION_DISCONTINUITY_MS = 1000; // pts jump that forces a re-anchor
constexpr int64_t PRESENTATION_LATE_MS = 20;            // presented this far past due counts as late
constexpr int64_t PRESENTATION_RETARD_STEP_MS = 15;     // max latency added per late present
constexpr double PRESENTATION_MAX_DESIRED_BUFFER_MS = 400.0; // ceiling for the learned buffer target
constexpr double PRESENTATION_DESIRED_DECAY_MS = 0.02;  // buffer-target decay per on-time present
                                                        // (~0.5 ms/s at 25fps — slowly reclaims
                                                        // latency when delivery behaves)
constexpr double PRESENTATION_DRAIN_GAIN = 0.05;        // proportional drain of buffer above target
constexpr double PRESENTATION_DRAIN_MAX_MS = 2.0;       // max drain per present
constexpr int64_t STATS_WINDOW_SECONDS = 10;            // smoothness stats window
constexpr int64_t STATS_HEARTBEAT_SECONDS = 300;        // a window with no trouble is logged at most
                                                        // this often (a troubled one always is)

// Playback gap skipping (see pipeline_host::_check_playback_advance)
constexpr int64_t PLAYBACK_END_STALL_MS = 2000;         // playback pipe quiet this long after frames
                                                        // flowed = its range has ended
constexpr int64_t PLAYBACK_EMPTY_RANGE_MS = 5000;       // no frame at all this long after play() =
                                                        // the range held no footage
constexpr int PLAYBACK_MAX_ADVANCE_STREAK = 3;          // consecutive no-progress advances before
                                                        // giving up (avoids a restart loop)
constexpr int64_t PLAYBACK_PROGRESS_RESET_S = 5;        // this much footage played resets the streak
constexpr int64_t PLAYBACK_LIVE_EDGE_SLACK_S = 5;       // a next start this close to now goes live
constexpr int64_t PLAYBACK_SEGMENT_LOOKAHEAD_H = 6;     // first /contents lookahead (web UI uses 6h)

// Log-only smoothness instrumentation, accumulated per stream over each stats
// window. A window is logged when it had trouble (troubled()), and otherwise only
// the first and then one every STATS_HEARTBEAT_SECONDS, so smooth playback doesn't
// fill the log. Interpretation:
//   pts_d   — delta between consecutive frame timestamps. Uneven values mean
//             the camera itself stamps jittery timestamps (e.g. at send time
//             rather than capture time).
//   arr_jit — |arrival interval − pts interval|: network + encoder delivery
//             jitter. Sustained spikes larger than PRESENTATION_CUSHION_MS
//             mean the cushion is too small to absorb them.
//   late    — frames presented more than PRESENTATION_LATE_MS past their due
//             time (they arrived too late to pace; jitter passed through).
struct stream_stats final
{
    // arrival side (post_video_frame)
    std::chrono::steady_clock::time_point last_arrival_wall;
    int64_t last_arrival_pts {0};
    bool have_last_arrival {false};
    uint32_t arrivals {0};
    double pts_delta_sum {0.0};
    int64_t pts_delta_min {0};
    int64_t pts_delta_max {0};
    double jitter_sum {0.0};
    int64_t jitter_max {0};
    uint32_t nonmono {0}; // frames whose pts delta was <= 0 (duplicates/backwards)
    uint32_t overflow_drops {0};

    // presentation side (load_video_textures)
    uint32_t presents {0};
    uint32_t late_presents {0};
    double lateness_sum {0.0};
    int64_t lateness_max {0};
    uint32_t skips {0};
    uint32_t reanchors {0};
    uint32_t drain_slews {0};
    uint32_t retard_slews {0};
    size_t q_depth_max {0};

    std::chrono::steady_clock::time_point window_start;
    bool window_started {false};

    // When a window was last logged (not reset with the window).
    std::chrono::steady_clock::time_point last_logged;
    bool logged_once {false};

    // Anything in this window worth a log line on its own.
    bool troubled() const
    {
        return nonmono > 0 || overflow_drops > 0 || late_presents > 0 || skips > 0 ||
               reanchors > 0 || drain_slews > 0 || retard_slews > 0;
    }

    // Whether to log this window, at now: troubled, the first, or a heartbeat.
    bool should_log(const std::chrono::steady_clock::time_point& now) const
    {
        return troubled() || !logged_once || now - last_logged >= std::chrono::seconds(STATS_HEARTBEAT_SECONDS);
    }

    void reset(const std::chrono::steady_clock::time_point& now)
    {
        arrivals = 0;
        pts_delta_sum = 0.0;
        pts_delta_min = 0;
        pts_delta_max = 0;
        jitter_sum = 0.0;
        jitter_max = 0;
        nonmono = 0;
        overflow_drops = 0;
        presents = 0;
        late_presents = 0;
        lateness_sum = 0.0;
        lateness_max = 0;
        skips = 0;
        reanchors = 0;
        drain_slews = 0;
        retard_slews = 0;
        q_depth_max = 0;
        window_start = now;
    }
};

// What a pane has shown of its live stream, for the words over its picture
// (r_ui_utils::view_status).
struct stream_view final
{
    bool presented {false};  // a picture has shown since live (re)started
    bool restarting {false}; // a dead stream was restarted; cleared by the next picture
    std::chrono::steady_clock::time_point last_present;
    r_ui_utils::view_status status;
};

// Per-stream jitter buffer plus the clock anchor that maps frame pts onto the
// local steady clock. Frames are presented when their pts comes due against
// the anchor rather than on arrival, which smooths network/decode jitter.
struct stream_presentation final
{
    std::deque<frame> q;
    bool anchored {false};
    int64_t anchor_media_pts {0};
    std::chrono::steady_clock::time_point anchor_wall;
    // Learned latency target (ms of content to hold): raised by late presents,
    // decayed slowly when on time. Survives seeks (_reset_presentation) since
    // the stream's delivery jitter doesn't change with the playhead.
    double desired_buffer_ms {(double)PRESENTATION_CUSHION_MS};
    stream_stats stats;
};

class pipeline_state;

// What a tile should say about its stream when no picture is moving.
enum class stream_status
{
    none,        // no stream assigned, or frames flowing normally
    connecting,  // stream assigned, no frame has arrived yet
    offline      // the dead check saw timestamps stop; reconnect pending
};

class pipeline_host final
{
public:
    pipeline_host(configure_state& cfg, SDL_Renderer* renderer);
    pipeline_host(const pipeline_host&) = delete;
    pipeline_host(pipeline_host&&) = delete;
    pipeline_host& operator=(const pipeline_host&) = delete;
    pipeline_host& operator=(pipeline_host&&) = delete;
    ~pipeline_host();

    void start();
    void stop();

    void change_layout(int window, layout l);

    void update_stream(int window, stream_info si);

    void disconnect_stream(int window, const std::string& name);

    void post_video_frame(const std::string& name, std::shared_ptr<std::vector<uint8_t>> buffer, bool nv12, uint16_t w, uint16_t h, uint16_t original_w, uint16_t original_h, int64_t pts, uint32_t play);

    // The camera's newest recorded picture, shown when a pane opens until live
    // video arrives. Dropped if the pane already has a picture.
    void post_poster(const std::string& name, const r_vss::r_display_key_frame& kf);

    // What the pane says over its picture now ("Connecting to camera...");
    // empty when it's playing. Call once per drawn frame.
    std::string view_label(const std::string& name);

    // True when the renderer is accelerated and takes NV12 textures: decoders
    // then hand over NV12 and the GPU converts to RGB, instead of swscale
    // converting every frame to BGRA. Set once at construction.
    bool nv12_textures() const { return _nv12_textures; }

    void set_active_audio_stream(const std::string& name);
    void set_stream_volume(const std::string& name, float gain);
    void set_stream_denoise(const std::string& name, bool on);
    bool has_audio(const std::string& name) const;

    r_utils::r_nullable<std::shared_ptr<render_context>> lookup_render_context(const std::string& name, uint16_t w, uint16_t h);

    void control_bar_cb(const std::string& name, const std::chrono::system_clock::time_point& pos);
    void sync_control_bar_cb(const std::chrono::system_clock::time_point& pos);
    void sync_play_cb(const std::chrono::system_clock::time_point& range_end);
    void sync_live_cb();
    void sync_pause_cb();
    void control_bar_button_cb(const std::string& name, control_bar_button_type type);
    void control_bar_update_data_cb(const std::string& stream_name, control_bar_state& cbs);
    void control_bar_export_cb(const std::string& stream_name, const std::chrono::system_clock::time_point& start, const std::chrono::system_clock::time_point& end, control_bar_state& cbs);
    void control_bar_export_progress_cb(const std::string& stream_name, control_bar_state& cbs);

    // Called once per UI frame: picks the due frame (if any) for each stream
    // from its presentation queue and uploads it to that stream's texture.
    // True when it uploaded at least one frame, so the caller has something
    // new to draw. Call it before lookup_render_context: it lets go of the
    // pictures of the frame before.
    bool load_video_textures();

    bool playing(const std::string& stream_name) const;
    // The pane follows live video, or is about to: false while it plays a recording, is paused in one, or holds a still
    // from the timeline.
    bool follows_live(const std::string& stream_name) const;
    // When the picture on the pane is from. Null until what is playing now has shown its first one: what is there until
    // then is still the picture of what played before.
    r_utils::r_nullable<std::chrono::system_clock::time_point> picture_time(const std::string& stream_name) const;
    // When the recorded picture on the pane is from, whether it plays, is paused, is a still from the timeline, or is only
    // still there while live starts. Null for a live picture, and for an empty pane.
    r_utils::r_nullable<std::chrono::system_clock::time_point> old_picture_time(const std::string& stream_name) const;
    // Where in the recordings the pane is; null when it follows live, or was paused before it had a place in them.
    r_utils::r_nullable<std::chrono::system_clock::time_point> recording_time(const std::string& stream_name) const;

    // Badge state for a tile (see stream_status). Cheap; called per tile per frame.
    stream_status get_stream_status(const std::string& name) const;

    // The pixels most recently uploaded to this stream's texture (for snapshots).
    // UI thread only. False when the stream has shown no frame yet.
    bool get_last_frame(const std::string& name, std::shared_ptr<std::vector<uint8_t>>& buffer, bool& nv12, uint16_t& w, uint16_t& h, uint16_t& original_h) const;

    // Returns true if new frames have arrived since last call (and clears the flag)
    bool consume_new_frames_flag()
    {
        return _has_new_frames.exchange(false);
    }

private:
    void _entry_point();

    // Background timeline fetcher. The timeline queries (segments, motion,
    // analytics) are three sequential blocking HTTP round-trips; running them
    // inline in control_bar_update_data_cb — which is called from the render
    // loop — froze the whole window whenever revere was slow or, worse, exited
    // mid-request (the socket recv blocks until timeout). A dead revere thus
    // made vision (and especially the single-window overlay) totally
    // unresponsive. This one worker thread does the fetching off the UI thread;
    // control_bar_update_data_cb only ever posts a request and applies whatever
    // result is ready, so it never blocks.
    void _timeline_entry_point();

    struct timeline_request
    {
        std::string camera_id;
        std::chrono::system_clock::time_point start;
        std::chrono::system_clock::time_point end;
    };
    struct timeline_result
    {
        std::vector<segment> segments;
        r_utils::r_nullable<std::chrono::system_clock::time_point> first_ts;
        std::vector<motion_event> motion_events;
        std::vector<analytics_event> analytics_events;
        bool ready {false};
    };
    std::mutex _timeline_lok;
    std::condition_variable _timeline_cv;
    std::map<std::string, timeline_request> _timeline_pending; // coalesced: latest wanted per stream
    std::map<std::string, timeline_result> _timeline_results;  // latest completed per stream
    std::thread _timeline_th;
    bool _timeline_running {false};

    // Pause a playing pipe: tear the playback pipeline down, leave the last
    // presented frame on its texture and remember that frame's time as the
    // pipe's control bar position so the next play() resumes from it. Pause is
    // done this way rather than with an RTSP PAUSE because neither r_gst_source
    // nor the restream server handle a paused client (the server keeps fetching
    // into a drop-oldest queue, so a resume would jump). Caller must hold
    // _internals_lok.
    void _pause_pipe(const std::string& name, const std::shared_ptr<pipeline_state>& pipe);
    // Where Play goes on after a pause. The caller holds _internals_lok.
    std::chrono::system_clock::time_point _resume_pos(const std::string& name, const std::shared_ptr<pipeline_state>& pipe) const;
    // Starts live on a pane, whatever it was doing. The caller holds _internals_lok.
    void _start_live(const std::string& name, const std::shared_ptr<pipeline_state>& pipe);
    // picture_time(), with _internals_lok held.
    r_utils::r_nullable<std::chrono::system_clock::time_point> _picture_time(const std::string& name) const;

    // Gap skipping. A playback pipe plays one RTSP range and then just goes
    // quiet (r_gst_source surfaces no EOS). Once a second, on the worker
    // thread: find playback pipes that have gone quiet, look up the camera's
    // recorded segments at/after where they stopped (/contents, outside the
    // lock), and either restart them on the next segment, switch to live if
    // that segment is the live edge, or stop them if nothing follows. A paused
    // pipe isn't running and is never touched. Each tile advances on its own,
    // including in Sync mode.
    void _check_playback_advance();

    // Drop queued frames and force a re-anchor; call on seek/play/live
    // transitions so stale frames can't present. Caller must hold _internals_lok.
    void _reset_presentation(const std::string& name)
    {
        auto it = _presentations.find(name);
        if(it != _presentations.end())
        {
            it->second.q.clear();
            it->second.anchored = false;
        }
    }

    mutable std::mutex _internals_lok;

    configure_state& _cfg;
    SDL_Renderer* _renderer;
    bool _nv12_textures;
    std::map<std::string, stream_info> _stream_infos;
    std::map<std::string, std::shared_ptr<pipeline_state>> _pipes;

    std::map<std::string, std::shared_ptr<render_context>> _render_contexts;
    // What the panes draw in this UI frame. The drawing list only points to the textures, so they stay until it's drawn,
    // also when a pane loses its camera meanwhile. For the UI thread only: it is emptied without the lock.
    std::vector<std::shared_ptr<render_context>> _drawing;
    std::map<std::string, stream_presentation> _presentations;
    std::map<std::string, std::string> _name_remap; // pipeline's internal name → current layout name
    std::map<std::string, frame> _posters;          // recorded pictures waiting to be shown (post_poster)
    std::map<std::string, stream_view> _views;

    // Layout names whose pipeline the dead check tore down for a stall and
    // which haven't posted a frame since (drives the "Offline" tile badge).
    std::set<std::string> _stalled;
    // Playback panes the dead check paused, and where: each is taken out of _pipes and stopped off the lock (a dead
    // source can take seconds to stop), and lookup_render_context makes it again, paused there instead of live.
    std::map<std::string, std::chrono::system_clock::time_point> _resume_paused;

    // Playback tracking for relative timestamp calculation
    std::map<std::string, std::chrono::system_clock::time_point> _playback_start_positions;
    std::map<std::string, int64_t> _playback_start_pts;

    std::thread _th;
    bool _running;
    std::chrono::steady_clock::time_point _last_dead_check;

    // Stored so the dead-check loop can retry collect_stream_info() if the
    // local server wasn't ready when change_layout() was first called.
    int _retry_window{-1};
    layout _retry_layout{LAYOUT_ONE_BY_ONE};

    // Flag to signal main loop that new frames are available
    std::atomic<bool> _has_new_frames{false};

    // Flag to indicate camera list has been validated - don't connect until this is true
    bool _cameras_validated{false};

    std::string _active_audio_stream;

public:
    // Call after camera list validation to enable connections
    void set_cameras_validated()
    {
        std::lock_guard<std::mutex> g(_internals_lok);
        _cameras_validated = true;
    }

    // Check if cameras have been validated
    bool cameras_validated() const
    {
        std::lock_guard<std::mutex> g(_internals_lok);
        return _cameras_validated;
    }
};

}

#endif
