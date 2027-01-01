
#include "r_utils/r_exception.h"
#include <algorithm>
#include "r_utils/r_time_utils.h"
#include "r_utils/r_socket.h"
#include "r_utils/3rdparty/json/json.h"
#include "r_http/r_client_request.h"
#include "revere_api.h"
#include "r_http/r_client_response.h"
#include <SDL.h>
#include <cctype>
#include "pipeline_host.h"
#include "pipeline_state.h"
#include "utils.h"
#include "query.h"
#include "error_handling.h"

using namespace vision;
using namespace r_pipeline;
using namespace r_utils;
using namespace std;
using namespace std::chrono;
using json = nlohmann::json;

pipeline_host::pipeline_host(configure_state& cfg, SDL_Renderer* renderer) :
    _internals_lok(),
    _cfg(cfg),
    _renderer(renderer),
    _nv12_textures(false),
    _stream_infos(),
    _pipes(),
    _render_contexts(),
    _presentations(),
    _playback_start_positions(),
    _playback_start_pts(),
    _th(),
    _running(false),
    _last_dead_check(steady_clock::now())
{
    // The software renderer takes NV12 too, but converts it on the CPU itself,
    // so keep BGRA there (Linux).
    SDL_RendererInfo ri;
    if(renderer && SDL_GetRendererInfo(renderer, &ri) == 0 && (ri.flags & SDL_RENDERER_ACCELERATED))
    {
        for(Uint32 i = 0; i < ri.num_texture_formats; ++i)
        {
            if(ri.texture_formats[i] == SDL_PIXELFORMAT_NV12)
                _nv12_textures = true;
        }
    }
    R_LOG_INFO("video textures: %s", _nv12_textures ? "NV12" : "BGRA");
}

pipeline_host::~pipeline_host()
{
    stop();

    // DEADLOCK FIX: Extract pipes before destroying them to avoid deadlock
    // Same pattern as update_stream() and disconnect_stream()
    std::map<std::string, std::shared_ptr<pipeline_state>> old_pipes;
    {
        lock_guard<mutex> g(_internals_lok);
        old_pipes = std::move(_pipes);
        _pipes.clear();
    }  // Lock is released here

    // Destroy pipelines outside the critical section
    old_pipes.clear();
}

void pipeline_host::start()
{
    _th = thread(&pipeline_host::_entry_point, this);
    _timeline_running = true;
    _timeline_th = thread(&pipeline_host::_timeline_entry_point, this);
}

void pipeline_host::stop()
{
    if(_running)
    {
        _running = false;
        _th.join();
    }
    if(_timeline_running)
    {
        {
            lock_guard<mutex> g(_timeline_lok);
            _timeline_running = false;
        }
        _timeline_cv.notify_all();
        _timeline_th.join();
    }
}

void pipeline_host::change_layout(int window, layout l)
{
    // DEADLOCK FIX: Extract pipes before destroying them
    std::map<std::string, std::shared_ptr<pipeline_state>> old_pipes;
    {
        lock_guard<mutex> g(_internals_lok);

        auto sis = _cfg.collect_stream_info(window, l);

        // Build camera_id → (posting_name, pipeline) for all currently running pipes.
        // posting_name is _si.name inside the pipeline — what it passes to post_video_frame.
        std::map<std::string, std::pair<std::string, std::shared_ptr<pipeline_state>>> camera_to_pipe;
        for(auto& [map_name, si] : _stream_infos)
        {
            auto pipe_it = _pipes.find(map_name);
            if(pipe_it != end(_pipes))
                camera_to_pipe[si.camera_id] = {pipe_it->second->name(), pipe_it->second};
        }

        // Determine which pipelines can be reused by matching camera_id.
        _name_remap.clear();
        std::map<std::string, std::shared_ptr<pipeline_state>> new_pipes;
        std::map<std::string, std::shared_ptr<render_context>> new_rc;
        std::map<std::string, stream_presentation> new_pres;
        std::map<std::string, stream_view> new_views;
        std::map<std::string, std::chrono::system_clock::time_point> new_start_positions;
        std::map<std::string, int64_t> new_start_pts;
        std::set<std::string> reused_posting_names;

        for(auto& si : sis)
        {
            auto it = camera_to_pipe.find(si.camera_id);
            if(it != end(camera_to_pipe))
            {
                const auto& posting_name = it->second.first;
                reused_posting_names.insert(posting_name);
                new_pipes[si.name] = it->second.second;

                if(posting_name != si.name)
                    _name_remap[posting_name] = si.name;

                // Transfer render context and video frame under the new name.
                for(auto& [map_name, old_si] : _stream_infos)
                {
                    if(old_si.camera_id == si.camera_id)
                    {
                        auto rc_it = _render_contexts.find(map_name);
                        if(rc_it != end(_render_contexts))
                            new_rc[si.name] = rc_it->second;

                        auto pres_it = _presentations.find(map_name);
                        if(pres_it != end(_presentations))
                            new_pres[si.name] = std::move(pres_it->second);

                        auto view_it = _views.find(map_name);
                        if(view_it != end(_views))
                            new_views[si.name] = view_it->second;

                        // Without these, the pictures of a recording that goes on playing would get the time they
                        // arrive instead of the time they were recorded.
                        auto pos_it = _playback_start_positions.find(map_name);
                        if(pos_it != end(_playback_start_positions))
                            new_start_positions[si.name] = pos_it->second;

                        auto pts_it = _playback_start_pts.find(map_name);
                        if(pts_it != end(_playback_start_pts))
                            new_start_pts[si.name] = pts_it->second;
                        break;
                    }
                }
            }
        }

        // Pipelines not being reused go into old_pipes for teardown outside the lock.
        for(auto& [map_name, si] : _stream_infos)
        {
            auto pipe_it = _pipes.find(map_name);
            if(pipe_it != end(_pipes) && !reused_posting_names.count(pipe_it->second->name()))
                old_pipes[map_name] = pipe_it->second;
        }

        _stream_infos.clear();
        for(auto& si : sis)
            _stream_infos[si.name] = si;

        _stalled.clear();  // keyed by old layout names; tiles show Connecting until frames flow
        _resume_paused.clear();

        _pipes = std::move(new_pipes);
        _render_contexts = std::move(new_rc);
        _presentations = std::move(new_pres);
        _views = std::move(new_views);
        _playback_start_positions = std::move(new_start_positions);
        _playback_start_pts = std::move(new_start_pts);
        _posters.clear();

        _retry_window = window;
        _retry_layout = l;

        // The pane can want the camera's other stream: a grid may show the smaller one, a camera opened alone the main one.
        // Until that has a picture, the one that is there stays. A recording goes on: there's one for both streams.
        for(auto& [name, pipe] : _pipes)
        {
            auto si = _stream_infos.find(name);
            if(si == end(_stream_infos) || pipe->url() == si->second.rtsp_url)
                continue;
            pipe->set_url(si->second.rtsp_url);
            if(pipe->live())
                _start_live(name, pipe);
        }
    }  // Lock is released here

    // Destroy old pipelines outside the critical section
    old_pipes.clear();
}

void pipeline_host::update_stream(int window, stream_info si)
{
    // DEADLOCK FIX: Extract the old pipeline before destroying it
    // Problem: pipeline_state destructor calls thread.join() which waits for the
    // pipeline thread to exit. But the pipeline thread calls post_video_frame()
    // which tries to acquire _internals_lok. If we destroy the pipeline while
    // holding the lock, we get a deadlock:
    // - Main thread: holds lock, waits for pipeline thread to exit
    // - Pipeline thread: waits for lock to call post_video_frame()
    shared_ptr<pipeline_state> old_pipeline;
    {
        lock_guard<mutex> g(_internals_lok);

        // Extract the existing pipeline (if any) before erasing from map
        auto pipe_it = _pipes.find(si.name);
        if (pipe_it != _pipes.end()) {
            old_pipeline = pipe_it->second;  // Keep reference to prevent immediate destruction
            _pipes.erase(pipe_it);           // Remove from map but don't destroy yet
        }

        _render_contexts.erase(si.name);
        _presentations.erase(si.name);
        _playback_start_positions.erase(si.name);
        _playback_start_pts.erase(si.name);
        _posters.erase(si.name);
        _views.erase(si.name);
        _stream_infos[si.name] = si;
    }  // Lock is released here

    // Destroy the old pipeline outside the critical section
    // Now the pipeline thread can complete post_video_frame() calls and exit cleanly
    // before thread.join() is called in the pipeline_state destructor
    old_pipeline.reset();
}

