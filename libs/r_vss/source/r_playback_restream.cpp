#include "r_vss/r_playback_restream.h"
#include "r_vss/r_stream_keeper.h"
#include "r_vss/r_live_restream_host.h"
#include "r_vss/r_rtsp_auth.h"
#include "r_storage/r_storage_file.h"
#include "r_utils/r_blob_tree.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_time_utils.h"
#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <tuple>

using namespace r_vss;
using namespace r_disco;
using namespace r_pipeline;
using namespace r_storage;
using namespace r_utils;
using namespace std;
using namespace std::chrono;

namespace
{

// What a playback mount plays: one camera's recording. Owned by the mount's
// factory (freed with its media-configure handler).
struct playback_mount
{
    string top_dir;
    r_devices* devices {nullptr};
    string camera_id;
    // Not a ref: the mount points hold the factory, which holds this, so a ref here would keep them alive past the
    // server whenever a mount is never removed. The factory only configures media while it's mounted, so they're there
    // then; each session takes a ref of its own (_configure_session).
    GstRTSPMountPoints* mounts {nullptr};
    string url;
};

// The playback mounts no session has used yet, per mount points (kept on them as object data, freed with them):
// url -> its factory (no ref: only compared with what's mounted at the url) and when it was mounted. A client that
// mounts a URL with its OPTIONS but never gets to a media (it gave up, or its SETUP failed) leaves a mount that no
// session end will remove; remove_unused_playback_mounts() takes those out.
typedef map<string, pair<GstRTSPMediaFactory*, int64_t>> unused_mounts;
const char* UNUSED_MOUNTS_KEY = "r-playback-unused-mounts";
std::mutex _unused_lock;

// playback_sessions_alive().
std::atomic<size_t> _sessions_alive {0};

// playback_fetches_made().
std::atomic<size_t> _fetches_made {0};

void _free_unused_mounts(gpointer data)
{
    delete static_cast<unused_mounts*>(data);
}

// Under _unused_lock.
unused_mounts& _unused(GstRTSPMountPoints* mounts)
{
    auto u = static_cast<unused_mounts*>(g_object_get_data(G_OBJECT(mounts), UNUSED_MOUNTS_KEY));
    if(!u)
    {
        u = new unused_mounts();
        g_object_set_data_full(G_OBJECT(mounts), UNUSED_MOUNTS_KEY, u, _free_unused_mounts);
    }
    return *u;
}

// Whether factory is what's mounted at url, matching the whole url.
bool _mounted_at(GstRTSPMountPoints* mounts, const string& url, GstRTSPMediaFactory* factory)
{
    gint matched = 0;
    auto current = gst_rtsp_mount_points_match(mounts, url.c_str(), &matched);
    if(!current)
        return false;
    bool same = current == factory && matched == (gint)url.size();
    g_object_unref(current);
    return same;
}

tuple<string, system_clock::time_point, system_clock::time_point> _get_playback_url_parts()
{
    GstRTSPContext* context = gst_rtsp_context_get_current();

    auto klass = GST_RTSP_CLIENT_GET_CLASS(context->client);
    shared_ptr<gchar> path_p(klass->make_path_from_uri(context->client, context->uri), [](gchar* p){if(p) g_free(p);});
    string path(path_p.get());

    if(r_string_utils::starts_with(path, "/"))
        path = path.substr(1);

    auto parts = r_string_utils::split(path, '_');

    // playback urls look like this: the_porch_2024-12-10T12:00:00.000Z_2024-12-10T13:00:00.000Z
    if(parts.size() < 3)
        R_THROW(("Unable to parse playback url (%s)!", path.c_str()));

    auto end_time_s = parts.back();
    parts.pop_back();

    auto start_time_s = parts.back();
    parts.pop_back();

    string friendly_name = r_string_utils::join(parts, '_');

    return make_tuple(friendly_name, r_time_utils::iso_8601_to_tp(start_time_s), r_time_utils::iso_8601_to_tp(end_time_s));
}

// What the recording holds from start on, with its codecs: a query's answer for its first 5 s that have a picture. A
// recording can begin between two key frames, and the first of them can come later than that.
r_blob_tree _first_pictures(const string& top_dir, r_devices& devices, const string& camera_id, system_clock::time_point start)
{
    uint32_t version = 0;
    auto read = [&](system_clock::time_point from) {
        auto buffer = query_get_video(top_dir, devices, camera_id, from, from + seconds(5));
        return r_blob_tree::deserialize(buffer.data(), buffer.size(), version);
    };

    auto bt = read(start);
    if(bt.has_key("video_codec_name") && !bt["video_codec_name"].get_string().empty())
        return bt;

    auto key_buffer = query_get_key_frame(top_dir, devices, camera_id, start);
    auto key = r_blob_tree::deserialize(key_buffer.data(), key_buffer.size(), version);
    if(key["frames"].size() == 0)
        return bt;
    return read(system_clock::time_point(milliseconds(key["frames"][0]["ts"].get_value<int64_t>())));
}

tuple<bool, string, string, string, string, r_encoding, r_nullable<r_encoding>>
_fetch_stream_info(playback_restreaming_state* prs, const string& camera_id)
{
    if(prs->con.segments.empty())
        R_THROW(("No segments found for playback restream mount."));

    auto first_segment = prs->con.segments.front();

    auto bt = _first_pictures(prs->top_dir, prs->devices, camera_id, first_segment.start);

    if(!bt.has_key("has_audio"))
        R_THROW(("Blob tree missing audio indicator."));

    bool has_audio = (bt["has_audio"].get_string() == "true")?true:false;

    if(!bt.has_key("video_codec_name"))
        R_THROW(("Blob tree missing video codec name."));

    if(!bt.has_key("video_codec_parameters"))
        R_THROW(("Blob tree missing video codec parameters."));

    if(has_audio)
    {
        if(!bt.has_key("audio_codec_name"))
            R_THROW(("Blob tree missing audio codec name but has audio!"));

        if(!bt.has_key("audio_codec_parameters"))
            R_THROW(("Blob tree missing audio codec parameters but has audio!"));
    }

    r_nullable<r_encoding> maybe_audio_encoding;

    if(has_audio)
    {
        auto audio_name = bt["audio_codec_name"].get_string();
        if(!audio_name.empty())
        {
            try { maybe_audio_encoding.set_value(r_pipeline::str_to_encoding(audio_name)); }
            catch(const std::exception& e) { R_LOG_WARNING("Unrecognized audio codec '%s' in stored segment, treating as no audio: %s", audio_name.c_str(), e.what()); }
        }
    }

    return make_tuple(
        has_audio,
        bt["video_codec_name"].get_string(),
        bt["video_codec_parameters"].get_string(),
        (has_audio)?bt["audio_codec_name"].get_string():string(),
        (has_audio)?bt["audio_codec_parameters"].get_string():string(),
        r_pipeline::str_to_encoding(bt["video_codec_name"].get_string()),
        maybe_audio_encoding
    );
}

tuple<contents, milliseconds> _fetch_contents(const string& top_dir, r_devices& devices, const string& camera_id, system_clock::time_point start_time, system_clock::time_point end_time)
{
    auto con = query_get_contents(top_dir, devices, camera_id, start_time, end_time);

    if(con.segments.empty())
        R_THROW(("No segments found for playback restream mount."));

    milliseconds playback_duration{0};
    for(auto& s : con.segments)
        playback_duration += duration_cast<milliseconds>(s.end - s.start);

    return make_tuple(con, playback_duration);
}

r_gst_caps _create_caps(const string& codec_parameters, const string& key)
{
    auto params = r_string_utils::split(codec_parameters, ", ");
    for(auto p : params)
    {
        auto kv = r_string_utils::split(p, "=");
        if(kv.size() == 2)
        {
            if(kv[0] == key)
            {
                auto decoded = r_string_utils::from_base64(kv[1]);
                string caps_s((char*)decoded.data(), decoded.size());
                return r_gst_caps(gst_caps_from_string(caps_s.c_str()));
            }
        }
    }

    R_THROW(("Unable to find %s in codec parameters!", key.c_str()));
}

// Whether anything is recorded at or after window_end (newest_recorded_ms: the newest frame recorded, < 0 for none).
bool _recorded_past(system_clock::time_point window_end, int64_t newest_recorded_ms)
{
    return newest_recorded_ms >= 0 && system_clock::time_point{milliseconds{newest_recorded_ms}} >= window_end;
}

// The next sample for appsrc from q, waited for. appsrc asks once ("need-data") and then waits for a buffer: a
// handler that returns with nothing is not asked again, and the stream stops for good. It used to give up after 3 s,
// so playback that had caught up with a camera still recording ended at the first 3 s without a frame. While the
// session's reader runs, more may come, and it waits for it; it stops waiting when the media is being shut down (so
// the shutdown is not held up), or 3 s after the reader ended, as before.
r_nullable<_frame_context> _next_sample(GstElement* appsrc, r_blocking_q<_frame_context>& q, playback_restreaming_state* prs)
{
    const int SLICE_MS = 250;
    int since_reader_ended_ms = 0;
    for(;;)
    {
        auto sample = q.poll(chrono::milliseconds(SLICE_MS));
        if(!sample.is_null() || GST_STATE_TARGET(appsrc) < GST_STATE_PAUSED)
            return sample;
        if(!prs->running && (since_reader_ended_ms += SLICE_MS) >= 3000)
            return sample;
    }
}

void _need_playback_data_cbs(GstElement* appsrc, guint, playback_restreaming_state* prs)
{
    auto sample = _next_sample(appsrc, (appsrc == prs->v_appsrc) ? prs->video_samples : prs->audio_samples, prs);
    if(!sample.is_null())
    {
        auto output_buffer = sample.value().buffer;
        GST_BUFFER_PTS(output_buffer.get()) = sample.value().gst_pts;
        GST_BUFFER_DTS(output_buffer.get()) = sample.value().gst_dts;
        int ret;
        g_signal_emit_by_name(appsrc, "push-buffer", output_buffer.get(), &ret);
    }
}

bool _time_to_get_more_data(playback_restreaming_state* prs)
{
    if(!prs->running) return false;

    // Prioritize video queue - fetch more aggressively to prevent visible stuttering
    // Increased threshold from 40 to 60 to fetch sooner and maintain larger buffer
    if(prs->video_samples.size() < 60) return true;

    // For audio, only fetch if video buffer is also getting low
    // This prevents too-frequent fetches triggered by audio-only consumption
    if(prs->has_audio && prs->audio_samples.size() < 60 && prs->video_samples.size() < 80)
        return true;

    return false;
}

// The session's storage reader. It holds no reference to prs: the media owns
// it, and joins this thread before deleting it (_playback_restream_cleanup).
// When this thread held one, it could hold the last, and the state's own
// destructor then ran here, on the thread it owned: std::terminate.
void _playback_entry_point(playback_restreaming_state* prs)
{
    while(prs->running)
    {
        try
        {
            if(_time_to_get_more_data(prs))
            {
                const auto window_start = prs->query_start;
                const auto window_end = prs->query_end;
                size_t posted = 0;
                // The newest frame recorded, asked before the fetch: with one at or after the window's end, all that
                // belongs in the window was recorded before the fetch read it.
                auto newest = query_get_last_ts(prs->top_dir, prs->devices, prs->camera_id);
                const int64_t newest_recorded_ms = newest.is_null() ? -1 : r_time_utils::tp_to_epoch_millis(newest.value());

                if(!playback_reader_fetches(prs->stayed, newest_recorded_ms, prs->recorded_at_fetch_ms))
                {
                    this_thread::sleep_for(chrono::milliseconds(PLAYBACK_READER_IDLE_MS));
                    continue;
                }

                ++_fetches_made;
                auto video_buffer = query_get_video(prs->top_dir, prs->devices, prs->camera_id, window_start, window_end);

                uint32_t version = 0;
                auto bt = r_blob_tree::deserialize(video_buffer.data(), video_buffer.size(), version);

                if(bt.has_key("frames"))
                {
                    auto n_frames = bt["frames"].size();

                    for(size_t fi = 0; fi < n_frames; ++fi)
                    {
                        auto sid = bt["frames"][fi]["stream_id"].get_value<int>();
                        auto key = (bt["frames"][fi]["key"].get_string() == "true");
                        auto frame = bt["frames"][fi]["data"].get_blob();
                        auto ts = bt["frames"][fi]["ts"].get_value<int64_t>();

                        if(ts < prs->min_ts)
                            continue;

                        if(prs->first_ts.is_null())
                            prs->first_ts.set_value(ts);

                        if(system_clock::time_point(milliseconds(ts)) > prs->end_time)
                        {
                            prs->running = false;
                            break;
                        }

                        // Skip the chunk-overlap region: this fetch began at the
                        // keyframe before query_start, and everything up to the
                        // previous chunk's last frame was already posted.
                        if(sid == R_STORAGE_MEDIA_TYPE_VIDEO && ts <= prs->last_posted_v_ts)
                            continue;
                        if(sid == R_STORAGE_MEDIA_TYPE_AUDIO && ts <= prs->last_posted_a_ts)
                            continue;

                        r_gst_buffer buffer(frame.data(), frame.size());

                        _frame_context fc;
                        fc.gst_pts = (ts - prs->first_ts.value()) * 1000000;
                        fc.gst_dts = (ts - prs->first_ts.value()) * 1000000;
                        fc.key = key;
                        fc.buffer = buffer;

                        if(sid == R_STORAGE_MEDIA_TYPE_VIDEO)
                        {
                            prs->video_samples.post(fc);
                            prs->last_posted_v_ts = ts;
                            ++posted;
                        }
                        else if(sid == R_STORAGE_MEDIA_TYPE_AUDIO)
                        {
                            prs->audio_samples.post(fc);
                            prs->last_posted_a_ts = ts;
                            ++posted;
                        }
                    }
                }

                tie(prs->query_start, prs->query_end) = playback_next_window(window_start, window_end, prs->last_posted_v_ts, newest_recorded_ms);
                prs->stayed = !_recorded_past(window_end, newest_recorded_ms);
                prs->recorded_at_fetch_ms = newest_recorded_ms;

                auto wait_ms = playback_reader_wait_ms(posted, window_end, newest_recorded_ms);
                if(wait_ms > 0 && prs->running)
                    this_thread::sleep_for(chrono::milliseconds(wait_ms));
            }
            else this_thread::sleep_for(chrono::milliseconds(200));
        }
        catch(const std::exception& e)
        {
            R_LOG_EXCEPTION(e);
        }
    }
}

// The media's cleanup (its "rtsp-extra-data" destroy notify): stop and join the
// reader, then free the session.
void _playback_restream_cleanup(gpointer data)
{
    auto prs = static_cast<playback_restreaming_state*>(data);

    prs->running = false;
    if(prs->playback_thread.joinable())
        prs->playback_thread.join();

    // Release the appsrc refs taken via gst_bin_get_by_name_recurse_up in
    // _configure_session (previously leaked, one per session).
    if(prs->v_appsrc) { gst_object_unref(prs->v_appsrc); prs->v_appsrc = nullptr; }
    if(prs->a_appsrc) { gst_object_unref(prs->a_appsrc); prs->a_appsrc = nullptr; }

    // Each playback URL got a mount of its own, kept for good: one more per play, scrub or gap skip, for as long as
    // revere ran. It goes with its session now, unless a newer one has taken its place (the next request for the
    // URL mounts it again).
    if(prs->mounts)
    {
        if(_mounted_at(prs->mounts, prs->url, prs->factory))
            gst_rtsp_mount_points_remove_factory(prs->mounts, prs->url.c_str());
        g_object_unref(prs->mounts);
        prs->mounts = nullptr;
    }

    delete prs;
    --_sessions_alive;
}

void _configure_session(GstRTSPMediaFactory* factory, GstRTSPMedia* media, const playback_mount& pm)
{
    auto prs = new playback_restreaming_state(pm.top_dir, *pm.devices);
    ++_sessions_alive;
    prs->media = media;
    prs->mounts = GST_RTSP_MOUNT_POINTS(g_object_ref(pm.mounts));
    prs->factory = factory;
    prs->url = pm.url;
    {
        // Used: from here its session's end removes it.
        std::lock_guard<std::mutex> g(_unused_lock);
        auto& u = _unused(pm.mounts);
        auto it = u.find(pm.url);
        if(it != u.end() && it->second.first == factory)
            u.erase(it);
    }
    // The media owns the session from here: freed by _playback_restream_cleanup whatever happens below.
    g_object_set_data_full(G_OBJECT(media), "rtsp-extra-data", prs, _playback_restream_cleanup);

    tie(prs->friendly_name, prs->start_time, prs->end_time) =
        _get_playback_url_parts();

    prs->query_start = prs->start_time;
    prs->query_end = prs->start_time + seconds(PLAYBACK_READER_WINDOW_S);
    prs->camera_id = pm.camera_id;

    tie(prs->con, prs->playback_duration) =
        _fetch_contents(pm.top_dir, *pm.devices, pm.camera_id, prs->start_time, prs->end_time);

    for(auto& s : prs->con.segments)
    {
        if(s.end >= prs->start_time)
        {
            prs->min_ts = r_time_utils::tp_to_epoch_millis(s.start);
            break;
        }
    }

    tie(prs->has_audio, prs->video_codec_name, prs->video_codec_parameters, prs->audio_codec_name, prs->audio_codec_parameters, prs->video_encoding, prs->maybe_audio_encoding) =
        _fetch_stream_info(prs, pm.camera_id);

    auto element = gst_rtsp_media_get_element(media);
    if(!element)
        R_THROW(("Failed to get element from media in restream media configure."));
    // gst_rtsp_media_get_element returns a new (transfer-full) ref; release it
    // on every exit path.
    std::shared_ptr<GstElement> element_guard(element, [](GstElement* e){ if(e) gst_object_unref(e); });

    prs->v_appsrc = gst_bin_get_by_name_recurse_up(GST_BIN(element), "videosrc");
    if(!prs->v_appsrc)
        R_THROW(("Failed to get videosrc from element in restream media configure."));

    gst_util_set_object_arg(G_OBJECT(prs->v_appsrc), "format", "time");

    auto video_caps = _create_caps(prs->video_codec_parameters, "encoded_video_sample_caps");

    g_object_set(G_OBJECT(prs->v_appsrc), "caps", (GstCaps*)video_caps, NULL);

    g_object_set(G_OBJECT(prs->v_appsrc), "duration", chrono::duration_cast<chrono::nanoseconds>(prs->playback_duration).count(), NULL);

    g_signal_connect(prs->v_appsrc, "need-data", (GCallback)_need_playback_data_cbs, prs);

    prs->a_appsrc = gst_bin_get_by_name_recurse_up(GST_BIN(element), "audiosrc");

    if(prs->a_appsrc)
    {
        gst_util_set_object_arg(G_OBJECT(prs->a_appsrc), "format", "time");

        auto audio_caps = _create_caps(prs->audio_codec_parameters, "encoded_audio_sample_caps");

        g_object_set(G_OBJECT(prs->a_appsrc), "caps", (GstCaps*)audio_caps, NULL);

        g_object_set(G_OBJECT(prs->a_appsrc), "duration", chrono::duration_cast<chrono::nanoseconds>(prs->playback_duration).count(), NULL);

        g_signal_connect(prs->a_appsrc, "need-data", (GCallback)_need_playback_data_cbs, prs);
    }

    // Running before the thread starts, so a cleanup that comes first stops it.
    prs->running = true;
    prs->playback_thread = std::thread(_playback_entry_point, prs);
}

void _playback_media_configure(GstRTSPMediaFactory* factory, GstRTSPMedia* media, playback_mount* pm)
{
    // A GLib signal handler: nothing may be thrown through it.
    try
    {
        _configure_session(factory, media, *pm);
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }
}

void _free_playback_mount(gpointer data, GClosure*)
{
    delete static_cast<playback_mount*>(data);
}

// end_rtsp_sessions(): every client, and every session, goes.
GstRTSPFilterResult _remove_client(GstRTSPServer*, GstRTSPClient*, gpointer)
{
    return GST_RTSP_FILTER_REMOVE;
}

GstRTSPFilterResult _remove_session(GstRTSPSessionPool*, GstRTSPSession*, gpointer)
{
    return GST_RTSP_FILTER_REMOVE;
}

}