void pipeline_host::disconnect_stream(int window, const string& name)
{
    // DEADLOCK FIX: Same pattern as update_stream() to avoid deadlock
    // when destroying pipeline threads that may be calling post_video_frame()
    shared_ptr<pipeline_state> old_pipeline;
    {
        lock_guard<mutex> g(_internals_lok);

        // Extract the pipeline before destroying it
        auto pipe_it = _pipes.find(name);
        if (pipe_it != _pipes.end()) {
            old_pipeline = pipe_it->second;  // Keep reference to prevent immediate destruction
            _pipes.erase(pipe_it);           // Remove from map but don't destroy yet
        }

        // Signal render context to stop and clean up
        auto rc_it = _render_contexts.find(name);
        if (rc_it != _render_contexts.end()) {
            rc_it->second->done = true;      // Signal rendering to stop
            _render_contexts.erase(rc_it);
        }

        _presentations.erase(name);
        _playback_start_positions.erase(name);
        _playback_start_pts.erase(name);
        _posters.erase(name);
        _views.erase(name);
        _stream_infos.erase(name);
        _stalled.erase(name);
        _resume_paused.erase(name);
    }  // Lock is released here

    // Destroy the old pipeline outside the critical section
    // Prevents deadlock between main thread and pipeline worker thread
    old_pipeline.reset();
}

void pipeline_host::set_active_audio_stream(const string& name)
{
    lock_guard<mutex> g(_internals_lok);
    _active_audio_stream = name;
    for(auto& p : _pipes)
        p.second->set_audio_active(p.first == name);
}

void pipeline_host::set_stream_volume(const string& name, float gain)
{
    lock_guard<mutex> g(_internals_lok);
    auto it = _pipes.find(name);
    if(it != end(_pipes))
        it->second->set_volume_gain(gain);
}

void pipeline_host::set_stream_denoise(const string& name, bool on)
{
    lock_guard<mutex> g(_internals_lok);
    auto it = _pipes.find(name);
    if(it != end(_pipes))
        it->second->set_denoise(on);
}

bool pipeline_host::has_audio(const string& name) const
{
    lock_guard<mutex> g(_internals_lok);
    auto it = _pipes.find(name);
    return it != end(_pipes) && it->second->has_audio();
}

void pipeline_host::post_video_frame(const string& name, shared_ptr<vector<uint8_t>> buffer, bool nv12, uint16_t w, uint16_t h, uint16_t original_w, uint16_t original_h, int64_t pts, uint32_t play)
{
    lock_guard<mutex> g(_internals_lok);

    // Input validation
    if (name.empty())
    {
        R_LOG_ERROR("Empty stream name in post_video_frame");
        return;
    }
    
    if (!buffer)
    {
        R_LOG_ERROR("NULL buffer in post_video_frame for stream %s", name.c_str());
        return;
    }
    
    // Validate frame dimensions
    if (!state_validate::is_valid_frame_dimensions(w, h))
    {
        R_LOG_ERROR("Invalid frame dimensions in post_video_frame for stream %s: %dx%d", name.c_str(), w, h);
        return;
    }
    
    if (!state_validate::is_valid_frame_dimensions(original_w, original_h))
    {
        R_LOG_ERROR("Invalid original frame dimensions in post_video_frame for stream %s: %dx%d", name.c_str(), original_w, original_h);
        return;
    }
    
    // Validate buffer size: BGRA is 4 bytes per pixel; NV12 is a full size Y
    // plane plus a half height UV plane, on even dimensions.
    bool size_ok = nv12 ?
        ((w % 2) == 0 && (h % 2) == 0 && buffer->size() == (size_t)w * h * 3 / 2) :
        state_validate::is_valid_buffer_size(buffer->size(), w, h, 4);
    if (!size_ok)
    {
        R_LOG_ERROR("Invalid buffer size in post_video_frame for stream %s: %zu bytes for %dx%d", name.c_str(), buffer->size(), w, h);
        return;
    }

    // Translate the pipeline's internal name to the current layout name if it was reused.
    auto remap_it = _name_remap.find(name);
    const string& effective_name = (remap_it != end(_name_remap)) ? remap_it->second : name;

    // From a play that has ended since: the decoder can have waited for the lock while a click stopped the recording and
    // started live. Shown now, this picture would pass for the first live one.
    auto pipe_it = _pipes.find(effective_name);
    if(pipe_it == end(_pipes) || pipe_it->second->play_generation() != play)
        return;

    // A frame means the stream is back (or up for the first time): drop the Offline badge.
    _stalled.erase(effective_name);

    // Debug: Log frame reception with pixel sample
    static int frame_log_count = 0;
    if (frame_log_count++ < 5)
    {
        const uint8_t* data = buffer->data();
        R_LOG_INFO("post_video_frame: stream=%s, size=%dx%d, buffer_size=%zu, first_pixels: B=%d G=%d R=%d A=%d",
            name.c_str(), w, h, buffer->size(), data[0], data[1], data[2], data[3]);
    }

    // Calculate playback-relative timestamp if we're in playback mode
    int64_t display_pts = pts;
    auto playback_start_pos_it = _playback_start_positions.find(effective_name);

    if (playback_start_pos_it != _playback_start_positions.end())
    {
        auto playback_start_pts_it = _playback_start_pts.find(effective_name);
        if (playback_start_pts_it != _playback_start_pts.end())
        {
            // We're in playback mode - calculate relative timestamp
            if (playback_start_pts_it->second == 0)
            {
                // First frame of playback - record the starting PTS
                _playback_start_pts[effective_name] = pts;
                display_pts = std::chrono::duration_cast<std::chrono::milliseconds>(
                    playback_start_pos_it->second.time_since_epoch()).count();
            }
            else
            {
                // Subsequent frames - add elapsed time to playback start position
                int64_t elapsed_ms = pts - playback_start_pts_it->second; // PTS is already in milliseconds
                display_pts = std::chrono::duration_cast<std::chrono::milliseconds>(
                    playback_start_pos_it->second.time_since_epoch()).count() + elapsed_ms;
            }
        }
    }

    frame f;
    f.buffer = buffer;
    f.nv12 = nv12;
    f.w = w;
    f.h = h;
    f.original_w = original_w;
    f.original_h = original_h;
    f.pts = display_pts;
    f.play = play;
    f.recorded = !pipe_it->second->live();

    // Signal that new frames are available
    _has_new_frames.store(true);

    auto& pres = _presentations[effective_name];

    // Arrival-side smoothness stats: pts_d measures the camera's timestamp
    // cadence; arr_jit measures how far delivery (network + encoder) deviates
    // from that cadence. Deltas outside (0, 5000) ms are discontinuities
    // (stills, seeks) and are excluded.
    {
        auto arrival_now = steady_clock::now();
        auto& st = pres.stats;
        if(!st.window_started)
        {
            st.window_started = true;
            st.window_start = arrival_now;
        }
        f.arrival = arrival_now;
        if(st.have_last_arrival)
        {
            int64_t pts_d = display_pts - st.last_arrival_pts;
            if(pts_d <= 0 && pts_d > -5000)
                st.nonmono++;
            if(pts_d > 0 && pts_d < 5000)
            {
                int64_t arr_d = duration_cast<milliseconds>(arrival_now - st.last_arrival_wall).count();
                int64_t jit = arr_d - pts_d;
                if(jit < 0)
                    jit = -jit;

                if(st.arrivals == 0 || pts_d < st.pts_delta_min)
                    st.pts_delta_min = pts_d;
                if(pts_d > st.pts_delta_max)
                    st.pts_delta_max = pts_d;
                st.pts_delta_sum += (double)pts_d;

                st.jitter_sum += (double)jit;
                if(jit > st.jitter_max)
                    st.jitter_max = jit;

                st.arrivals++;
            }
        }
        st.have_last_arrival = true;
        st.last_arrival_wall = arrival_now;
        st.last_arrival_pts = display_pts;
    }

    // No SDL_PushEvent to wake the main loop: SDL 2's wakeup path races the
    // main thread when called from here (SDL_SendWakeupEvent re-reads
    // wakeup_window after checking it, while SDL_WaitEventTimeout clears it
    // without the lock on timeout), and Cocoa_SendWakeupEvent then crashes on
    // a NULL window. The main loops don't need it: the View window waits at
    // most 4 ms, the main window doesn't wait, and _has_new_frames is atomic.

    // Bounded jitter buffer: drop the oldest frame if arrival outruns
    // presentation. Note: rc->pts is set at presentation time (in
    // load_video_textures) so it always matches the displayed frame.
    if(pres.q.size() >= PRESENTATION_MAX_QUEUE)
    {
        pres.q.pop_front();
        pres.stats.overflow_drops++;
    }
    pres.q.push_back(std::move(f));
}

r_nullable<shared_ptr<render_context>> pipeline_host::lookup_render_context(const std::string& name, uint16_t w, uint16_t h)
{
    shared_ptr<render_context> retired; // destroyed after the lock is released
    lock_guard<mutex> pipes_lock(_internals_lok);

    // Input validation
    if (name.empty())
    {
        R_LOG_ERROR("Empty stream name in lookup_render_context");
        return r_nullable<shared_ptr<render_context>>();
    }

    // Validate frame dimensions
    if (!state_validate::is_valid_frame_dimensions(w, h))
    {
        R_LOG_ERROR("Invalid frame dimensions in lookup_render_context for stream %s: %dx%d", name.c_str(), w, h);
        return r_nullable<shared_ptr<render_context>>();
    }

    // Don't try to connect until cameras have been validated against revere's camera list
    if (!_cameras_validated)
    {
        return r_nullable<shared_ptr<render_context>>();
    }

    r_nullable<shared_ptr<render_context>> rc;

    // First lookup in _stream_infos to see if this name should have a running pipeline...
    auto found_si = _stream_infos.find(name);
    if(found_si != end(_stream_infos))
    {
        // We should have a pipeline for this name, if we don't then create a pipeline state and start
        // it. If we DO have a pipeline_state but it's w X h don't match this w X h then call resize on it
        // with the new w X h.
        auto found_ps = _pipes.find(name);
        if(found_ps == end(_pipes))
        {
            try
            {
                auto ps = make_shared<pipeline_state>(found_si->second, this, w, h, _cfg);
                // A playback pane the dead check paused comes back paused where its picture stopped; any other, live.
                auto paused = _resume_paused.find(name);
                if(paused != end(_resume_paused))
                {
                    ps->set_last_control_bar_pos(paused->second);
                    _resume_paused.erase(paused);
                }
                else ps->play_live();
                ps->set_audio_active(!_active_audio_stream.empty() && name == _active_audio_stream);
                _pipes.insert(make_pair(name, ps));
                _views[name].presented = false;

                // A pane with nothing to show yet: its newest recorded picture
                // until live arrives. A restarted pane keeps its last picture.
                if(_render_contexts.find(name) == end(_render_contexts))
                    ps->request_poster();
            }
            catch(const std::exception& e)
            {
                R_LOG_ERROR("Failed to create pipeline for stream %s: %s", name.c_str(), e.what());
                return r_nullable<shared_ptr<render_context>>();
            }
        }
        else
        {
            if(found_ps->second->width() != w || found_ps->second->height() != h)
            {
                // Validate the new dimensions before resizing
                if (!state_validate::is_valid_frame_dimensions(w, h))
                {
                    R_LOG_ERROR("Invalid resize dimensions for stream %s: %dx%d", name.c_str(), w, h);
                    return r_nullable<shared_ptr<render_context>>();
                }

                try
                {
                    found_ps->second->resize(w, h);
                }
                catch(const std::exception& e)
                {
                    R_LOG_ERROR("Failed to resize pipeline for stream %s: %s", name.c_str(), e.what());
                    return r_nullable<shared_ptr<render_context>>();
                }
            }
        }
    }

    // Finally, once a buffer makes it to the end of the a pipeline we will create a render_context for it
    // If we have then get the texture id and return it.
    auto found_rc = _render_contexts.find(name);

    // Live was started from a recording and doesn't come: the recording's picture bridges the usual second or so, but
    // doesn't stay for longer. The pane is empty then, but for what view_label() says. (A poster stays: it's the
    // camera's newest picture.)
    auto live_ps = _pipes.find(name);
    if(found_rc != end(_render_contexts) && found_rc->second->recorded && found_rc->second->play != 0 &&
       live_ps != end(_pipes) && live_ps->second->live() && live_ps->second->since_play() >= r_ui_utils::VIEW_STALL_AFTER)
    {
        retired = found_rc->second;
        _render_contexts.erase(found_rc);
        found_rc = end(_render_contexts);
    }

    // After a change of size this is the picture as it was, in its own proportions, until the next one comes.
    if(found_rc != end(_render_contexts))
    {
        rc.set_value(found_rc->second);
        _drawing.push_back(found_rc->second);
    }
    return rc;
}

void pipeline_host::post_poster(const string& name, const r_vss::r_display_key_frame& kf)
{
    lock_guard<mutex> g(_internals_lok);

    auto remap_it = _name_remap.find(name);
    const string& effective_name = (remap_it != end(_name_remap)) ? remap_it->second : name;

    // Live (or anything else) got there first.
    auto view_it = _views.find(effective_name);
    if(_render_contexts.count(effective_name) > 0 || (view_it != end(_views) && view_it->second.presented))
        return;

    if(!kf.pixels || !state_validate::is_valid_frame_dimensions(kf.w, kf.h) ||
       !state_validate::is_valid_frame_dimensions(kf.source_w, kf.source_h))
        return;
    size_t want = kf.nv12 ? (size_t)kf.w * kf.h * 3 / 2 : (size_t)kf.w * kf.h * 4;
    if(kf.pixels->size() != want)
        return;

    frame f;
    f.buffer = kf.pixels;
    f.nv12 = kf.nv12;
    f.w = kf.w;
    f.h = kf.h;
    f.original_w = kf.source_w;
    f.original_h = kf.source_h;
    f.pts = kf.ts;
    f.recorded = true;
    f.arrival = steady_clock::now();
    _posters[effective_name] = f;
    _has_new_frames.store(true);
}

string pipeline_host::view_label(const string& name)
{
    lock_guard<mutex> g(_internals_lok);

    if(_stream_infos.find(name) == end(_stream_infos))
        return string();

    auto& view = _views[name];
    r_ui_utils::view_signals s;
    auto pipe_it = _pipes.find(name);
    if(pipe_it != end(_pipes))
    {
        s.live = pipe_it->second->live();
        s.got_sample = pipe_it->second->got_live_sample();
    }
    // No pipeline: about to start live, or restarting a dead one.
    s.restarting = view.restarting;
    s.presented = view.presented;
    s.last_present = view.last_present;
    auto before = view.status.shown();
    auto shown = view.status.update(s, steady_clock::now());
    if(shown != before && shown == r_ui_utils::view_stage::none)
        R_LOG_INFO("vision: %s is playing", name.c_str());
    else if(shown != before)
        R_LOG_INFO("vision: %s says \"%s\"", name.c_str(), r_ui_utils::view_stage_text(shown));
    return r_ui_utils::view_stage_text(shown);
}