r_nullable<r_camera> r_vss::playback_camera(const vector<r_camera>& cameras, const string& name)
{
    r_nullable<r_camera> found;
    for(auto& c : cameras)
    {
        if(c.friendly_name.is_null())
            continue;
        // Normalize the camera's friendly name the same way URLs are created (friendly_mount_path, less its "/")
        // so we can match against the friendly_name extracted from the URL
        if(friendly_mount_path(c.friendly_name.value()).substr(1) == name)
        {
            found.set_value(c);
            break;
        }
    }
    return found;
}

int64_t r_vss::playback_mount_clock_ms()
{
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

size_t r_vss::remove_unused_playback_mounts(GstRTSPMountPoints* mounts, int64_t now_ms)
{
    std::lock_guard<std::mutex> g(_unused_lock);
    auto& u = _unused(mounts);
    size_t removed = 0;
    for(auto it = u.begin(); it != u.end();)
    {
        if(now_ms - it->second.second < UNUSED_PLAYBACK_MOUNT_MS)
        {
            ++it;
            continue;
        }
        // Only if it's still the one there: the next request for the url mounts a new one.
        if(_mounted_at(mounts, it->first, it->second.first))
        {
            gst_rtsp_mount_points_remove_factory(mounts, it->first.c_str());
            ++removed;
        }
        it = u.erase(it);
    }
    return removed;
}

size_t r_vss::playback_sessions_alive()
{
    return _sessions_alive;
}

bool r_vss::end_rtsp_sessions(GstRTSPServer* server, int wait_ms)
{
    g_list_free_full(gst_rtsp_server_client_filter(server, _remove_client, nullptr), g_object_unref);
    if(auto pool = gst_rtsp_server_get_session_pool(server))
    {
        g_list_free_full(gst_rtsp_session_pool_filter(pool, _remove_session, nullptr), g_object_unref);
        g_object_unref(pool);
    }
    // The medias go on the server's own threads, a moment after their clients.
    const auto until = steady_clock::now() + milliseconds(wait_ms);
    while(_sessions_alive > 0 && steady_clock::now() < until)
        this_thread::sleep_for(milliseconds(10));
    return _sessions_alive == 0;
}

int r_vss::playback_reader_wait_ms(size_t posted, system_clock::time_point window_end, int64_t newest_recorded_ms)
{
    return (posted == 0 && !_recorded_past(window_end, newest_recorded_ms)) ? (int)PLAYBACK_READER_IDLE_MS : 0;
}

bool r_vss::playback_reader_fetches(bool stayed, int64_t newest_recorded_ms, int64_t recorded_at_fetch_ms)
{
    return !stayed || newest_recorded_ms > recorded_at_fetch_ms;
}

size_t r_vss::playback_fetches_made()
{
    return _fetches_made;
}

pair<system_clock::time_point, system_clock::time_point>
r_vss::playback_next_window(system_clock::time_point start, system_clock::time_point end, int64_t newest_posted_ms, int64_t newest_recorded_ms)
{
    if(_recorded_past(end, newest_recorded_ms))
        start = end;
    else
    {
        const system_clock::time_point newest{milliseconds{newest_posted_ms}};
        if(newest_posted_ms >= 0 && newest > start)
            start = newest;
    }
    return make_pair(start, start + seconds(PLAYBACK_READER_WINDOW_S));
}

bool r_vss::add_playback_mount(GstRTSPMountPoints* mounts, const string& url, const string& top_dir, r_devices& devices,
                               const string& camera_id, uint64_t start_ts, uint64_t end_ts, int64_t now_ms)
{
    if(now_ms < 0)
        now_ms = playback_mount_clock_ms();
    // Each request mounts a URL, so the ones no session took are cleared as often as mounts are made.
    remove_unused_playback_mounts(mounts, now_ms);

    system_clock::time_point start_tp{milliseconds{start_ts}};
    system_clock::time_point end_tp{milliseconds{end_ts}};

    auto contents = query_get_contents(top_dir, devices, camera_id, start_tp, end_tp);

    if(contents.segments.empty())
    {
        R_LOG_ERROR("no segments found for playback restream mount: camera=%s, start_ts=%s, end_ts=%s", camera_id.c_str(), r_string_utils::uint64_to_s(start_ts).c_str(), r_string_utils::uint64_to_s(end_ts).c_str());
        return false;
    }

    auto first_segment = contents.segments.front();

    auto bt = _first_pictures(top_dir, devices, camera_id, first_segment.start);

    if(!bt.has_key("has_audio"))
        R_THROW(("Blob tree missing audio indicator."));

    bool has_audio = (bt["has_audio"].get_string() == "true")?true:false;

    if(!bt.has_key("video_codec_name"))
        R_THROW(("Blob tree missing video codec name."));

    auto video_codec_name = bt["video_codec_name"].get_string();
    if(video_codec_name.empty())
    {
        R_LOG_ERROR("no picture to play for playback restream mount: camera=%s, start_ts=%s", camera_id.c_str(), r_string_utils::uint64_to_s(start_ts).c_str());
        return false;
    }

    string audio_codec_name;
    if(has_audio)
    {
        if(!bt.has_key("audio_codec_name"))
            R_THROW(("Blob tree missing audio codec name but has audio!"));
        audio_codec_name = bt["audio_codec_name"].get_string();
    }

    auto video_encoding = r_pipeline::str_to_encoding(video_codec_name);

    r_nullable<r_pipeline::r_encoding> maybe_audio_encoding;
    if(has_audio && !audio_codec_name.empty())
    {
        try { maybe_audio_encoding.set_value(r_pipeline::str_to_encoding(audio_codec_name)); }
        catch(const std::exception& e) { R_LOG_WARNING("Unrecognized audio codec '%s' for playback mount, proceeding without audio: %s", audio_codec_name.c_str(), e.what()); }
    }

    auto launch_str = r_stream_keeper::create_restream_launch_string(
        video_encoding,
        r_pipeline::encoding_to_pt(video_encoding),
        maybe_audio_encoding,
        (maybe_audio_encoding.is_null())?0:r_pipeline::encoding_to_pt(maybe_audio_encoding.value())
    );

    auto factory = gst_rtsp_media_factory_new();
    if(!factory)
        R_THROW(("Failed to create restream media factory!"));

    gst_rtsp_media_factory_set_launch(factory, launch_str.c_str());

    gst_rtsp_media_factory_set_shared(factory, FALSE);

    r_rtsp_auth::allow_viewer(factory);

    // The mount owns what it plays (freed with its handler), so it never points at anything that can go before it.
    g_signal_connect_data(factory, "media-configure", (GCallback)_playback_media_configure,
                          new playback_mount{top_dir, &devices, camera_id, mounts, url},
                          _free_playback_mount, (GConnectFlags)0);

    {
        std::lock_guard<std::mutex> g(_unused_lock);
        _unused(mounts)[url] = make_pair(factory, now_ms);
    }
    gst_rtsp_mount_points_add_factory(mounts, url.c_str(), factory);
    return true;
}