bool pipeline_host::load_video_textures()
{
    _drawing.clear(); // the frame before is drawn

    // Phase 1 (locked): for each stream, decide which queued frame (if any) is
    // due for presentation and snapshot the render context pointer. All texture
    // work happens after the lock is released so decode threads posting frames
    // aren't stalled behind pixel uploads.
    struct upload_item
    {
        std::string name;
        frame f;
        std::shared_ptr<render_context> rc; // null → needs a new render context
    };
    std::vector<upload_item> uploads;
    std::vector<std::shared_ptr<render_context>> retired;
    std::vector<std::string> stats_lines; // built under the lock, logged after

    auto now = steady_clock::now();

    {
        lock_guard<mutex> g(_internals_lok);

        for(auto& [name, pres] : _presentations)
        {
            // Emit and reset the smoothness stats window, even for streams
            // with nothing currently queued.
            auto& st = pres.stats;
            if(st.window_started && now - st.window_start >= seconds(STATS_WINDOW_SECONDS))
            {
                if((st.arrivals > 0 || st.presents > 0) && st.should_log(now))
                {
                    st.last_logged = now;
                    st.logged_once = true;
                    auto elapsed_s = duration_cast<seconds>(now - st.window_start).count();
                    stats_lines.push_back(r_string_utils::format(
                        "vision_stats[%s] %llds: arr=%u nmono=%u pts_d(ms) avg=%.1f min=%lld max=%lld | arr_jit(ms) avg=%.1f max=%lld | pres=%u late=%u lat(ms) avg=%.1f max=%lld | skip=%u drop=%u reanch=%u slew=%u rslew=%u qmax=%zu dbuf=%.0f",
                        name.c_str(),
                        (long long)elapsed_s,
                        st.arrivals,
                        st.nonmono,
                        st.pts_delta_sum / (double)((st.arrivals > 0) ? st.arrivals : 1),
                        (long long)st.pts_delta_min,
                        (long long)st.pts_delta_max,
                        st.jitter_sum / (double)((st.arrivals > 0) ? st.arrivals : 1),
                        (long long)st.jitter_max,
                        st.presents,
                        st.late_presents,
                        st.lateness_sum / (double)((st.presents > 0) ? st.presents : 1),
                        (long long)st.lateness_max,
                        st.skips,
                        st.overflow_drops,
                        st.reanchors,
                        st.drain_slews,
                        st.retard_slews,
                        st.q_depth_max,
                        pres.desired_buffer_ms));
                }
                st.reset(now);
            }

            if(pres.q.empty())
                continue;

            if(pres.q.size() > st.q_depth_max)
                st.q_depth_max = pres.q.size();

            int64_t target = 0;
            if(pres.anchored)
                target = pres.anchor_media_pts + duration_cast<milliseconds>(now - pres.anchor_wall).count();

            // First frame, seek, live↔playback switch, or still: re-anchor the
            // presentation clock. The front frame presents immediately and later
            // frames get the learned buffer target as cushion so arrival jitter
            // doesn't make them late.
            int64_t front_gap = pres.q.front().pts - target;
            if(!pres.anchored || front_gap > PRESENTATION_DISCONTINUITY_MS || front_gap < -PRESENTATION_DISCONTINUITY_MS)
            {
                if(pres.anchored)
                    st.reanchors++;
                pres.anchored = true;
                pres.anchor_media_pts = pres.q.front().pts;
                pres.anchor_wall = now + milliseconds((int64_t)pres.desired_buffer_ms);
                target = pres.q.front().pts;
            }

            // Present the newest due frame; older due frames are skipped.
            int due_idx = -1;
            for(size_t i = 0; i < pres.q.size(); ++i)
            {
                if(pres.q[i].pts <= target)
                    due_idx = (int)i;
                else
                    break;
            }

            if(due_idx < 0)
            {
                // Nothing due yet. If the queue has filled anyway, arrival is
                // outpacing our clock — pull the anchor back so we drain.
                if(pres.q.size() >= PRESENTATION_MAX_QUEUE)
                {
                    pres.anchor_wall -= milliseconds(5);
                    st.drain_slews++;
                }
                continue;
            }

            upload_item u;
            u.name = name;
            u.f = pres.q[due_idx];
            pres.q.erase(pres.q.begin(), pres.q.begin() + due_idx + 1);

            st.presents++;
            st.skips += (uint32_t)due_idx;
            int64_t lateness = target - u.f.pts;
            st.lateness_sum += (double)lateness;
            if(lateness > st.lateness_max)
                st.lateness_max = lateness;
            if(lateness > PRESENTATION_LATE_MS)
            {
                st.late_presents++;

                // Grow the buffer target only when the frame truly ARRIVED after
                // its due time — genuine under-buffering that more latency can
                // fix. Pathological timestamps (near-duplicate pts pairs,
                // reordering) also produce "late" presents, but no amount of
                // buffer fixes those, and growing on them ratcheted the target
                // to its cap. (An earlier version also drained on queue depth
                // >= 3, which contradicted any raised cushion — the two slews
                // fought in a limit cycle, skipping frames at every trough.)
                auto due_wall = pres.anchor_wall + milliseconds(u.f.pts - pres.anchor_media_pts);
                if(u.f.arrival > due_wall)
                {
                    auto bump = std::min(lateness, PRESENTATION_RETARD_STEP_MS);
                    pres.anchor_wall += milliseconds(bump);
                    pres.desired_buffer_ms = std::min(pres.desired_buffer_ms + (double)bump, PRESENTATION_MAX_DESIRED_BUFFER_MS);
                    st.retard_slews++;
                }
            }
            else
            {
                // On-time present: slowly reclaim latency in case the target
                // overshot or delivery has improved.
                pres.desired_buffer_ms = std::max((double)PRESENTATION_CUSHION_MS, pres.desired_buffer_ms - PRESENTATION_DESIRED_DECAY_MS);
            }

            // Proportional drain, only of buffer above the learned target
            // (also absorbs clock drift between the stream and the local clock).
            if(!pres.q.empty())
            {
                double buffered_ms = (double)(pres.q.back().pts - target);
                double excess = buffered_ms - pres.desired_buffer_ms;
                if(excess > 0.0)
                {
                    auto drain_us = (int64_t)(std::min(excess * PRESENTATION_DRAIN_GAIN, PRESENTATION_DRAIN_MAX_MS) * 1000.0);
                    pres.anchor_wall -= microseconds(drain_us);
                    st.drain_slews++;
                }
            }

            auto found_rc = _render_contexts.find(name);
            if(found_rc != end(_render_contexts))
                u.rc = found_rc->second;

            auto& view = _views[name];
            view.presented = true;
            view.restarting = false;
            view.last_present = now;

            uploads.push_back(std::move(u));
        }

        // A recorded picture for a pane that has none yet. Once the pane has a
        // picture (live, or a still from the timeline) it's no longer wanted.
        for(auto& poster : _posters)
        {
            const auto& name = poster.first;
            bool has_picture = _render_contexts.count(name) > 0 ||
                std::any_of(uploads.begin(), uploads.end(), [&](const upload_item& u){ return u.name == name; });
            if(!has_picture)
            {
                R_LOG_INFO("vision: %s shows its newest recorded picture (%lld ms old) until live arrives",
                           name.c_str(), (long long)(duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count() - poster.second.pts));
                upload_item u;
                u.name = name;
                u.f = poster.second;
                uploads.push_back(std::move(u));
            }
        }
        _posters.clear();

        for(auto iter = begin(_render_contexts); iter != end(_render_contexts);)
        {
            if(iter->second->done)
            {
                retired.push_back(iter->second);
                iter = _render_contexts.erase(iter);
            }
            else ++iter;
        }
    }

    for(const auto& line : stats_lines)
        R_LOG_INFO("%s", line.c_str());

    // Phase 2 (unlocked): create/update textures. Only this (UI) thread ever
    // touches texture objects, so no lock is needed for the pixel uploads.
    std::vector<std::pair<std::string, std::shared_ptr<render_context>>> new_rcs;
    for(auto& u : uploads)
    {
        if(!u.rc || u.rc->w != u.f.w || u.rc->h != u.f.h || u.rc->nv12 != u.f.nv12)
        {
            static int create_log_count = 0;
            if (create_log_count++ < 5)
            {
                R_LOG_INFO("Creating render context for stream: %s (%dx%d)",
                    u.name.c_str(), u.f.w, u.f.h);
            }

            // Create streaming texture for video (optimized for frequent updates)
            auto rc = std::make_shared<render_context>();
            if(u.f.nv12)
            {
                // The colour matrix comes from the camera's resolution, not the
                // texture's: frames are scaled to the window, so SDL's AUTOMATIC
                // mode (which goes by texture height) would treat a small window
                // of an HD camera as SD. HD cameras use BT.709, SD ones BT.601.
                // Metal and OpenGL read the mode when the texture is made, so this
                // holds per stream there; Direct3D reads it at draw time, so with
                // SD and HD cameras both on screen the last one made wins.
                SDL_SetYUVConversionMode(u.f.original_h > 576 ? SDL_YUV_CONVERSION_BT709 : SDL_YUV_CONVERSION_BT601);
                rc->tex = r_ui_utils::texture::create_streaming_nv12(_renderer, u.f.w, u.f.h);
            }
            else
            {
                rc->tex = r_ui_utils::texture::create_streaming(
                    _renderer,
                    u.f.w,
                    u.f.h,
                    false  // RGB, not RGBA
                );
            }
            if (rc->tex)
            {
                if(u.f.nv12)
                    rc->tex->update_nv12(u.f.buffer->data(), u.f.w, u.f.h);
                else
                    rc->tex->update_rgb(u.f.buffer->data(), u.f.w, u.f.h);
            }
            else
                R_LOG_ERROR("Failed to create streaming texture for stream: %s", u.name.c_str());

            rc->w = u.f.w;
            rc->h = u.f.h;
            rc->nv12 = u.f.nv12;
            rc->pts = u.f.pts;
            rc->play = u.f.play;
            rc->recorded = u.f.recorded;
            rc->last_frame = u.f.buffer;
            rc->last_frame_nv12 = u.f.nv12;
            rc->last_frame_w = u.f.w;
            rc->last_frame_h = u.f.h;
            rc->last_frame_original_h = u.f.original_h;
            new_rcs.emplace_back(u.name, rc);
        }
        else if(u.rc->tex)
        {
            if(u.f.nv12)
                u.rc->tex->update_nv12(u.f.buffer->data(), u.f.w, u.f.h);
            else
                u.rc->tex->update_rgb(u.f.buffer->data(), u.f.w, u.f.h);
            u.rc->pts = u.f.pts;
            u.rc->play = u.f.play;
            u.rc->recorded = u.f.recorded;
            u.rc->last_frame = u.f.buffer;
            u.rc->last_frame_nv12 = u.f.nv12;
            u.rc->last_frame_w = u.f.w;
            u.rc->last_frame_h = u.f.h;
            u.rc->last_frame_original_h = u.f.original_h;
        }
    }

    // Phase 3 (locked): publish any new render contexts.
    if(!new_rcs.empty())
    {
        lock_guard<mutex> g(_internals_lok);
        for(auto& p : new_rcs)
            _render_contexts[p.first] = p.second;
    }

    // retired render contexts (and their textures) destroy here, outside the lock
    return !uploads.empty();
}

void pipeline_host::control_bar_cb(const string& name, const std::chrono::system_clock::time_point& pos)
{
    lock_guard<mutex> pipes_lock(_internals_lok);
    auto found = _pipes.find(name);
    if(found != end(_pipes))
    {
        auto pipe = found->second;

        if(pipe->running())
            pipe->stop();

        // Clear playback tracking when user drags slider
        _playback_start_positions.erase(name);
        _playback_start_pts.erase(name);
        _reset_presentation(name);

        pipe->control_bar(pos);
    }
}

void pipeline_host::sync_control_bar_cb(const std::chrono::system_clock::time_point& pos)
{
    lock_guard<mutex> pipes_lock(_internals_lok);
    for(auto& [name, pipe] : _pipes)
    {
        if(pipe->running())
            pipe->stop();
        _playback_start_positions.erase(name);
        _playback_start_pts.erase(name);
        _reset_presentation(name);
        pipe->control_bar(pos);
    }
}

void pipeline_host::sync_play_cb(const std::chrono::system_clock::time_point& range_end)
{
    lock_guard<mutex> pipes_lock(_internals_lok);
    for(auto& [name, pipe] : _pipes)
    {
        if(!pipe->running())
        {
            pipe->update_range(pipe->get_last_control_bar_pos(), range_end);
            _playback_start_positions[name] = pipe->get_last_control_bar_pos();
            _playback_start_pts[name] = 0;
            _reset_presentation(name);
            pipe->set_auto_advance_streak(0);
            pipe->play();
        }
    }
}

void pipeline_host::sync_live_cb()
{
    lock_guard<mutex> pipes_lock(_internals_lok);
    for(auto& [name, pipe] : _pipes)
        _start_live(name, pipe);
}

void pipeline_host::_start_live(const std::string& name, const std::shared_ptr<pipeline_state>& pipe)
{
    if(pipe->running())
        pipe->stop();
    _playback_start_positions.erase(name);
    _playback_start_pts.erase(name);
    _reset_presentation(name);
    _views[name].presented = false;
    pipe->play_live();
}

void pipeline_host::sync_pause_cb()
{
    lock_guard<mutex> pipes_lock(_internals_lok);
    for(auto& [name, pipe] : _pipes)
        _pause_pipe(name, pipe);
}

system_clock::time_point pipeline_host::_resume_pos(const std::string& name, const std::shared_ptr<pipeline_state>& pipe) const
{
    // The frame on screen is the one to hold: its display pts is already an
    // absolute time (ms since epoch; see post_video_frame), so resuming from
    // it continues exactly where the picture stopped. If this play hasn't
    // presented anything yet, resume from where it started: what's on screen
    // then can be a still from an earlier place.
    auto rc_it = _render_contexts.find(name);
    if(rc_it != end(_render_contexts) && rc_it->second->pts > 0 &&
       (rc_it->second->play == pipe->play_generation() || !pipe->is_playback()))
        return system_clock::time_point(milliseconds(rc_it->second->pts));
    return pipe->get_last_control_bar_pos();
}

void pipeline_host::_pause_pipe(const std::string& name, const std::shared_ptr<pipeline_state>& pipe)
{
    if(!pipe->running())
        return;

    auto resume_pos = _resume_pos(name, pipe);

    pipe->stop();

    _playback_start_positions.erase(name);
    _playback_start_pts.erase(name);
    // Frames still queued must not present past the held one.
    _reset_presentation(name);

    pipe->set_last_control_bar_pos(resume_pos);
}

void pipeline_host::control_bar_button_cb(const string& name, control_bar_button_type type)
{
    lock_guard<mutex> pipes_lock(_internals_lok);
    auto found = _pipes.find(name);
    if(found != end(_pipes))
    {
        auto pipe = found->second;

        if(type == CONTROL_BAR_BUTTON_LIVE)
        {
            // A stream that is live already goes on; a recording that is playing ends.
            if(!pipe->running() || !pipe->live())
                _start_live(name, pipe);
        }
        else if(type == CONTROL_BAR_BUTTON_PLAY)
        {
            if(!pipe->running())
            {
                // Record the playback start position and reset PTS tracking
                _playback_start_positions[name] = pipe->get_last_control_bar_pos();
                _playback_start_pts[name] = 0; // Will be set when first frame arrives
                _reset_presentation(name);
                pipe->set_auto_advance_streak(0);
                pipe->play();
            }
        }
        else if(type == CONTROL_BAR_BUTTON_PAUSE)
        {
            _pause_pipe(name, pipe);
        }
    }
}

void pipeline_host::control_bar_update_data_cb(const std::string& stream_name, control_bar_state& cbs)
{
    // Runs on the render/UI thread and MUST NOT block. Resolve the stream and
    // push the new range into the pipe under the lock, then hand the timeline
    // queries to the background fetcher (_timeline_entry_point) and apply
    // whatever result is already available. The three HTTP round-trips used to
    // run inline here; a slow or exited revere then blocked the render loop for
    // up to their full timeout, freezing the window (fatally so for the
    // single-window overlay).
    auto range = cbs.get_range();
    std::string camera_id;
    {
        lock_guard<mutex> pipes_lock(_internals_lok);
        auto found_pipe = _pipes.find(stream_name);
        auto found_si = _stream_infos.find(stream_name);
        if(found_si == end(_stream_infos) || found_pipe == end(_pipes))
        {
            R_LOG_ERROR("Stream info or pipe not found for %s", stream_name.c_str());
            return;
        }
        found_pipe->second->update_range(range.first, range.second);
        camera_id = found_si->second.camera_id;
    }

    // Apply any completed fetch into cbs (cbs is owned by this UI thread), and
    // (re)post the latest wanted range for the worker to fetch. Both are quick,
    // in-memory operations under _timeline_lok — never any network here.
    {
        lock_guard<mutex> g(_timeline_lok);

        auto rit = _timeline_results.find(stream_name);
        if(rit != end(_timeline_results) && rit->second.ready)
        {
            cbs.set_contents(rit->second.segments);
            if(!rit->second.first_ts.is_null())
                cbs.scrollback_limit.set_value(rit->second.first_ts.value());
            cbs.set_motion_events(rit->second.motion_events);
            cbs.set_analytics_events(rit->second.analytics_events);
            rit->second.ready = false;
        }

        // Coalesced request: only the latest range per stream is kept, so a
        // slow fetch can't cause a backlog.
        _timeline_pending[stream_name] = timeline_request{camera_id, range.first, range.second};
    }
    _timeline_cv.notify_one();
}

void pipeline_host::_timeline_entry_point()
{
    for(;;)
    {
        std::string stream_name;
        timeline_request req;
        {
            unique_lock<mutex> g(_timeline_lok);
            _timeline_cv.wait(g, [&]{ return !_timeline_running || !_timeline_pending.empty(); });
            if(!_timeline_running)
                return;

            // Take one pending request (any stream).
            auto it = begin(_timeline_pending);
            stream_name = it->first;
            req = it->second;
            _timeline_pending.erase(it);
        }

        // The blocking part — off the UI thread. A failure (revere down) just
        // leaves the last-known result in place; the timeline keeps showing
        // whatever it last had instead of freezing.
        try
        {
            auto cr = query_segments(_cfg, req.camera_id, req.start, req.end);
            auto motion_events = query_motion_events(_cfg, req.camera_id, req.start, req.end);
            auto analytics_events = query_analytics(_cfg, req.camera_id, req.start, req.end);

            lock_guard<mutex> g(_timeline_lok);
            auto& res = _timeline_results[stream_name];
            res.segments = std::move(cr.segments);
            res.first_ts = cr.first_ts;
            res.motion_events = std::move(motion_events);
            res.analytics_events = std::move(analytics_events);
            res.ready = true;
        }
        catch(const std::exception& e)
        {
            R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
        }
    }
}

void pipeline_host::control_bar_export_cb(const std::string& stream_name, const std::chrono::system_clock::time_point& start, const std::chrono::system_clock::time_point& end, control_bar_state& cbs)
{
    lock_guard<mutex> pipes_lock(_internals_lok);

    auto found_si = _stream_infos.find(stream_name);
    if(found_si != std::end(_stream_infos))
    {
        auto maybe_revere_ipv4 = _cfg.get_revere_ipv4();
        if(maybe_revere_ipv4.is_null())
        {
            cbs.exp_state = EXPORT_STATE_FINISHED_ERROR;
            R_LOG_ERROR("Export request failed: Revere IPv4 address not set.");
            return;
        }
        auto revere_ip = maybe_revere_ipv4.value();

        // Name exports like the web UI does: <camera>_<start>_<end>.mov, where the
        // timestamps are filesystem-safe ISO 8601 (':' is illegal on Windows and
        // rejected by the server's file_name check). The restream URL path is the
        // camera's friendly name with spaces already replaced by '_'.
        auto camera_name = recorded_stream_url(found_si->second.rtsp_url);
        auto slash = camera_name.rfind('/');
        if(slash != string::npos)
            camera_name = camera_name.substr(slash + 1);
        for(auto& c : camera_name)
            if(!isalnum((unsigned char)c) && c != '_' && c != '-')
                c = '_';
        if(camera_name.empty())
            camera_name = "camera";

        auto fmt_for_file = [](const system_clock::time_point& tp){
            auto s = r_time_utils::tp_to_iso_8601(tp, true);
            if(!s.empty() && s.back() == 'Z')
                s.pop_back();
            for(auto& c : s)
            {
                if(c == 'T') c = '_';
                else if(c == ':' || c == '.') c = '-';
            }
            return s;
        };

        auto file_name = r_string_utils::format(
            "%s_%s_%s.mov",
            camera_name.c_str(),
            fmt_for_file(start).c_str(),
            fmt_for_file(end).c_str()
        );

        try
        {
            auto sok = revere_connect(revere_ip);

            r_http::r_client_request req(revere_ip, revere_port(revere_ip));
            req.set_uri(
                r_string_utils::format(
                    "/export?camera_id=%s&start_time=%s&end_time=%s&file_name=%s",
                    found_si->second.camera_id.c_str(),
                    r_time_utils::tp_to_iso_8601(start, false).c_str(),
                    r_time_utils::tp_to_iso_8601(end, false).c_str(),
                    file_name.c_str()
                )
            );
            authorize(req, revere_ip);
            req.write_request(*sok);

            r_http::r_client_response res;
            res.read_response(*sok);
            note_status(revere_ip, res.get_status());

            if(res.is_success())
            {
                auto body = res.get_body_as_string();
                if(!body.is_null())
                    cbs.export_id = json::parse(body.value())["id"].get<string>();
                cbs.export_percent_complete = 0;
                cbs.exp_state = EXPORT_STATE_IN_PROGRESS;
                R_LOG_INFO("Export enqueued, id=%s", cbs.export_id.c_str());
            }
            else
            {
                cbs.exp_state = EXPORT_STATE_FINISHED_ERROR;
                R_LOG_INFO("Export request failed.");
            }
        }
        catch(const std::exception& e)
        {
            // Revere can't be reached, or doesn't answer in time.
            R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
            cbs.exp_state = EXPORT_STATE_FINISHED_ERROR;
        }
    }
}

void pipeline_host::control_bar_export_progress_cb(const std::string& /*stream_name*/, control_bar_state& cbs)
{
    auto progress = query_export_progress(_cfg, cbs.export_id);
    if(progress.is_null())
        return;  // transient error, retry next poll

    cbs.export_percent_complete = progress.value().percent;

    if(progress.value().failed)
    {
        R_LOG_ERROR("Export %s failed, or Revere doesn't know it any more.", cbs.export_id.c_str());
        cbs.exp_state = EXPORT_STATE_FINISHED_ERROR;
    }
    else if(progress.value().percent >= 100)
        cbs.exp_state = EXPORT_STATE_FINISHED_SUCCESS;
}

bool pipeline_host::playing(const std::string& stream_name) const
{
    lock_guard<mutex> pipes_lock(_internals_lok);
    auto found_pipe = _pipes.find(stream_name);

    auto found_si = _stream_infos.find(stream_name);
    if(found_si != end(_stream_infos) && found_pipe != end(_pipes))
        return found_pipe->second->playing();

    return false;
}

bool pipeline_host::follows_live(const std::string& stream_name) const
{
    lock_guard<mutex> pipes_lock(_internals_lok);
    auto found_pipe = _pipes.find(stream_name);
    if(found_pipe != end(_pipes))
        return found_pipe->second->live();
    // No pipeline: about to start live, or a dead live stream is being started again. A paused recording comes back paused.
    return _resume_paused.find(stream_name) == end(_resume_paused);
}

r_nullable<system_clock::time_point> pipeline_host::_picture_time(const std::string& name) const
{
    r_nullable<system_clock::time_point> t;
    auto found_pipe = _pipes.find(name);
    auto found_rc = _render_contexts.find(name);
    if(found_pipe != end(_pipes) && found_rc != end(_render_contexts) && found_pipe->second->running() &&
       found_rc->second->play == found_pipe->second->play_generation() && found_rc->second->pts > 0)
        t.set_value(system_clock::time_point(milliseconds(found_rc->second->pts)));
    return t;
}

r_nullable<system_clock::time_point> pipeline_host::picture_time(const std::string& stream_name) const
{
    lock_guard<mutex> pipes_lock(_internals_lok);
    return _picture_time(stream_name);
}

r_nullable<system_clock::time_point> pipeline_host::old_picture_time(const std::string& stream_name) const
{
    lock_guard<mutex> pipes_lock(_internals_lok);
    r_nullable<system_clock::time_point> t;
    auto found_pipe = _pipes.find(stream_name);
    auto found_rc = _render_contexts.find(stream_name);
    if(found_pipe == end(_pipes) || found_rc == end(_render_contexts) || !found_rc->second->recorded)
        return t;
    auto pts = found_rc->second->pts;
    auto pos = pts > 0 ? system_clock::time_point(milliseconds(pts)) : found_pipe->second->get_last_control_bar_pos();
    if(pos != system_clock::time_point{})
        t.set_value(pos);
    return t;
}

r_nullable<system_clock::time_point> pipeline_host::recording_time(const std::string& stream_name) const
{
    lock_guard<mutex> pipes_lock(_internals_lok);
    r_nullable<system_clock::time_point> t;
    auto found_pipe = _pipes.find(stream_name);
    if(found_pipe == end(_pipes))
    {
        auto paused = _resume_paused.find(stream_name);
        if(paused != end(_resume_paused))
            t.set_value(paused->second);
        return t;
    }
    if(found_pipe->second->live())
        return t;
    t = _picture_time(stream_name);
    // Paused, or a play that has shown nothing yet. One that was paused before it had any position has none.
    auto pos = found_pipe->second->get_last_control_bar_pos();
    if(t.is_null() && pos != system_clock::time_point{})
        t.set_value(pos);
    return t;
}

void pipeline_host::_check_playback_advance()
{
    // First segment whose footage extends past `from` (the one containing it,
    // or the next one after a gap), as CameraPlayer.vue's segFor(). With
    // skip_containing, a segment that already contains `from` is passed over:
    // used when a previous advance into it produced nothing.
    auto pick_segment = [](const std::vector<segment>& segs, const system_clock::time_point& from, bool skip_containing) -> r_nullable<segment>
    {
        r_nullable<segment> best;
        for(const auto& s : segs)
        {
            if(s.end <= from + seconds(1))
                continue;
            if(skip_containing && s.start <= from)
                continue;
            if(best.is_null() || s.start < best.value().start)
                best.set_value(s);
        }
        return best;
    };

    struct candidate
    {
        std::string name;
        std::string camera_id;
        std::shared_ptr<pipeline_state> pipe;
        uint32_t gen {0};
        system_clock::time_point pos;         // where playback stopped
        system_clock::time_point search_from; // where to look for footage
        bool skip_containing {false};
        // Frames arrive, but no picture comes of them: they are from about `arriving`, and the play was told `codec`.
        bool unreadable {false};
        std::string codec;
        system_clock::time_point arriving;
    };
    std::vector<candidate> cands;

    {
        lock_guard<mutex> g(_internals_lok);
        for(auto& [name, pipe] : _pipes)
        {
            if(!pipe->running() || !pipe->is_playback())
                continue;

            bool got_frames = pipe->received_frame_since_play();
            auto quiet = pipe->since_last_video_frame();
            bool flowing = quiet.count() < (got_frames ? PLAYBACK_END_STALL_MS : PLAYBACK_EMPTY_RANGE_MS);
            // A play is told one codec, the one its range begins with. Past a change of the camera's stream ("Record
            // from") the recording can go on in another, and what arrives then can't be decoded. Whether it is that is
            // looked up below.
            auto no_picture = pipe->since_last_picture();
            bool unreadable = flowing && got_frames && no_picture.count() >= PLAYBACK_END_STALL_MS && pipe->codec_check_due();
            if(flowing && !unreadable)
            {
                // Playing fine. Enough footage shown since this play started
                // means the last advance worked: forget the no-progress streak.
                auto rc_it = _render_contexts.find(name);
                if(got_frames && rc_it != end(_render_contexts) && rc_it->second->pts > 0)
                {
                    auto shown = system_clock::time_point(milliseconds(rc_it->second->pts));
                    if(shown - pipe->play_start() > seconds(PLAYBACK_PROGRESS_RESET_S))
                        pipe->set_auto_advance_streak(0);
                }
                continue;
            }

            // The frame on screen is where playback stopped (display pts is
            // absolute ms since epoch; see post_video_frame).
            auto pos = pipe->play_start();
            auto rc_it = _render_contexts.find(name);
            if(got_frames && rc_it != end(_render_contexts) && rc_it->second->pts > 0)
                pos = system_clock::time_point(milliseconds(rc_it->second->pts));

            if(!unreadable && pipe->auto_advance_streak() >= PLAYBACK_MAX_ADVANCE_STREAK)
            {
                R_LOG_WARNING("playback[%s]: %d advances without progress, stopping", name.c_str(), pipe->auto_advance_streak());
                _pause_pipe(name, pipe);
                pipe->set_auto_advance_streak(0);
                continue;
            }

            candidate c;
            c.name = name;
            c.camera_id = _stream_infos.count(name) ? _stream_infos[name].camera_id : std::string();
            c.pipe = pipe;
            c.gen = pipe->play_generation();
            c.pos = pos;
            // Reached the end of the range: continue from the range end. Quiet
            // mid-range (a gap the server paused on, or an empty range): continue
            // from the last shown frame, or the range start if there was none.
            bool clean_end = got_frames && pos >= pipe->play_end() - seconds(2);
            c.search_from = clean_end ? pipe->play_end() : pos;
            // No progress since the last auto-advance: the segment list said
            // there was footage here but the server had none (cf. CameraPlayer
            // "jump to the segment end"), so pass over the containing segment.
            c.skip_containing = pipe->auto_advance_streak() > 0 &&
                c.search_from <= pipe->last_auto_advance_pos() + seconds(1);
            if(unreadable)
            {
                c.unreadable = true;
                c.codec = r_pipeline::encoding_to_str(pipe->playing_encoding());
                c.arriving = pos + no_picture + seconds(1);
                c.search_from = pipe->play_start();
            }
            if(c.camera_id.empty())
                continue;
            cands.push_back(std::move(c));
        }
    }

    for(auto& c : cands)
    {
        // Blocking HTTP, outside the lock (this is the worker thread). Look a
        // few hours ahead first, as the web UI does, then the rest of the way
        // to now so a long outage doesn't read as end-of-recording.
        auto now = system_clock::now();
        r_nullable<segment> next;
        try
        {
            auto first_end = (std::min)(now, (c.unreadable ? c.arriving : c.search_from) + hours(PLAYBACK_SEGMENT_LOOKAHEAD_H));
            auto cr = query_segments(_cfg, c.camera_id, c.search_from - seconds(2), first_end);
            if(c.unreadable)
            {
                // On to where another codec begins, if what arrives is from there. Anything else that can't be decoded
                // (a damaged stretch) plays on as it is: it may get better, and nothing is passed over for it.
                auto revere_ipv4 = _cfg.get_revere_ipv4();
                if(revere_ipv4.is_null())
                    continue;
                std::vector<system_clock::time_point> starts;
                for(const auto& s : cr.segments)
                    starts.push_back(s.start);
                std::string codec;
                auto change = r_vss::codec_change_start(starts, c.search_from, c.arriving, c.codec, [&](const system_clock::time_point& at)
                {
                    auto there = r_vss::key_frame_reply_codec(query_key(revere_ipv4.value(), c.camera_id, r_time_utils::tp_to_iso_8601(at, false)));
                    if(!there.empty() && there != c.codec)
                        codec = there;
                    return there;
                });
                if(change.is_null())
                    continue;
                next.set_value(*std::find_if(begin(cr.segments), end(cr.segments), [&](const segment& s) {return s.start == change.value();}));
                R_LOG_INFO("playback[%s]: the recording goes on in %s instead of %s", c.name.c_str(), codec.c_str(), c.codec.c_str());
            }
            else
            {
                next = pick_segment(cr.segments, c.search_from, c.skip_containing);
                if(next.is_null() && first_end < now)
                {
                    cr = query_segments(_cfg, c.camera_id, first_end, now);
                    next = pick_segment(cr.segments, c.search_from, c.skip_containing);
                }
            }
        }
        catch(const std::exception& e)
        {
            // revere unreachable: leave the pipe alone; the dead check handles it.
            R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
            continue;
        }

        lock_guard<mutex> g(_internals_lok);

        // Still the same pipe, still in the play we inspected? Pause/scrub/
        // layout changes in the meantime win.
        auto it = _pipes.find(c.name);
        if(it == end(_pipes) || it->second != c.pipe || !c.pipe->running() || c.pipe->play_generation() != c.gen)
            continue;

        auto& pipe = c.pipe;

        if(next.is_null())
        {
            R_LOG_INFO("playback[%s]: no recording after %s, stopping", c.name.c_str(), r_time_utils::tp_to_iso_8601(c.search_from, false).c_str());
            _pause_pipe(c.name, pipe);
            pipe->set_last_control_bar_pos(c.pos);
            continue;
        }

        auto next_start = (std::max)(c.search_from, next.value().start);

        if(next_start >= now - seconds(PLAYBACK_LIVE_EDGE_SLACK_S))
        {
            R_LOG_INFO("playback[%s]: reached the live edge, going live", c.name.c_str());
            pipe->stop();
            _playback_start_positions.erase(c.name);
            _playback_start_pts.erase(c.name);
            _reset_presentation(c.name);
            pipe->set_auto_advance_streak(0);
            pipe->play_live();
            continue;
        }

        // End of that segment, or one visible-range width on, whichever is
        // sooner (the UI pans its range along as the playhead moves).
        auto width = pipe->range_width();
        if(width <= seconds(1))
            width = minutes(20);
        auto next_end = (std::min)(next.value().end, next_start + width);
        if(next_end <= next_start + seconds(1))
            next_end = next_start + seconds(1);

        R_LOG_INFO("playback[%s]: advancing to %s - %s (streak %d)",
            c.name.c_str(),
            r_time_utils::tp_to_iso_8601(next_start, false).c_str(),
            r_time_utils::tp_to_iso_8601(next_end, false).c_str(),
            pipe->auto_advance_streak() + 1);

        pipe->stop();
        _playback_start_positions[c.name] = next_start;
        _playback_start_pts[c.name] = 0;
        _reset_presentation(c.name);
        pipe->set_auto_advance_streak(pipe->auto_advance_streak() + 1);
        pipe->set_last_auto_advance_pos(next_start);
        pipe->play(next_start, next_end);
    }
}

stream_status pipeline_host::get_stream_status(const std::string& name) const
{
    lock_guard<mutex> pipes_lock(_internals_lok);

    if(_stream_infos.find(name) == end(_stream_infos))
        return stream_status::none;

    if(_stalled.count(name) > 0)
        return stream_status::offline;

    // No render context yet means no frame has ever been presented for this tile.
    if(_render_contexts.find(name) == end(_render_contexts))
        return stream_status::connecting;

    return stream_status::none;
}

bool pipeline_host::get_last_frame(const std::string& name, std::shared_ptr<std::vector<uint8_t>>& buffer, bool& nv12, uint16_t& w, uint16_t& h, uint16_t& original_h) const
{
    std::shared_ptr<render_context> rc;
    {
        lock_guard<mutex> pipes_lock(_internals_lok);
        auto found_rc = _render_contexts.find(name);
        if(found_rc == end(_render_contexts))
            return false;
        rc = found_rc->second;
    }

    // last_frame is written only by load_video_textures on this (UI) thread.
    if(!rc->last_frame)
        return false;

    buffer = rc->last_frame;
    nv12 = rc->last_frame_nv12;
    w = rc->last_frame_w;
    h = rc->last_frame_h;
    original_h = rc->last_frame_original_h;
    return true;
}

void pipeline_host::_entry_point()
{
    _running = true;
    while(_running)
    {
        std::this_thread::sleep_for(std::chrono::seconds(1));

        if(!_running)
            continue;

        _check_playback_advance();

        auto now = steady_clock::now();

        // dead check
        if(duration_cast<seconds>(now - _last_dead_check) > seconds(10))
        {
            _last_dead_check = now;

            // DEADLOCK/STALL FIX: same pattern as disconnect_stream(). Collect
            // dead pipes under the lock but stop and destroy them only after
            // releasing it. pipeline_state teardown blocks (gst state change up
            // to 5s, then a join of the decode thread, which itself needs
            // _internals_lok inside post_video_frame) — doing that while
            // holding the lock froze the UI thread for the duration, and could
            // deadlock outright if the decode thread was mid-post. With revere
            // gone every pane dies at once, so this path used to stall the app
            // hard enough that it had to be killed.
            std::vector<std::shared_ptr<pipeline_state>> dead_pipes;
            {
                lock_guard<mutex> pipes_lock(_internals_lok);

                // If collect_stream_info() returned nothing at change_layout() time
                // (local server not ready), retry now so the layout eventually connects.
                if(_stream_infos.empty() && _retry_window != -1)
                {
                    auto sis = _cfg.collect_stream_info(_retry_window, _retry_layout);
                    if(!sis.empty())
                    {
                        R_LOG_INFO("pipeline_host: stream info now available, populating %zu streams", sis.size());
                        for(auto& si : sis)
                            _stream_infos.insert(make_pair(si.name, si));
                    }
                }
                auto curr = begin(_pipes);
                while(curr != end(_pipes))
                {
                    // Recently started pipelines aren't checked yet (playback needs time to start).
                    r_ui_utils::pane_progress progress;
                    progress.running = curr->second->running();
                    progress.playback = curr->second->is_playback();
                    progress.due = curr->second->ready_for_dead_check();
                    progress.video_moved = curr->second->last_v_pts() != curr->second->v_pts_at_check();
                    progress.has_audio = curr->second->has_audio();
                    progress.audio_moved = curr->second->last_a_pts() != curr->second->a_pts_at_check();
                    auto verdict = r_ui_utils::check_pane(progress);

                    if(verdict == r_ui_utils::pane_check::pause)
                    {
                        // A recorded range that stopped delivering (revere unreachable, or nothing it can serve): hold
                        // the picture and the position, as Pause does. Restarted as live it lost the user's place, and
                        // for a camera that's offline live has nothing to show either. Stopped off the lock, as a live
                        // restart is: a dead source can take seconds to stop. Its render context stays, so the pane
                        // keeps its picture, and lookup_render_context makes the pane again, paused there.
                        R_LOG_WARNING("playback[%s]: no video since the last check, pausing", curr->first.c_str());
                        auto resume_pos = _resume_pos(curr->first, curr->second);
                        _playback_start_positions.erase(curr->first);
                        _playback_start_pts.erase(curr->first);
                        _reset_presentation(curr->first);
                        _resume_paused[curr->first] = resume_pos;
                        dead_pipes.push_back(curr->second);
                        curr = _pipes.erase(curr);
                    }
                    else if(verdict == r_ui_utils::pane_check::restart_live)
                    {
                        R_LOG_ERROR("Dead stream detected");
                        _stalled.insert(curr->first);  // tile shows "Offline" until a frame arrives
                        _views[curr->first].restarting = true;
                        dead_pipes.push_back(curr->second);
                        curr = _pipes.erase(curr);
                    }
                    else
                    {
                        curr->second->set_v_pts_at_check(curr->second->last_v_pts());
                        curr->second->set_a_pts_at_check(curr->second->last_a_pts());
                        ++curr;
                    }
                }
            }  // _internals_lok released here

            // Stop and destroy outside the critical section, on this worker
            // thread — the UI keeps rendering while teardown blocks.
            for(auto& p : dead_pipes)
                p->stop();
            dead_pipes.clear();
        }
    }
}
