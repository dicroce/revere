
// winsock2.h before anything that reaches <windows.h> (see r_storage/r_storage_file.h).
#include "r_utils/r_socket.h"
#include "r_vss/r_event_split.h"
#include "r_storage/r_write_delay.h"
#include "r_vss/r_stream_keeper.h"
#include "r_vss/r_rtsp_auth.h"
#include "r_vss/r_early_alerts.h"
#include "r_vss/r_motion_storage_sink.h"
#include "r_av/r_muxer.h"
#include "r_av/r_audio_decoder.h"
#include "r_vss/r_recording_context.h"
#include "r_vss/r_playback_restream.h"
#include "r_vss/r_storage_ops.h"
#include <filesystem>
#include "r_disco/r_substream.h"
#include "r_disco/r_record_file.h"
#include "r_vss/r_query.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_std_utils.h"
#include "r_utils/r_functional.h"
#include "r_vss/r_build_info.h"
#include "r_vss/r_plugin_installer.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_file.h"
#include "r_utils/3rdparty/json/json.h"
#include "r_utils/r_time_utils.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_time_utils.h"

#include <algorithm>
#include <cstdint>

// How long stop() waits for the sessions open on the RTSP server to end.
enum { RTSP_SESSIONS_END_MS = 5000 };

static gboolean _quit_rtsp_loop(gpointer loop)
{
    g_main_loop_quit((GMainLoop*)loop);
    return G_SOURCE_REMOVE;
}

using namespace r_vss;
using namespace r_utils;
using namespace r_utils::r_std_utils;
using namespace r_disco;
using namespace std;

// A teardown this long is stuck: warned about (again each time this much
// longer) and shown as the camera's failure. On quit, the wait for teardowns.
static const int64_t TEARDOWN_STUCK_MS = 30000;
static const int TEARDOWN_FINISH_S = 10;
// A stream quiet for this long gets a fresh start when its settings are saved, even if nothing changed: a person's way to
// get a stuck camera going, without waiting for it to be found dead.
static const int64_t SETTINGS_QUIET_MS = 10000;
// How long the keeper itself waits for a camera's files to be closed before it starts it again with new settings. Short:
// one that takes longer mustn't hold up the others, and is started in a later pass.
static const int64_t RESTART_WAIT_MS = 250;
// How long the keeper waits between two passes. While a camera is only waiting for its old recording to close, the next one
// comes sooner, so a reconnect doesn't miss 2 s of picture. Only for so long after that recording ended: one that is stuck
// mustn't keep the keeper busy.
static const int64_t PASS_EVERY_MS = 2000;
static const int64_t PASS_SOON_MS = 100;
static const int64_t PASS_SOON_FOR_MS = 5000;

static string _display_name(const r_camera& c)
{
    return !c.friendly_name.is_null() ? c.friendly_name.value() : (!c.camera_name.is_null() ? c.camera_name.value() : c.id);
}

r_stream_keeper::r_stream_keeper(r_devices& devices, r_agent& agent, const string& top_dir, int rtsp_port) :
    _devices(devices),
    _agent(agent),
    _top_dir(top_dir),
    _th(),
    _running(false),
    _streams(),
    _cmd_q(),
    _rtsp_server_th(),
    _loop(g_main_loop_new(NULL, FALSE)),
    _server(gst_rtsp_server_new()),
    // Every stream needs the RTSP credential (r_rtsp_auth.h): Digest, user
    // "revere", a password persisted in the data directory and handed out by
    // the web API to authenticated clients. Made here, before _ws, whose routes
    // take rtsp_logins() as they're added.
    _rtsp_logins([&]() {
        _rtsp_password = r_rtsp_auth::load_or_create_password(top_dir);
        _rtsp_auth = r_rtsp_auth::make_auth(_rtsp_password);
        gst_rtsp_server_set_auth(_server, _rtsp_auth);
        return std::make_unique<r_rtsp_logins>(_server, _rtsp_auth);
    }()),
    _mounts(nullptr),
    _factories(),
    _meph(_devices, _top_dir, *this),
    _motion_tee(_meph, [this](r_motion_event evt, const string& camera_id, int64_t ts) { _on_mog2_event(evt, camera_id, ts); }),
    _motionEngine(
        [this](const r_motion_work_item& item) -> std::shared_ptr<r_motion_work_context> {
            auto maybe_camera = _devices.get_camera_by_id(item.id);
            if(maybe_camera.is_null())
                R_THROW(("Motion engine unable to find camera with id: %s", item.id.c_str()));
            auto camera = maybe_camera.value();
            string path = camera.motion_detection_file_path.value();
            if(path.find('/') == string::npos && path.find('\\') == string::npos)
                path = _top_dir + PATH_SLASH + "video" + PATH_SLASH + path;
            r_motion_tuning tuning;
            if(_motion_tuning_fn)
                tuning = _motion_tuning_fn(camera.id);
            return make_shared<r_motion_work_context>(
                r_av::encoding_to_av_codec_id(item.video_codec_name),
                camera.id,
                r_pipeline::get_video_codec_extradata(item.video_codec_name, item.video_codec_parameters),
                make_unique<r_ring_storage_sink>(path, RING_MOTION_FLAG_SIZE),
                DEFAULT_MOTION_CONFIRM_FRAMES,
                tuning.min_motion_displacement,
                tuning.min_area_fraction
            );
        },
        _motion_tee
    ),
    _system_plugin_host(top_dir),
    _cloud_install([&]() {
        r_cloud_install::deps d;
        d.install_dir = _system_plugin_host.user_plugin_dir();
        d.terms_path = top_dir + PATH_SLASH + "revere_cloud_terms.json";
        d.paired = [top_dir]() { return revere_cloud_paired(top_dir); };
        d.release_build = is_release_version(revere_version());
        d.revere_version = revere_version();
        if(!d.release_build)
            d.dev_base_version = release_base_version(revere_version());
        d.install = [](const std::string& dir) { return install_revere_cloud_plugin(dir); };
        d.load = [this](const std::string& path, std::string& why) { return _system_plugin_host.load_and_start(path, why); };
        d.loaded = [this]() { return _system_plugin_host.get_loaded_plugins(); };
        d.skipped = [this]() { return _system_plugin_host.get_skipped_plugins(); };
        d.check = []() { return check_revere_cloud_update(); };
        d.other_install_running = [this]() { return _plugin_store.installing(); };
        return d;
    }()),
    _plugin_store([&]() {
        r_plugin_store::deps d;
        d.user_dir = _system_plugin_host.user_plugin_dir();
        d.terms_path = top_dir + PATH_SLASH + "plugin_terms.json";
        d.release_build = is_release_version(revere_version());
        d.revere_version = revere_version();
        if(!d.release_build)
            d.dev_base_version = release_base_version(revere_version());
        d.other_install_running = [this]() { return _cloud_install.status().state == r_cloud_state::installing; };
        d.fetch_catalog = []() { return fetch_plugin_catalog(); };
        d.install = [](const r_catalog_entry& entry, const std::string& release, const std::string& dir) {
            return install_catalog_plugin(entry, release, dir);
        };
        d.load = [this](const std::string& path, std::string& why) { return _system_plugin_host.load_and_start(path, why); };
        d.loaded = [this]() { return _system_plugin_host.get_loaded_plugins(); };
        d.skipped = [this]() { return _system_plugin_host.get_skipped_plugins(); };
        d.can_remove = [this](const std::string& name) { return _system_plugin_host.can_uninstall(name); };
        d.mark_remove = [this](const std::string& name, std::string& why, const r_uninstall_mark& mark) {
            return _system_plugin_host.mark_for_uninstall(name, why, mark);
        };
        // Revere Cloud's earlier install kept its accepted terms in revere_cloud_terms.json: the version of its terms
        // that the catalog's entry numbers 1 (scripts/release/plugin_catalog_entries.json).
        d.legacy_terms = [top_dir](const std::string& id) -> uint32_t {
            if(id != REVERE_CLOUD_CATALOG_ID)
                return 0;
            try
            {
                auto path = top_dir + PATH_SLASH + "revere_cloud_terms.json";
                if(!r_fs::file_exists(path))
                    return 0;
                auto bytes = r_fs::read_file(path);
                auto j = nlohmann::json::parse(std::string(bytes.begin(), bytes.end()), nullptr, false);
                if(j.is_object() && j.contains("version") && j["version"].is_string() && j["version"].get<std::string>() == REVERE_CLOUD_TERMS_VERSION)
                    return 1;
            }
            catch(...)
            {
            }
            return 0;
        };
        d.asks_for_more = [this](const r_catalog_entry& entry, const std::string& release) {
            return catalog_update_asks_for_more(entry, release, _system_plugin_host.get_skipped_plugins(), _system_plugin_host.user_plugin_dir(),
                                                [](const std::string& url, size_t max_bytes) { return http_get(url, max_bytes); },
                                                trusted_plugin_keys(), plugin_platform(), plugin_arch());
        };
        d.plugin_version = [this](const std::string& name) { return _system_plugin_host.get_plugin_version(name); };
        d.is_enabled = [this](const std::string& name) { return _system_plugin_host.is_plugin_enabled(name); };
        d.set_enabled = [this](const std::string& name, bool enabled) { _system_plugin_host.set_plugin_enabled(name, enabled); };
        return d;
    }()),
    _keep_awake(top_dir),
    _ws(top_dir, _devices, _agent, *this),
    _prune(_top_dir, _devices)
{
    _meph.register_detection_consumer(&r_stream_keeper::_on_detection_bus, this);

    // The cloud's last word on each camera's audio, before any camera starts (none saved: all recorded).
    _audio_policy = load_audio_policy(top_dir);

    auto video_path = top_dir + PATH_SLASH + "video";

    if(!r_fs::file_exists(video_path))
        r_fs::mkdir(video_path);

    gst_rtsp_server_set_address(_server, "0.0.0.0");

    gst_rtsp_server_set_service(_server, to_string(rtsp_port).c_str());

    _mounts = gst_rtsp_server_get_mount_points(_server);

    // A person on a camera's first significant key frame starts its event at
    // once, rather than after MOG2's confirmation (see r_motion_engine).
    _motionEngine.set_probe([this](const string& camera_id, int64_t ts, const vector<uint8_t>& frame, uint16_t w, uint16_t h,
                                   const motion_region& bbox, const vector<motion_region>& regions) {
        vector<r_detection> found;
        if(!_meph.detect_objects(camera_id, ts, frame, w, h, found))
            return false;
        vector<r_probe_detection> dets;
        for(const auto& d : found)
            dets.push_back({d.class_name, d.confidence, {d.x1, d.y1, d.x2, d.y2}});
        if(!probe_confirms(dets, bbox, regions))
            return false;
        R_LOG_INFO("motion probe[%s]: a person on its first significant key frame; event started without waiting for %d",
                   _camera_name(camera_id).c_str(), (int)DEFAULT_MOTION_CONFIRM_FRAMES);
        return true;
    });

    // Revere's own pressure (r_pressure.h): what it pulls each 2 s, and what the motion engine tells it. Plugins read it
    // with get_pressure(). The hardware encoder sessions have no source yet (that signal stays unknown).
    {
        r_pressure_sources sources;
        sources.cpu_ticks = [](r_cpu_ticks& t) { return read_cpu_ticks(t); };
        sources.take_write_delay_max = []() { return r_storage::take_write_delay_max(); };
        sources.motion_queue_size = [this]() { return _motionEngine.get_queue_size(); };
        sources.camera_flagged_lagging = [this]() {
            std::lock_guard<std::mutex> g(_status_cache_mutex);
            for(const auto& s : _status_cache)
                if(s.falling_behind)
                    return true;
            return false;
        };
        _pressure = std::make_unique<r_pressure_monitor>(std::move(sources));
        _motionEngine.set_pressure(_pressure.get());
        // On unless it was turned off (r_pressure.h). start() starts the sampling.
        _pressure_enabled = load_pressure_enabled(top_dir);
    }
    _motionEngine.start();
    _system_plugin_host.connect_detection_bus(_meph);
    // Plugins may talk to doorbells (r_system_plugin.h's talk functions).
    _talk = std::make_unique<r_talk_manager>(
        // Neither opened nor asked while another device has the camera's address.
        [this](const string& camera_id) { return _devices.get_camera_to_contact(camera_id); },
        // Only the cameras assigned here are asked: a discovered one nobody added isn't streaming, and may not answer.
        [this]() { return _devices.get_assigned_cameras_to_contact(); });
    // Whether each camera can talk is asked once, when it's paired, and kept with it (cameras.db's camera_talk).
    _talk->set_store([this]() { return _devices.get_talk_capabilities(); },
                     [this](const string& id, const r_disco::r_camera_talk& t) { _devices.set_talk_capability(id, t); });
    _system_plugin_host.set_talk_manager(_talk.get());
    // Plugins may read cameras' frames (r_system_plugin.h): from the cameras recording here.
    _system_plugin_host.set_frame_source(&_frame_feeds, [this](const string& camera_id) {
        std::lock_guard<std::mutex> lock(_streams_mutex);
        return _streams.find(camera_id) != _streams.end();
    });
    // A change to a camera's plugin setting names one of revere's cameras (change_plugin_setup).
    _system_plugin_host.set_camera_lookup([this](const string& camera_id) { return !_devices.get_camera_by_id(camera_id).is_null(); });
    // After the frame source: a plugin's table is made once, by whichever comes first, and the frame source goes in it then.
    _system_plugin_host.set_pressure_source([this]() { return pressure_json(); });
    _system_plugin_host.start_all();

    // No Revere Cloud running: a computer that has left the cloud manages its own audio policy again, with the same
    // values (r_audio_policy.h).
    {
        bool cloud = false;
        for(auto& name : _system_plugin_host.get_loaded_plugins())
            if(is_cloud_plugin_name(name) && _system_plugin_host.is_plugin_enabled(name))
                cloud = true;
        auto was = audio_policy();
        if(was.cloud_managed && !cloud)
        {
            R_LOG_INFO("Audio: Revere Cloud isn't running, so this computer manages its audio policy again");
            set_audio_policy(audio_policy_at_startup(was, cloud));
        }
    }

    // A plugin built for an older revere that the catalog has an update for is updated now, in the background.
    // Started before the check below, so there is no moment when the check has found Revere Cloud's update and
    // the UIs can't yet tell that it is being installed for them (get_cloud_install_status()).
    _plugin_store.auto_update();
    // A Revere Cloud built for an older revere wasn't loaded: see whether this
    // release has its update, so the UIs can offer it if it doesn't update by itself.
    _cloud_install.check_for_update();
}

r_stream_keeper::~r_stream_keeper() noexcept
{
    if(_running)
        stop();
    // Its rings reach the plugins and storage: it goes before they do.
    _set_mail_rings(nullptr, string());

    _system_plugin_host.stop_all();
    // After the plugins (they read it) and before the engine it reads.
    if(_pressure)
        _pressure->stop();
    _motionEngine.stop();

    // Clear the streams map BEFORE destroying server objects
    // This ensures recording contexts are destroyed while server is still valid
    {
        std::lock_guard<std::mutex> lock(_streams_mutex);
        _streams.clear();
        _md_writers.clear();
    }
    // Every subscription ends, and is waited for, while what its transitions reach is still here.
    _camera_events.clear();
    for(auto& f : _events_reaping)
        f.wait();
    _events_reaping.clear();

    for(auto f : _factories)
        g_object_unref(f);

    if(_mounts)
    {
        g_object_unref(_mounts);
        _mounts = nullptr;
    }

    // Before the server and the auth it works on.
    _rtsp_logins.reset();

    if(_server)
    {
        g_object_unref(_server);
        _server = nullptr;
    }

    if(_rtsp_auth)
    {
        g_object_unref(_rtsp_auth);
        _rtsp_auth = nullptr;
    }

    if(_loop)
        g_main_loop_unref(_loop);
}

void r_stream_keeper::set_motion_tuning_fn(r_motion_tuning_fn fn)
{
    _motion_tuning_fn = std::move(fn);
}

void r_stream_keeper::set_system_plugin_api_result_cb(std::function<void(const std::string&, const std::string&)> fn)
{
    _system_plugin_host.set_api_result_fn(std::move(fn));
}

r_nullable<r_disco::r_camera> r_stream_keeper::_stream_camera(const string& camera_id)
{
    r_nullable<r_disco::r_camera> camera;
    std::lock_guard<std::mutex> lock(_streams_mutex);
    auto it = _streams.find(camera_id);
    if(it != _streams.end())
        camera.set_value(it->second->camera());
    return camera;
}

string r_stream_keeper::pressure_json() const
{
    // Off: no pressure (get_pressure returns -1 for an empty answer).
    if(!_pressure || !_pressure_enabled)
        return string();
    return _pressure->json(chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now().time_since_epoch()).count());
}

nlohmann::json r_stream_keeper::camera_reboot_state(const string& camera_id) const
{
    return _ws.reboot_keeper().state(camera_id);
}

reboot_reply r_stream_keeper::camera_reboot_request(const string& body)
{
    return _ws.reboot_keeper().request(body);
}

void r_stream_keeper::set_pressure_enabled(bool enabled)
{
    std::lock_guard<std::mutex> g(_pressure_switch_lock);
    // Saved even if it changes nothing: somebody chose it, and it has to outlast another default.
    save_pressure_enabled(_top_dir, enabled);
    if(enabled == _pressure_enabled)
        return;
    _pressure_enabled = enabled;
    if(_pressure && _pressure_may_run)
    {
        if(enabled)
            _pressure->start();
        else
            _pressure->stop();
    }
    R_LOG_INFO("Pressure: %s", enabled ? "on: revere measures its own load for plugins and /system_load" : "off: nothing samples the CPU");
}

void r_stream_keeper::start()
{
    if(_running)
        R_THROW(("Stream keeper already started!"));

    if((avcodec_version() >> 16) != LIBAVCODEC_VERSION_MAJOR)
        R_LOG_ERROR("FFmpeg: built for libavcodec %d, but running with %u; pictures and exports can fail or crash", LIBAVCODEC_VERSION_MAJOR, avcodec_version() >> 16);

    _running = true;
    _stopping = false;

    {
        std::lock_guard<std::mutex> g(_pressure_switch_lock);
        _pressure_may_run = true;
        if(_pressure && _pressure_enabled)
            _pressure->start();
    }

    g_signal_connect(
        _server,
        "client-connected",
        (GCallback)_client_connected_cbs,
        this
    );

    _rtsp_server_th = thread(&r_stream_keeper::_rtsp_server_entry_point, this);

    // Which cameras can talk (doorbells, and cameras with a speaker): asked in the background.
    _talk->start();

    // Each recording camera's thumbnail strip: a small picture every 20 s from the newest key frame its stream
    // delivered, so a timeline's pictures are read and not decoded (r_thumb_maker.h).
    {
        r_thumb_maker_deps deps;
        // The cameras are the streams' own records of them, not read from the cameras database: this is asked every
        // tick, and each read of that database opens and closes it (its shared-memory file is made and deleted, 32 KB
        // of writes a time). A camera whose recording moves has its stream started again, with the new record.
        deps.cameras = [this]() {
            vector<r_thumb_camera> out;
            std::lock_guard<std::mutex> lock(_streams_mutex);
            for(const auto& s : _streams)
            {
                const auto camera = s.second->camera();
                if(camera.record_file_path.is_null())
                    continue;
                out.push_back({s.first, storage_path(_top_dir, camera.record_file_path.value())});
            }
            return out;
        };
        deps.key_frame = [this](const string& camera_id) {
            std::shared_ptr<r_recording_context> rc;
            {
                std::lock_guard<std::mutex> lock(_streams_mutex);
                auto it = _streams.find(camera_id);
                if(it != _streams.end())
                    rc = it->second;
            }
            return rc ? rc->latest_key_frame() : r_nullable<r_live_key_frame>();
        };
        deps.encode = [](const r_live_key_frame& kf) {
            return encode_key_frame_webp(kf.codec_name, kf.codec_parameters, kf.data, r_storage::THUMB_WIDTH, r_storage::THUMB_WIDTH,
                                         r_storage::THUMB_WEBP_QUALITY, r_storage::THUMB_WEBP_EFFORT);
        };
        // The recording a strip is sized from: its file's size, and the span of video in it.
        deps.recording = [this](const string& camera_id) -> r_thumb_recording {
            r_thumb_recording out;
            const auto maybe_camera = _stream_camera(camera_id);
            if(maybe_camera.is_null())
                return out;
            const auto& camera = maybe_camera.value();
            if(camera.record_file_path.is_null() || camera.n_record_file_blocks.is_null() || camera.record_file_block_size.is_null())
                return out;
            const int64_t bytes = camera.n_record_file_blocks.value() * camera.record_file_block_size.value();
            out.file_bytes = bytes > 0 ? (uint64_t)bytes : 0;
            try
            {
                r_storage::r_storage_file_reader reader(storage_path(_top_dir, camera.record_file_path.value()));
                auto first = reader.first_ts();
                auto last = reader.last_ts();
                if(!first.is_null() && !last.is_null())
                {
                    out.oldest_ms = first.value();
                    out.newest_ms = last.value();
                }
            }
            catch(const std::exception&)
            {
                // No recording to read yet: nothing is known of its span.
            }
            return out;
        };
        deps.bitrate = [this](const string& camera_id) -> int64_t {
            std::shared_ptr<r_recording_context> rc;
            {
                std::lock_guard<std::mutex> lock(_streams_mutex);
                auto it = _streams.find(camera_id);
                if(it != _streams.end())
                    rc = it->second;
            }
            return rc ? (int64_t)rc->bytes_per_second() : 0;
        };
        deps.disk = [](const string& path, uint64_t& size, uint64_t& free) {
            auto slash = path.find_last_of("/\\");
            r_fs::get_fs_usage(slash == string::npos ? string(".") : path.substr(0, slash), size, free);
        };
        deps.now_ms = []() {
            return (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        };
        _thumb_maker = make_unique<r_thumb_maker>(std::move(deps));
        _thumb_maker->start();
    }

    // Each motion-detecting camera's event pictures: the frames its motion and object detection decoded anyway, kept
    // at 640 px so a picture asked for at one of those times is read and not decoded again (r_event_pictures.h).
    {
        r_event_picture_deps deps;
        // Asked for every frame and picture, so from the streams' own records of their cameras, as the strip maker's.
        deps.record_file_path = [this](const string& camera_id) -> string {
            const auto camera = _stream_camera(camera_id);
            if(camera.is_null() || camera.value().record_file_path.is_null())
                return string();
            return storage_path(_top_dir, camera.value().record_file_path.value());
        };
        deps.days = [this](const string& camera_id) { return _thumb_maker ? _thumb_maker->recording_days(camera_id) : 0.0; };
        // The recording's picture size, also for a camera whose motion is found in its smaller stream: a picture kept
        // from that stream must not pass for one as large as the recording gives.
        deps.source_size = [this](const string& camera_id) -> std::pair<uint16_t, uint16_t> {
            r_nullable<r_disco::r_camera> camera;
            {
                std::lock_guard<std::mutex> lock(_streams_mutex);
                auto it = _streams.find(camera_id);
                if(it != _streams.end())
                    camera.set_value(it->second->camera());
            }
            if(camera.is_null())
                return {0, 0};
            return r_disco::recorded_picture_size(camera.value());
        };
        deps.key_frame_picture = [this](const string& camera_id, int64_t newer_than_ms, int64_t& ts_ms, vector<uint8_t>& image) {
            std::shared_ptr<r_recording_context> rc;
            {
                std::lock_guard<std::mutex> lock(_streams_mutex);
                auto it = _streams.find(camera_id);
                if(it != _streams.end())
                    rc = it->second;
            }
            auto kf = rc ? rc->latest_key_frame() : r_nullable<r_live_key_frame>();
            rc.reset();   // not held while the picture is made: a stream that ends meanwhile closes at once
            if(kf.is_null() || kf.value().data.empty())
                return false;
            ts_ms = kf.value().ts;
            if(ts_ms <= newer_than_ms)
                return false;
            image = encode_key_frame_webp(kf.value().codec_name, kf.value().codec_parameters, kf.value().data,
                                          r_storage::THUMB_EVENT_WIDTH, r_storage::THUMB_EVENT_WIDTH,
                                          r_storage::THUMB_EVENT_WEBP_QUALITY, r_storage::THUMB_WEBP_EFFORT);
            return !image.empty();
        };
        deps.encode = [](const uint8_t* rgb, uint16_t w, uint16_t h) { return rgb_to_webp(rgb, w, h); };
        deps.disk = [](const string& path, uint64_t& size, uint64_t& free) {
            auto slash = path.find_last_of("/\\");
            r_fs::get_fs_usage(slash == string::npos ? string(".") : path.substr(0, slash), size, free);
        };
        deps.now_ms = []() {
            return (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        };
        _event_pictures = make_unique<r_event_picture_keeper>(std::move(deps));
        _event_pictures->start();
        _motion_tee.set_pictures(_event_pictures.get());
    }

    // Each event's best frames at full size, once something asks for them (set_best_frames).
    {
        r_best_frame_deps deps;
        deps.keep = [this](const string& camera_id, const r_best_frame& frame) { return _keep_best_frame(camera_id, frame); };
        _best_frames = make_unique<r_best_frame_keeper>(std::move(deps));
    }

    if(_meph.has_object_detector())
    {
        // Tier 3's parked cars, learnt before a restart.
        try
        {
            auto path = _pass_anchors_path();
            if(r_fs::file_exists(path))
            {
                auto bytes = r_fs::read_file(path);
                _pass_anchors.from_json(string(bytes.begin(), bytes.end()));
            }
        }
        catch(const exception& e)
        {
            R_LOG_ERROR("detection pass: couldn't read its static anchors: %s", e.what());
        }

        auto pass = make_unique<r_detection_pass>(
            [this](const string& camera_id, int64_t) -> r_nullable<r_letterboxed_frame> {
                std::shared_ptr<r_recording_context> rc;
                {
                    std::lock_guard<std::mutex> lock(_streams_mutex);
                    auto it = _streams.find(camera_id);
                    if(it != _streams.end())
                        rc = it->second;
                }
                r_nullable<r_letterboxed_frame> out;
                if(!rc)
                    return out;
                auto kf = rc->latest_key_frame();
                rc.reset();   // as above
                if(kf.is_null())
                    return out;
                auto frame = decode_letterboxed_key_frame(kf.value().codec_name, kf.value().codec_parameters, kf.value().data, 640, _best_frame_edge(camera_id));
                frame.ts = kf.value().ts;
                out.set_value(std::move(frame));
                return out;
            },
            [this](const string& camera_id, int64_t ts) -> r_nullable<r_letterboxed_frame> {
                r_nullable<r_letterboxed_frame> out;
                out.set_value(query_get_letterboxed_key_frame(_top_dir, _devices, camera_id, r_time_utils::epoch_millis_to_tp(ts), 640, _best_frame_edge(camera_id)));
                return out;
            },
            [this](const string& camera_id, const r_letterboxed_frame& frame, vector<r_detection>& out) {
                // A frame decoded for this look: its picture is kept too.
                if(_event_pictures)
                    _event_pictures->offer(camera_id, frame.ts, frame.rgb, frame.size, event_frame_look);
                const auto looked = _meph.detect_objects(camera_id, frame.ts, frame.rgb, frame.size, frame.size, out);
                // A frame something was found in may be one of its event's best: its larger picture is made into a
                // JPEG only if it is (r_best_frames.h).
                if(_best_frames && frame.large && !out.empty())
                    _best_frames->looked(camera_id, frame.ts, frame_score(out), [&frame]() {
                        return yuvj420p_to_jpg(frame.large->data(), frame.large->size(), frame.large_w, frame.large_h);
                    }, frame_confidence(out), frame_kinds(out));
                return looked;
            },
            [this](const string& camera_id) -> string { return _camera_name(camera_id); },
            [this](const string& camera_id, const vector<r_detection>& detections, const vector<r_detection>& frame) { _pass_found(camera_id, detections, frame); },
            [this](const r_detection_session& session) { _pass_session(session); });
        pass->start();
        std::lock_guard<std::mutex> g(_detection_pass_lock);
        _detection_pass = std::move(pass);
    }
    else
    {
        // Tier 3 relies on it: without one, those cameras' motion is kept but
        // nothing in it is detected. A plugin that failed to load says why above.
        R_LOG_WARNING("No object detection plugin is loaded: cameras on motion tier 3 will get no detections, only their own motion.");
    }

    _th = thread(&r_stream_keeper::_entry_point, this);

    _prune.start();

    _keep_awake.start();
}

bool r_stream_keeper::stop()
{
    if(!_running)
        R_THROW(("Cannot stop stream keeper if its not running!"));

    // Recording is stopping: let the computer sleep again.
    _keep_awake.stop();

    // The keeper's thread runs on a while yet: it neither reaps the streams
    // stopped below as dead nor starts them again.
    _stopping = true;

    // The cameras first, all at once: their event subscriptions (asking doesn't
    // wait) and their RTSP sessions, each with a TEARDOWN. A quit that runs
    // long is killed (revere --quit gives it 10 s), and a camera left holding
    // a session it was never told to end can refuse new ones until it's power
    // cycled; nothing later in the shutdown is worth more than these.
    {
        std::lock_guard<std::mutex> lock(_streams_mutex);
        std::vector<std::thread> stopping;
        stopping.reserve(_streams.size());
        for(auto& s : _streams)
        {
            auto rc = s.second;
            // A throw here would end the process (std::terminate) mid-shutdown.
            stopping.emplace_back([rc](){
                try { rc->stop(); }
                catch(const std::exception& e) { R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__); }
                catch(...) { R_LOG_ERROR("Unknown exception stopping a camera's stream"); }
            });
        }
        for(auto& t : stopping)
            t.join();
    }
    // Their event subscriptions too: asked, not waited for (the destructor does).
    _camera_events.request_stop_all();
    // No more rings by email: before the plugins that hear them stop.
    _set_mail_rings(nullptr, string());

    R_LOG_INFO("Stopping prune...");
    _prune.stop();
    R_LOG_INFO("Prune stopped");

    // Stop system plugins BEFORE the web server. The cloud plugin's export
    // thread makes loopback HTTP requests to the web server (e.g. /transcode);
    // if the web server is torn down first, an in-flight request has nothing to
    // answer it and blocks for the full media read timeout (120s), wedging
    // shutdown. Stopping the plugins first lets that export drain (or bail on
    // its _running flag) while the server is still up.
    R_LOG_INFO("Stopping system plugins...");
    _system_plugin_host.stop_all();
    R_LOG_INFO("System plugins stopped");
    // Talks no plugin can close any more, and the asking.
    _talk->stop();

    // The thumbnail strips: its thread reads the streams' key frames, so before they go.
    if(_thumb_maker)
        _thumb_maker->stop();
    // And the event pictures: no more frames are offered, and what waits is written.
    _motion_tee.set_pictures(nullptr);
    if(_event_pictures)
        _event_pictures->stop();

    // Now stop the web server so no new HTTP requests are handled.
    R_LOG_INFO("Stopping web server...");
    _ws.stop();
    R_LOG_INFO("Web server stopped");

    // Before the plugins it calls for detection.
    {
        std::lock_guard<std::mutex> g(_detection_pass_lock);
        if(_detection_pass)
        {
            R_LOG_INFO("Stopping detection pass...");
            _detection_pass->stop();
            R_LOG_INFO("Detection pass stopped");
        }
    }

    R_LOG_INFO("Stopping motion engine...");
    _motionEngine.stop();
    R_LOG_INFO("Motion engine stopped");

    // Stop motion event plugins AFTER motion engine (no more events will be posted)
    // but BEFORE we quit the main loop (plugins may need GStreamer resources)
    R_LOG_INFO("Stopping motion event plugins...");
    _meph.stop();
    R_LOG_INFO("Motion event plugins stopped");

    _running = false;
    // The keeper thread waits up to 2 s for a command between passes: wake it, so the join below doesn't wait that out.
    _cmd_q.wake();

    R_LOG_INFO("Quitting main loop...");
    g_main_loop_quit(_loop);
    R_LOG_INFO("Main loop quit");

    R_LOG_INFO("Joining stream keeper thread...");
    _th.join();
    R_LOG_INFO("Stream keeper thread joined");

    // Substream recorders (keeper thread only, and it's joined): stopped before the recordings they follow.
    _substreams.clear();

    // What is still open on the RTSP server ends while its loop runs to end it. A playback session left open when the
    // loop stops is never closed, and its reader went on reading storage through the devices while they were freed.
    // The wait is bounded: a reader that won't end is logged and left, and never holds the stop up.
    if(_server && GST_IS_RTSP_SERVER(_server))
    {
        R_LOG_INFO("Ending rtsp sessions...");
        if(end_rtsp_sessions(_server, RTSP_SESSIONS_END_MS))
            R_LOG_INFO("Rtsp sessions ended");
        else
            R_LOG_ERROR("%u playback session(s) still open after %d ms; stopping without them", (unsigned)playback_sessions_alive(), (int)RTSP_SESSIONS_END_MS);
    }

    // Wake the RTSP server's blocking loop (it has no timer to notice _running by itself).
    {
        std::lock_guard<std::mutex> g(_rtsp_loop_mutex);
        if(_rtsp_loop)
            g_main_context_invoke(_rtsp_context, _quit_rtsp_loop, _rtsp_loop);
    }

    R_LOG_INFO("Joining rtsp server thread...");
    _rtsp_server_th.join();
    R_LOG_INFO("Rtsp server thread joined");

    // The contexts still recording go the way removed ones do, and the wait for
    // them all is bounded: one stuck teardown is logged and left, not waited on
    // forever (r_teardown_queue).
    {
        std::lock_guard<std::mutex> lock(_streams_mutex);
        for(auto& s : _streams)
            _teardowns.push(s.first, _display_name(s.second->camera()), s.second);
        _streams.clear();
        _md_writers.clear();
    }
    R_LOG_INFO("Waiting for camera teardowns...");
    if(!_teardowns.finish(std::chrono::seconds(TEARDOWN_FINISH_S)))
        return false;   // the caller exits without freeing more under it
    R_LOG_INFO("Camera teardowns finished");

    R_LOG_INFO("Stopping system plugins...");
    _system_plugin_host.stop_all();
    R_LOG_INFO("System plugins stopped");
    // Talks no plugin can close any more, and the asking.
    _talk->stop();
    return true;
}

void r_stream_keeper::_warn_stuck_teardowns()
{
    auto stuck = _teardowns.stuck(TEARDOWN_STUCK_MS);
    std::map<std::string, int64_t> now_stuck;
    for(auto& t : stuck)
    {
        auto step = t.ms / TEARDOWN_STUCK_MS;
        now_stuck[t.key] = step;
        auto it = _stuck_warned.find(t.key);
        if(it != _stuck_warned.end() && it->second >= step)
            continue;
        if(t.started)
            R_LOG_WARNING("teardown %s (%s) hasn't finished after %lld s; the camera won't record until it does "
                          "(the last \"teardown %s: ...\" line names the step it is stuck in)",
                          t.key.c_str(), t.name.c_str(), (long long)(t.ms / 1000), t.key.substr(0, 8).c_str());
        else
            R_LOG_WARNING("teardown %s (%s) has waited %lld s behind other cameras' stuck teardowns; the camera won't record until it runs",
                          t.key.c_str(), t.name.c_str(), (long long)(t.ms / 1000));
    }
    _stuck_warned = std::move(now_stuck);
}

vector<r_stream_status> r_stream_keeper::fetch_stream_status()
{
    std::lock_guard<std::mutex> lock(_status_cache_mutex);
    return _status_cache;
}

void r_stream_keeper::_update_status_cache()
{
    // Fetch stream status with proper locking (thread safety fix)
    std::vector<r_stream_status> status;
    {
        std::lock_guard<std::mutex> lock(_streams_mutex);
        status = _fetch_stream_status();
    }

    // Check for motion engine overflow
    size_t motion_dropped = _motionEngine.get_and_reset_dropped_count();
    if(motion_dropped > 0)
    {
        _total_motion_dropped += motion_dropped;
        _current_overflow_flags |= r_overflow_type::motion_detection;
        if(_pressure)
            _pressure->note_motion_dropped(motion_dropped, chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now().time_since_epoch()).count());
    }

    // Check for live restreaming overflow
    size_t restream_dropped = 0;
    {
        lock_guard<mutex> g(_live_restreaming_states_lok);
        for(auto& lrs_pair : _live_restreaming_states)
        {
            auto& lrs = lrs_pair.second;
            auto v = lrs->video_samples.dropped_count();
            auto a = lrs->audio_samples.dropped_count();
            lrs->video_samples.reset_dropped_count();
            lrs->audio_samples.reset_dropped_count();
            restream_dropped += v + a;
            if(v > 0 || a > 0)
            {
                if(_restream_overflow_since_log.empty())
                    _restream_overflow_window_start = chrono::steady_clock::now();
                auto& o = _restream_overflow_since_log[lrs->session_id];
                o.camera = lrs->camera_name;
                o.session = lrs->session_id;
                o.video_dropped += v;
                o.audio_dropped += a;
            }
        }
    }
    if(restream_dropped > 0)
    {
        _total_restream_dropped += restream_dropped;
        _current_overflow_flags |= r_overflow_type::live_restream;
    }

    auto now = chrono::steady_clock::now();

    // Track when overflow last occurred
    if(motion_dropped > 0 || restream_dropped > 0)
    {
        _last_overflow_time = now;
    }

    // Clear overflow flags after 60 seconds of no overflow
    if(_current_overflow_flags != r_overflow_type::none &&
       chrono::duration_cast<chrono::seconds>(now - _last_overflow_time).count() >= 60)
    {
        _current_overflow_flags = r_overflow_type::none;
        _total_motion_dropped = 0;
        _total_restream_dropped = 0;
    }

    // Log overflow warnings periodically (max once per 30 seconds)
    if(_current_overflow_flags != r_overflow_type::none &&
       chrono::duration_cast<chrono::seconds>(now - _last_overflow_log_time).count() >= 30)
    {
        _last_overflow_log_time = now;

        if(has_overflow(_current_overflow_flags, r_overflow_type::motion_detection))
        {
            R_LOG_WARNING("Motion detection queue overflow: %zu frames dropped (queue size: %zu/%d). System may be under heavy load.",
                         _total_motion_dropped, _motionEngine.get_queue_size(), MOTION_ENGINE_MAX_QUEUE_SIZE);
        }
        if(!_restream_overflow_since_log.empty())
        {
            // Per session and track, so the log says which viewer of which
            // camera fell behind (or isn't reading a track) and by how much.
            vector<restream_overflow> sessions;
            for(const auto& o : _restream_overflow_since_log)
                sessions.push_back(o.second);
            auto line = format_restream_overflow(sessions, (int)chrono::duration_cast<chrono::seconds>(now - _restream_overflow_window_start).count());
            if(!line.empty())
                R_LOG_WARNING("%s", line.c_str());
            _restream_overflow_since_log.clear();
        }
    }

    // Add overflow info to the status
    for(auto& s : status)
    {
        s.overflow_flags = _current_overflow_flags;
        s.dropped_frames = _total_motion_dropped + _total_restream_dropped;
    }

    _publish_camera_states(status);

    std::lock_guard<std::mutex> lock(_status_cache_mutex);
    _status_cache = std::move(status);
}

// Tells the system plugins each camera's receiving_video and stream_failed (the values /cameras reports) the first
// time a camera is seen and whenever either changes.
void r_stream_keeper::_publish_camera_states(const vector<r_stream_status>& status)
{
    set<string> present;
    for(const auto& s : status)
    {
        const auto& id = s.camera.id;
        if(id.empty())
            continue;
        present.insert(id);
        const pair<bool, bool> now(s.receiving_video, s.failed);
        auto it = _published_camera_states.find(id);
        if(it != _published_camera_states.end() && it->second == now)
            continue;
        _published_camera_states[id] = now;
        _system_plugin_host.notify_camera_state(id, now.first, now.second);
    }
    for(auto it = _published_camera_states.begin(); it != _published_camera_states.end();)
    {
        if(present.count(it->first) == 0)
        {
            _system_plugin_host.forget_camera_state(it->first);
            it = _published_camera_states.erase(it);
        }
        else
            ++it;
    }
}

void r_stream_keeper::notify_motion(const string& camera_id, bool started, int64_t ts_ms, bool take_picture)
{
    _system_plugin_host.notify_motion(camera_id, started, ts_ms);
    // A camera whose motion and classes are all its own has no frame decoded for them: its event's first and last
    // pictures are made on purpose. (Tier 3's are the frames object detection looks at.)
    if(take_picture && _event_pictures)
        _event_pictures->take(camera_id, ts_ms, started ? event_frame_start : event_frame_end);
}

vector<r_cameras::r_camera_span> r_stream_keeper::camera_spans(const string& camera_id, int64_t since_ms)
{
    // The camera's subscription's, kept across reconnects: spans from before the stream last restarted are still there.
    return _camera_events.spans(camera_id, since_ms);
}

static int64_t _epoch_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

void r_stream_keeper::camera_events_detach(const string& camera_id, const r_recording_context* rc)
{
    _camera_events.detach(camera_id, rc);
}

void r_stream_keeper::_reap_events(vector<r_camera_events_keeper::events_ptr> events)
{
    // The ones done since the last call are let go.
    for(auto it = _events_reaping.begin(); it != _events_reaping.end();)
        it = it->wait_for(std::chrono::seconds(0)) == std::future_status::ready ? _events_reaping.erase(it) : std::next(it);
    if(events.empty())
        return;
    auto shared = std::make_shared<vector<r_camera_events_keeper::events_ptr>>(std::move(events));
    _events_reaping.push_back(std::async(std::launch::async, [shared]() { shared->clear(); }));
}

void r_stream_keeper::_settle_camera_events()
{
    vector<string> drops;
    vector<r_camera> ensures;
    vector<std::weak_ptr<r_recording_context>> attaches;
    {
        std::lock_guard<std::mutex> lock(_streams_mutex);
        drops.swap(_events_to_drop);
        ensures.swap(_events_to_ensure);
        attaches.swap(_events_to_attach);
    }
    vector<r_camera_events_keeper::events_ptr> ended;
    for(auto& id : drops)
        if(auto e = _camera_events.drop(id))
            ended.push_back(std::move(e));
    // Out of _streams_mutex: replacing a subscription calls the context it was attached to.
    for(auto& camera : ensures)
        for(auto& e : _camera_events.ensure(camera))
            ended.push_back(std::move(e));
    _reap_events(std::move(ended));
    for(auto& w : attaches)
    {
        // Held while it attaches: it can't go away under us. Once attached, its destructor detaches it first.
        auto rc = w.lock();
        if(!rc)
            continue;
        auto* p = rc.get();
        _camera_events.attach(p->camera().id, p, [p](const r_cameras::r_camera_transition& t) { p->on_camera_transition(t); });
    }
}

void r_stream_keeper::camera_transition(const string& camera_id, const r_cameras::r_camera_transition& t)
{
    auto now = _epoch_ms();

    // A doorbell's press rings whatever the camera's tier and motion detection setting.
    if(t.what == "visitor" && t.active)
        _doorbell_press(camera_id, now);
    int tier;
    {
        std::lock_guard<std::mutex> g(_tier_lock);
        if(t.what == "motion")
            _tiers.camera_motion(camera_id, t.active, now);
        else
            _tiers.camera_class(camera_id, t.what, t.active, now);
        tier = _tiers.tier(camera_id);
    }

    // Tier 2: the camera's own classes are the result; no YOLO.
    if(tier == motion_tier_2)
    {
        if(t.what != "motion")
            _camera_class_output(camera_id, t, now);
        return;
    }

    // Only tier 3 runs the detection pass. Tier 1 has the YOLO motion plugin
    // on MOG2's events; running the pass there too would be YOLO twice.
    if(tier != motion_tier_3)
        return;

    bool warn = false;
    {
        std::lock_guard<std::mutex> g(_detection_pass_lock);
        if(_detection_pass)
        {
            if(t.what == "motion")
                _detection_pass->motion(camera_id, t.source, t.active);
            else if(t.active)
                _detection_pass->camera_class(camera_id, t.what);
            return;
        }
        warn = _no_detector_logged.insert(camera_id).second;
    }
    // Once per camera, so it's in the log next to the camera's motion.
    if(warn)
        R_LOG_WARNING("motion tier [%s]: tier 3, but no object detection plugin is loaded, so its motion gets no detections", _camera_name(camera_id).c_str());
}

int r_stream_keeper::motion_tier(const string& camera_id)
{
    std::lock_guard<std::mutex> g(_tier_lock);
    return _tiers.tier(camera_id);
}

r_tier_status r_stream_keeper::motion_tier_status(const string& camera_id) const
{
    r_tier_status status;
    {
        std::lock_guard<std::mutex> g(_tier_lock);
        status = _tiers.status(camera_id);
    }
    std::lock_guard<std::mutex> g(_detection_pass_lock);
    return _detection_pass ? status : tier_status_without_detector(status);
}

string r_stream_keeper::_camera_name(const string& camera_id)
{
    auto c = _devices.get_camera_by_id(camera_id);
    return (!c.is_null() && !c.value().friendly_name.is_null()) ? c.value().friendly_name.value() : camera_id;
}

bool r_stream_keeper::_motion_detection_on(const string& camera_id)
{
    auto c = _devices.get_camera_by_id(camera_id);
    return !c.is_null() && !c.value().do_motion_detection.is_null() && c.value().do_motion_detection.value();
}

void r_stream_keeper::_on_mog2_event(r_motion_event evt, const string& camera_id, int64_t ts)
{
    std::lock_guard<std::mutex> g(_tier_lock);
    // A continue opens the next window where the last one's end closed it (the same ts): back to back.
    if(evt == motion_event_start || evt == motion_event_continue)
    {
        _mog2_starts[camera_id] = ts;
        // Tier 1's window: it opens at the first frame that moved, and closes at the end event's time, the
        // range the motion ring is given (and /motion_events reports).
        _system_plugin_host.notify_motion(camera_id, true, ts);
    }
    else if(evt == motion_event_end)
    {
        // Only a window still open: a removal closes it here at once (_remove_motion_work_context), and the engine's
        // end for it comes after, so the plugins would be told it stopped twice.
        auto opened = end_mog2_window(_mog2_starts, camera_id, ts, [this](const string& id, bool started, int64_t at) {
            _system_plugin_host.notify_motion(id, started, at);
        });
        if(opened)
            _tiers.mog2_event(camera_id, *opened, ts);
    }
}

void r_stream_keeper::_on_detection_bus(void* userdata, const r_detection& det, int64_t)
{
    auto sk = static_cast<r_stream_keeper*>(userdata);
    // What object detection found in a frame is noted with that frame's picture (a camera's own report has no frame).
    if(sk->_event_pictures && det.source.empty())
        sk->_event_pictures->found(det.camera_id, det.ts, det.class_name);
    // A camera's own report of a person, a vehicle or an animal, when nothing here looks at its video: a picture of
    // that moment is made on purpose.
    else if(sk->_event_pictures && is_camera_report(det) && sk->motion_tier(det.camera_id) == motion_tier_2)
        sk->_event_pictures->take(det.camera_id, det.ts, event_frame_update, det.class_name);
    std::lock_guard<std::mutex> g(sk->_tier_lock);
    sk->_tiers.yolo_detection(det.camera_id, det.class_name, det.ts, det.source);
}

// The motion engine forgets a camera: MOG2's state goes, and its end event never comes, so close the window the
// plugins were told had opened. (Tiers 2 and 3 tell the plugins from the camera's own transitions.) Not called with
// _tier_lock held.
void r_stream_keeper::_remove_motion_work_context(const string& camera_id)
{
    _motionEngine.remove_work_context(camera_id);
    std::lock_guard<std::mutex> g(_tier_lock);
    close_open_mog2_window(_mog2_starts, camera_id, _epoch_ms(), [this](const string& id, bool started, int64_t ts) {
        _system_plugin_host.notify_motion(id, started, ts);
    });
}

void r_stream_keeper::_tier_tick()
{
    auto now = _epoch_ms();

    vector<pair<string, std::shared_ptr<r_recording_context>>> streams;
    {
        std::lock_guard<std::mutex> lock(_streams_mutex);
        for(auto& s : _streams)
            streams.push_back(s);
    }

    // Each camera's setting, saved verification and subscription state,
    // gathered before the lock.
    // subscription: -1 none, 0 down, 1 up; answered: up, and it has delivered something (r_camera_events_status)
    struct fact { string id; string setting; int subscription; int saved_verified; bool doorbell; bool answered; };
    vector<fact> facts;
    for(auto& s : streams)
    {
        fact f {s.first, string(), -1, 0, false, false};
        auto c = _devices.get_camera_by_id(s.first);
        f.doorbell = !c.is_null() && r_disco::camera_kind(c.value()) == "doorbell";
        if(!c.is_null() && !c.value().motion_tier.is_null())
            f.setting = c.value().motion_tier.value();
        if(!c.is_null() && !c.value().motion_tier_verified.is_null())
            f.saved_verified = c.value().motion_tier_verified.value();
        if(_camera_events.has(s.first))
        {
            auto events = _camera_events.status(s.first);
            f.subscription = tier_subscription_state(true, events.up, events.unavailable());
            f.answered = events.up && events.answered;
        }
        facts.push_back(f);
    }

    vector<pair<string, r_tier_status>> changed;
    vector<pair<string, int>> verified_changed;   // camera id -> verification to save
    {
        std::lock_guard<std::mutex> g(_tier_lock);
        for(auto& f : facts)
        {
            // A verification saved before this run, given back once.
            if(_tiers_restored.insert(f.id).second)
                _tiers.restore(f.id, f.saved_verified, now);
            _tiers.set_setting(f.id, f.setting);
            _tiers.set_doorbell(f.id, f.doorbell);
            if(f.subscription >= 0)
                _tiers.subscription(f.id, f.subscription == 1, now, f.answered);
            // A change of tier waits while MOG2 has a window open (r_tier_controller: not in the middle of motion).
            _tiers.mog2_window(f.id, _mog2_starts.count(f.id) > 0);
        }
        for(auto& id : _tiers.tick(now))
            changed.push_back({id, _tiers.status(id)});
        for(auto& f : facts)
        {
            auto v = _tiers.verified_tier(f.id);
            if(v != f.saved_verified)
                verified_changed.push_back({f.id, v});
        }
    }

    // Keep verification across restarts.
    for(auto& v : verified_changed)
    {
        auto c = _devices.get_camera_by_id(v.first);
        if(c.is_null())
            continue;
        auto camera = c.value();
        if(v.second == 0)
            camera.motion_tier_verified.clear();
        else
            camera.motion_tier_verified.set_value(v.second);
        _devices.save_camera(camera);
    }

    for(auto& c : changed)
    {
        R_LOG_INFO("motion tier [%s]: tier %d: %s", _camera_name(c.first).c_str(), c.second.tier, c.second.reason.c_str());
        // Off tier 1: MOG2 stops getting this camera's frames; free its decoder.
        if(c.second.tier != motion_tier_1)
        {
            _remove_motion_work_context(c.first);
        }
    }
}

void r_stream_keeper::_doorbell_press(const string& camera_id, int64_t press_ms, const string& source)
{
    auto press = doorbell_press(_doorbell_rings, _devices.get_camera_by_id(camera_id), "visitor", true, press_ms, source);
    if(press == r_doorbell_press::none)
        return;
    // A press test notes every source's report, a ring or the same press told again; a test's ring isn't for phones.
    bool held = _press_check.press(camera_id, source, press_ms, _epoch_ms());
    if(press == r_doorbell_press::repeat)
    {
        R_LOG_INFO("doorbell [%s]: the same press again (%s)", _camera_name(camera_id).c_str(), source.c_str());
        return;
    }
    if(held)
    {
        R_LOG_INFO("doorbell [%s]: a test press (%s), not sent to phones", _camera_name(camera_id).c_str(), source.c_str());
        return;
    }
    R_LOG_INFO("doorbell [%s]: ring (%s)", _camera_name(camera_id).c_str(), source.c_str());
    _system_plugin_host.notify_doorbell_ring(camera_id, press_ms);
    write_metadata(camera_id, "doorbell_rings", doorbell_ring_json(press_ms), press_ms);
}

void r_stream_keeper::camera_clock_set(const string& camera_id)
{
    _camera_events.read_clock(camera_id);
}

r_utils::r_nullable<r_stream_keeper::doorbell_press_status> r_stream_keeper::doorbell_presses(const string& camera_id)
{
    auto camera = _devices.get_camera_by_id(camera_id);
    if(camera.is_null() || r_disco::camera_kind(camera.value()) != "doorbell")
        return {};
    doorbell_press_status s;
    s.press_source = r_disco::camera_press_source(camera.value());
    s.last_onvif_ms = _doorbell_rings.last_press(camera_id, "onvif");
    s.last_email_ms = _doorbell_rings.last_press(camera_id, "reolink_email");
    s.suggest_onvif = suggest_onvif(camera.value(), s.last_onvif_ms);
    s.test = _press_check.test(camera_id, _epoch_ms());
    s.clock_offset_ms = _camera_events.status(camera_id).clock_offset_ms;
    return s;
}

r_utils::r_nullable<r_press_test> r_stream_keeper::start_doorbell_press_test(const string& camera_id, bool ring_phones)
{
    auto camera = _devices.get_camera_by_id(camera_id);
    if(camera.is_null() || r_disco::camera_kind(camera.value()) != "doorbell")
        return {};
    R_LOG_INFO("doorbell [%s]: press test for %d s%s", _camera_name(camera_id).c_str(), r_press_check::TEST_MS / 1000,
               ring_phones ? ", ringing phones" : "");
    return _press_check.start(camera_id, _epoch_ms(), ring_phones, press_test_sources(camera.value()));
}

void r_stream_keeper::_set_mail_rings(std::unique_ptr<r_mail_rings> rings, const string& bind)
{
    std::unique_ptr<r_mail_rings> old;
    {
        std::lock_guard<std::mutex> g(_mail_rings_lock);
        old = std::move(_mail_rings);
        _mail_rings = std::move(rings);
        _mail_rings_bind = bind;
    }
    // The old one stops here, outside the lock: it waits for its connections.
}

r_utils::r_nullable<r_stream_keeper::doorbell_mail_status> r_stream_keeper::doorbell_mail_setup(const string& camera_id, bool with_login)
{
    auto camera = _devices.get_camera_by_id(camera_id);
    if(camera.is_null() || r_disco::camera_kind(camera.value()) != "doorbell" || camera.value().ipv4.is_null())
        return {};
    auto server = r_utils::r_networking::r_local_ip_for(camera.value().ipv4.value());
    if(server.empty())
        return {};
    doorbell_mail_status s;
    s.setup = mail_setup_for(server, mail_rings_port(),
                             with_login ? load_or_make_mail_login(_top_dir + PATH_SLASH + "mail_rings" + PATH_SLASH + "login") : r_mail_login());
    bool takes_it = false;
    {
        std::lock_guard<std::mutex> g(_mail_doorbells_lock);
        takes_it = _mail_doorbells.count(camera.value().ipv4.value()) > 0;
    }
    std::lock_guard<std::mutex> g(_mail_rings_lock);
    if(_mail_rings && takes_it)
    {
        s.listening = true;
        s.counts = _mail_rings->status();
        s.locked_for_ms = _mail_rings->locked_for_ms(camera.value().ipv4.value());
    }
    return s;
}

r_utils::r_nullable<r_stream_keeper::doorbell_mail_status> r_stream_keeper::new_doorbell_mail_login(const string& camera_id)
{
    if(doorbell_mail_setup(camera_id, false).is_null())
        return {};
    make_new_mail_login(_top_dir + PATH_SLASH + "mail_rings" + PATH_SLASH + "login");
    // Only the keeper's thread replaces the listener (_tend_mail_rings, on its next turn).
    _mail_login_changed = true;
    return doorbell_mail_setup(camera_id, true);
}

void r_stream_keeper::_tend_mail_rings(const vector<r_disco::r_camera>& assigned)
{
    auto doorbells = mail_ring_doorbells(assigned);
    {
        std::lock_guard<std::mutex> g(_mail_doorbells_lock);
        _mail_doorbells = doorbells;
    }
    if(doorbells.empty())
    {
        if(_mail_rings)
        {
            R_LOG_INFO("mail rings: no doorbell sends rings by email now; the listener stops");
            _set_mail_rings(nullptr, string());
        }
        return;
    }
    // The box's address toward its first such doorbell: its LAN address, never every address.
    auto bind = r_utils::r_networking::r_local_ip_for(doorbells.begin()->first);
    if(bind.empty())
        return;
    // A new login restarts it, so the new password is the one it takes.
    const bool new_login = _mail_login_changed.exchange(false);
    if(_mail_rings && bind == _mail_rings_bind && !new_login)
        return;
    if(new_login && _mail_rings)
        R_LOG_INFO("mail rings: the listener restarts with the new login");
    _set_mail_rings(nullptr, string());
    try
    {
        auto dir = _top_dir + PATH_SLASH + "mail_rings";
        auto login = load_or_make_mail_login(dir + PATH_SLASH + "login");
        auto pems = load_or_make_mail_cert(dir + PATH_SLASH + "mail_rings.crt", dir + PATH_SLASH + "mail_rings.key");
        r_mail_rings_config c;
        c.bind_ip = bind;
        c.port = mail_rings_port();
        c.password = login.password;
        c.cert_pem = pems.first;
        c.key_pem = pems.second;
        auto rings = std::make_unique<r_mail_rings>(c,
            [this](const string& ip) {
                std::lock_guard<std::mutex> g(_mail_doorbells_lock);
                auto it = _mail_doorbells.find(ip);
                return it == _mail_doorbells.end() ? r_utils::r_nullable<string>() : r_utils::r_nullable<string>(it->second);
            },
            [this](const r_mail_ring& r) { _doorbell_press(r.camera_id, r.press_ms, "reolink_email"); },
            // The camera's clock as its event subscription last read it (null until then): the subject's time is on it.
            [this](const string& camera_id) { return _camera_events.status(camera_id).clock_offset_ms; }, r_mail_rings::now_fn(),
            [this](const string& camera_id, int64_t) { _press_check.other_mail(camera_id, _epoch_ms()); });
        rings->start();
        _set_mail_rings(std::move(rings), bind);
        R_LOG_INFO("mail rings: listening on %s:%d for %d doorbell(s)", bind.c_str(), c.port, (int)doorbells.size());
    }
    catch(const std::exception& e)
    {
        R_LOG_ERROR("mail rings: the listener didn't start: %s", e.what());
    }
}

void r_stream_keeper::_camera_class_output(const string& camera_id, const r_cameras::r_camera_transition& t, int64_t now_ms)
{
    auto what = camera_report_class(t.what);
    if(what.empty() || !_motion_detection_on(camera_id))
        return;

    auto key = camera_id + "|" + t.what;
    // The camera's own word, with no box: it says neither where nor which animal.
    auto d = camera_report(camera_id, what, now_ms);

    if(t.active)
    {
        {
            std::lock_guard<std::mutex> g(_tier_lock);
            if(_camera_class_starts.count(key))
                return;
            _camera_class_starts[key] = now_ms;
        }
        _meph.emit_detection(d);
        return;
    }

    int64_t start = 0;
    {
        std::lock_guard<std::mutex> g(_tier_lock);
        auto it = _camera_class_starts.find(key);
        if(it == _camera_class_starts.end())
            return;
        start = it->second;
        _camera_class_starts.erase(it);
    }
    d.ts = start;
    write_metadata(camera_id, "camera_events", analytics_json(start, now_ms, {d}, "camera"), start);
}

static bool _same_detection(const r_detection& a, const r_detection& b)
{
    return a.ts == b.ts && a.class_name == b.class_name && a.x1 == b.x1 && a.y1 == b.y1 && a.x2 == b.x2 && a.y2 == b.y2;
}

void r_stream_keeper::_pass_found(const string& camera_id, const vector<r_detection>& detections, const vector<r_detection>& frame)
{
    if(motion_tier(camera_id) != motion_tier_3 || !_motion_detection_on(camera_id))
        return;

    vector<r_detection> reported;
    for(auto& d : detections)
        if(reported_class(d.class_name))
            reported.push_back(d);

    // On the bus at once: an alert shouldn't wait for the session to finish. Less what sits on a parked car's
    // anchor: that goes at the session's end, if the record keeps it.
    vector<string> notes;
    reported = pass_alert_now(_pass_anchors, camera_id, reported, &notes, &frame);
    for(auto& n : notes)
        R_LOG_INFO("detection pass [%s]: alert: %s", _camera_name(camera_id).c_str(), n.c_str());
    for(auto& d : reported)
        _meph.emit_detection(d);

    std::lock_guard<std::mutex> g(_tier_lock);
    _emitted_first.add(camera_id, reported);
}

void r_stream_keeper::_pass_session(const r_detection_session& session)
{
    vector<r_detection> already;
    {
        std::lock_guard<std::mutex> g(_tier_lock);
        already = _emitted_first.take(session.camera_id);
    }

    // A person check for the tier controller: the pass's YOLO against the
    // camera's own person reports (how a tier 3 camera earns tier 2).
    {
        bool yolo_person = any_of(session.detections.begin(), session.detections.end(),
                                  [](const r_detection& d) { return d.class_name == "person"; });
        bool camera_person = find(session.camera_classes.begin(), session.camera_classes.end(), "person") != session.camera_classes.end();
        std::lock_guard<std::mutex> g(_tier_lock);
        _tiers.pass_session(session.camera_id, yolo_person, camera_person);
    }

    const bool tier_3 = motion_tier(session.camera_id) == motion_tier_3 && _motion_detection_on(session.camera_id);

    // The record: less each parked car (before learning from this session, as tier 1 does).
    vector<r_detection> kept;
    if(tier_3)
    {
        vector<string> notes;
        kept = pass_record(_pass_anchors, session, &notes);
        for(auto& n : notes)
            R_LOG_INFO("detection pass [%s]: record: %s", _camera_name(session.camera_id).c_str(), n.c_str());
    }

    // Anchors from every chain's end, on any tier (none at a cut: pass_learn): a camera that moves to tier 3 already
    // knows its parked cars.
    {
        vector<string> notes;
        if(pass_learn(_pass_anchors, session, &notes))
            _save_pass_anchors();
        for(auto& n : notes)
            R_LOG_INFO("detection pass [%s]: anchors: %s", _camera_name(session.camera_id).c_str(), n.c_str());
    }

    if(!tier_3)
    {
        if(_best_frames)
            _best_frames->drop(session.camera_id);
        return;
    }

    {
        vector<r_detection> reported;
        for(auto& d : kept)
            if(reported_class(d.class_name))
                reported.push_back(d);
        kept = std::move(reported);
    }
    if(kept.empty())
    {
        // With nothing recorded, no best frames.
        if(_best_frames)
            _best_frames->drop(session.camera_id);
        return;
    }

    // One event for each appearance in the session (split_event): a person passing and an animal arriving a minute
    // later are two events, each with its own bounds, its own record and its own best frames.
    vector<r_split_detection> for_split;
    for(auto& d : kept)
        for_split.push_back({d.ts, d.class_name});
    vector<r_best_frame_event> events;
    for(auto& part : split_event(session.start_ms, session.end_ms, for_split))
    {
        r_best_frame_event event {part.start_ms, part.end_ms, {}};
        for(auto i : part.detections)
            event.record.push_back(kept[i]);
        events.push_back(std::move(event));
    }
    // Each event's best frames, chosen from what its record keeps.
    if(_best_frames)
        _best_frames->ended(session.camera_id, events);
    for(auto& event : events)
    {
        int64_t first_ts = INT64_MAX;
        for(auto& d : event.record)
            first_ts = std::min(first_ts, d.ts);
        write_metadata(session.camera_id, "detection_pass", analytics_json(event.start_ms, event.end_ms, event.record, "detection_pass"), first_ts);
    }

    for(auto& d : kept)
    {
        bool sent = false;
        for(auto& a : already)
            sent = sent || _same_detection(a, d);
        if(!sent)
            _meph.emit_detection(d);
    }
}

void r_stream_keeper::set_best_frames(size_t per_event)
{
    if(!_best_frames)
        return;
    per_event = std::min(per_event, BEST_FRAMES_MAX);
    if(per_event != _best_frames->per_event())
        R_LOG_INFO("best frames: %zu of each event's best frames are kept at full size%s", per_event, per_event == 0 ? " (off)" : "");
    _best_frames->set(per_event);
}

size_t r_stream_keeper::best_frames() const
{
    return _best_frames ? _best_frames->per_event() : 0;
}

uint16_t r_stream_keeper::_best_frame_edge(const string& camera_id)
{
    if(!_best_frames || _best_frames->per_event() == 0)
        return 0;
    return motion_tier(camera_id) == motion_tier_3 && _motion_detection_on(camera_id) ? r_storage::BEST_FRAME_EDGE : 0;
}

void r_stream_keeper::_release_best_frames(const string& camera_id)
{
    if(_best_frames)
        _best_frames->drop(camera_id);
    // A frame being written is written before this returns; none is written after it for a camera whose stream is
    // out of the list (_keep_best_frame looks under this lock).
    std::lock_guard<std::mutex> g(_best_frames_file_lock);
}

bool r_stream_keeper::_keep_best_frame(const string& camera_id, const r_best_frame& frame)
{
    std::lock_guard<std::mutex> g(_best_frames_file_lock);
    const auto camera = _stream_camera(camera_id);
    if(camera.is_null() || camera.value().record_file_path.is_null())
        return false;
    const auto& cam = camera.value();
    const string path = r_storage::best_frames_file_path(storage_path(_top_dir, cam.record_file_path.value()));
    try
    {
        if(!r_fs::file_exists(path))
        {
            // Made whole, like the camera's other picture files, and only when the disk keeps the strip maker's margin
            // free after it.
            const uint64_t bytes = r_storage::thumb_file_bytes(r_storage::BEST_FRAME_BLOCKS);
            uint64_t disk_size = 0, disk_free = 0;
            const auto slash = path.find_last_of("/\\");
            r_fs::get_fs_usage(slash == string::npos ? string(".") : path.substr(0, slash), disk_size, disk_free);
            if(disk_free < r_thumb_maker::room_needed(bytes))
            {
                const int64_t now = (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
                auto said = _best_frames_no_room.find(camera_id);
                if(said == _best_frames_no_room.end() || now - said->second >= 24LL * 60 * 60 * 1000)
                {
                    _best_frames_no_room[camera_id] = now;
                    R_LOG_WARNING("best frames: camera %s: no file made for its events' best frames: it needs %llu MB and the disk has %llu MB "
                                  "free; they are decoded from the recording when asked for (said once a day)",
                                  camera_id.c_str(), (unsigned long long)(bytes >> 20), (unsigned long long)(disk_free >> 20));
                }
                return false;
            }
            r_storage::r_thumb_storage_file::allocate(path, r_storage::BEST_FRAME_BLOCKS);
            R_LOG_INFO("best frames: camera %s: a file for its events' best frames, %llu MB", camera_id.c_str(), (unsigned long long)(bytes >> 20));
        }
        r_storage::r_thumbnail picture;
        picture.ts_ms = frame.ts_ms;
        picture.image = frame.jpeg;
        picture.kind = r_storage::thumb_event;
        picture.event_start_ms = frame.event_start_ms;
        picture.classes = frame.classes;
        // What the look decoded: the camera's main stream. A picture as big as that answers any box (kept_picture_fits).
        if(!cam.video_codec.is_null() && !cam.video_codec_parameters.is_null())
        {
            const auto size = r_disco::main_picture_size(cam.video_codec.value(), cam.video_codec_parameters.value());
            picture.source_width = size.first;
            picture.source_height = size.second;
        }
        // Opened for the one write: nothing holds the file between events, so letting a camera's files go needs no
        // more than this lock.
        r_storage::r_thumb_storage_file file(path);
        return file.write(picture);
    }
    catch(const exception& e)
    {
        R_LOG_WARNING("best frames: camera %s: a frame of %lld wasn't kept: %s", camera_id.c_str(), (long long)frame.ts_ms, e.what());
        return false;
    }
}

string r_stream_keeper::_pass_anchors_path() const
{
    return _top_dir + PATH_SLASH + "detection_pass_static_anchors.json";
}

void r_stream_keeper::_save_pass_anchors()
{
    try
    {
        auto path = _pass_anchors_path();
        auto j = _pass_anchors.to_json();
        auto tmp = path + ".tmp";
        r_fs::write_file((const uint8_t*)j.data(), j.size(), tmp);
        r_fs::atomic_rename_file(tmp, path);
    }
    catch(const exception& e)
    {
        R_LOG_ERROR("detection pass: couldn't save its static anchors: %s", e.what());
    }
}

vector<r_detection_session> r_stream_keeper::detection_sessions(const string& camera_id, int64_t since_ms)
{
    std::lock_guard<std::mutex> g(_detection_pass_lock);
    return _detection_pass ? _detection_pass->results(camera_id, since_ms) : vector<r_detection_session>();
}

bool r_stream_keeper::is_recording(const string& id)
{
    r_stream_keeper_cmd cmd;
    cmd.cmd = R_SK_IS_RECORDING;
    cmd.id = id;

    return _cmd_q.post(cmd).get().is_recording;
}

void r_stream_keeper::reap_reconnects(std::map<std::string, std::shared_ptr<r_recording_context>>& streams, int64_t now_steady_ms,
                                      std::vector<std::shared_ptr<r_recording_context>>& doomed,
                                      std::vector<std::string>& substreams_to_give_up,
                                      const std::function<bool(const std::string&, const r_recording_context&)>& lagging)
{
    for(auto it = streams.begin(); !_stopping && it != streams.end();)
    {
        if(it->second->dead())
        {
            R_LOG_WARNING("Dead stream detected, removing: %s", it->first.c_str());
            // One failure for a run of them: a camera that can't be reached dies again at each retry.
            if(_failure_runs.failed(it->first))
                _health_events.record(it->first, health_event::stream_failure);
            // Only an attempt over the transport the fallback
            // chose counts: a camera set to UDP never uses it,
            // and one bounced after a settings change starts over.
            auto& transport = _rtsp_transports[it->first];
            auto was = transport.protocols();
            if(it->second->rtsp_protocols() == was &&
               transport.attempt_ended(it->second->answered(), it->second->receiving_video()))
                R_LOG_WARNING("Camera %s answered but sent no video over RTSP/%s; retrying over %s",
                              it->first.c_str(), was.c_str(), transport.protocols().c_str());
            // One that never sent a frame, or keeps streaming for only seconds, waits before the
            // next try, longer each time.
            auto& backoff = _restart_backoffs[it->first];
            auto streamed_for = it->second->streamed_for();
            backoff.ended(it->second->receiving_video(), it->second->answered(), streamed_for, std::chrono::steady_clock::now(), it->second->camera().stream_config_hash);
            if(backoff.wait().count() > 0 && it->second->receiving_video())
                R_LOG_WARNING("Camera %s streamed for only %d s (%d short sessions in a row); trying again in %d s",
                              it->first.c_str(), (int)(streamed_for.count() / 1000), backoff.short_sessions(),
                              (int)backoff.wait().count());
            else if(backoff.wait().count() > 0)
                R_LOG_WARNING("Camera %s sent no video (%d in a row, %s); trying again in %d s",
                              it->first.c_str(), backoff.failures(),
                              it->second->answered() ? "it answered" : "it didn't answer",
                              (int)backoff.wait().count());
            // The next pass starts it again: a reconnect.
            _reconnects.record(it->first);
            _frame_feeds.camera_restarted(it->first);
            if(_substream_governor.main_dropped(it->first, now_steady_ms, it->second->video_age_ms()))
                substreams_to_give_up.push_back(it->first);
            doomed.push_back(it->second);
            it = streams.erase(it);
        }
        else if(lagging ? lagging(it->first, *it->second) : _lag_reconnect(it->first, *it->second))
        {
            _reconnects.record(it->first);
            _frame_feeds.camera_restarted(it->first);
            if(_substream_governor.main_dropped(it->first, now_steady_ms, it->second->video_age_ms()))
                substreams_to_give_up.push_back(it->first);
            doomed.push_back(it->second);
            it = streams.erase(it);
        }
        else
            ++it;
    }
}

bool r_stream_keeper::recording_now(const string& id)
{
    bool recording;
    {
        std::lock_guard<std::mutex> lock(_streams_mutex);
        recording = _streams.find(id) != _streams.end();
    }
    // One that ended but is still closing its files has them open, as one that records does.
    if(!recording && _teardowns.pending(id))
        return true;
    // Not recording: its thumbnail strip is closed before this says so. The keeper's own thread closes it a moment after
    // it takes the stream out of the list, and a caller that deletes the camera's files on this answer may get here in
    // that moment.
    if(!recording && _thumb_maker)
        _thumb_maker->release(id);
    if(!recording && _event_pictures)
        _event_pictures->release(id);
    if(!recording)
        _release_best_frames(id);
    // A camera no longer assigned, whose stream was down, may still have its analytics writer: this can be answered
    // before the pass that lets it go (release_except). Its files are deleted once this says false (removing a camera
    // with its files), so it is let go here, and until the last holder (a context still being torn down) closes it, the
    // camera still counts as recording.
    if(!recording && _md_writers.open(id))
    {
        auto camera = _devices.get_camera_by_id(id);
        const bool assigned = !camera.is_null() && camera.value().state == "assigned";
        if(!assigned)
        {
            _md_writers.release(id);
            recording = _md_writers.open(id);
        }
    }
    return recording;
}

std::string r_stream_keeper::add_restream_mount(const std::map<std::string, r_pipeline::r_sdp_media>& sdp_medias, const r_disco::r_camera& camera, r_recording_context* rc, r_nullable<r_pipeline::r_encoding> video_encoding, r_nullable<r_pipeline::r_encoding> audio_encoding, bool sound_quiet)
{
    auto factory = gst_rtsp_media_factory_new();
    if(!factory)
        R_THROW(("Failed to create restream media factory!"));

    // fetch video encoding (it's mandatory)
    if(sdp_medias.find("video") == sdp_medias.end())
        R_THROW(("No video stream found in SDP!"));

    auto& sdp_video = sdp_medias.at("video");

    if(sdp_video.formats.empty())
        R_THROW(("No video formats found in SDP!"));

    // fetch audio encoding (it's not mandatory)
    r_nullable<r_pipeline::r_sdp_media> sdp_audio;

    if(!sound_quiet && sdp_medias.find("audio") != sdp_medias.end())
    {
        sdp_audio.set_value(sdp_medias.at("audio"));

        if(sdp_audio.value().formats.empty())
            R_THROW(("No audio formats found in SDP!"));
    }

    const auto offered_audio = sound_quiet ? r_nullable<r_pipeline::r_encoding>() : audio_encoding;
    auto launch_str = create_restream_launch_string(video_encoding.value(), sdp_video.formats.front(), offered_audio, (offered_audio.is_null())?0:sdp_audio.value().formats.front());

    gst_rtsp_media_factory_set_launch(factory, launch_str.c_str());

    gst_rtsp_media_factory_set_shared(factory, FALSE);

    r_rtsp_auth::allow_viewer(factory);

    g_signal_connect(factory, "media-configure", (GCallback)_live_restream_media_configure, rc);

    if(camera.friendly_name.is_null())
        R_THROW(("Camera friendly name is null!"));

    const string mount_path = friendly_mount_path(camera.friendly_name.value());

    // Also at /camera/<id> (restream_id_mount_path), which a rename leaves where it is.
    const auto id_path = restream_id_mount_path(camera.id);
    // The same with its audio as Opus, at <mount>/opus, when the audio can be.
    auto opus_str = create_restream_opus_launch_string(video_encoding.value(), sdp_video.formats.front(), audio_encoding);
    if(!opus_str.empty() && sound_quiet)
        add_factory_at_both(_mounts, (GstRTSPMediaFactory*)g_object_ref(factory), mount_path + "/opus", id_path + "/opus");
    add_factory_at_both(_mounts, factory, mount_path, id_path);

    if(!opus_str.empty() && !sound_quiet)
    {
        auto opus_factory = gst_rtsp_media_factory_new();
        if(opus_factory)
        {
            gst_rtsp_media_factory_set_launch(opus_factory, opus_str.c_str());
            gst_rtsp_media_factory_set_shared(opus_factory, FALSE);
            r_rtsp_auth::allow_viewer(opus_factory);
            g_signal_connect(opus_factory, "media-configure", (GCallback)_live_restream_media_configure, rc);
            add_factory_at_both(_mounts, opus_factory, mount_path + "/opus", id_path + "/opus");
        }
    }

    return mount_path;
}

std::string r_stream_keeper::add_substream_mount(const r_camera& camera, const std::map<std::string, r_pipeline::r_sdp_media>& sdp_medias, r_nullable<r_pipeline::r_encoding> video_encoding, r_substream_recorder* recorder)
{
    return add_substream_mount_to(_mounts, camera, sdp_medias, video_encoding, recorder);
}

void r_stream_keeper::remove_restream_mount(const string& mount_path)
{
    if(mount_path.empty() || mount_path[0] != '/')
        return;

    // Its Opus twin goes with it (add_restream_mount); removing a path that
    // was never mounted does nothing.
    _remove_mount(mount_path + "/opus");
    _remove_mount(mount_path);
}

void r_stream_keeper::_remove_mount(const string& mount_path)
{
    // Safety check: return early if objects are null or invalid
    if(!_mounts || !GST_IS_RTSP_MOUNT_POINTS(_mounts))
        return;

    if(!_server || !GST_IS_RTSP_SERVER(_server))
        return;

    gst_rtsp_mount_points_remove_factory(_mounts, mount_path.c_str());

    raii_ptr<GstRTSPSessionPool> pool(
        gst_rtsp_server_get_session_pool(_server),
        [](GstRTSPSessionPool* p){g_object_unref(p);}
    );

    if(!pool.get() || !GST_IS_RTSP_SESSION_POOL(pool.get()))
        return;

    raii_ptr<GList> session_list(
        gst_rtsp_session_pool_filter(pool.get(), NULL, NULL),
        [](GList* l){g_list_free(l);}
    );

    GList* session = session_list.get();
    for(; session; session = session->next)
    {
        GstRTSPSession* sess = (GstRTSPSession*)session->data;
        int matched;
        GstRTSPSessionMedia* sess_media = gst_rtsp_session_get_media(sess, mount_path.c_str(), &matched);
        if(matched == (int)mount_path.size())
        {
            GstRTSPMedia* media = gst_rtsp_session_media_get_media(sess_media);
            g_object_ref(media);
            gst_rtsp_media_lock(media);
            gst_rtsp_session_media_set_state(sess_media, GST_STATE_NULL);
            gst_rtsp_session_release_media(sess, sess_media);
            gst_rtsp_media_unlock(media);
            g_object_unref(media);
        }
    }
}

void r_stream_keeper::post_frame_to_motion_engine(r_pipeline::r_gst_buffer buffer, int64_t ts, const std::string& video_codec_name, const std::string& video_codec_params, const std::string& camera_id, bool is_key_frame, int64_t ingest_lag_ms)
{
    _motionEngine.post_frame(buffer, ts, video_codec_name, video_codec_params, camera_id, is_key_frame, ingest_lag_ms);
}

// A camera whose watchdog wants a reconnect is dropped here and started again
// on the next pass, like a dead one: that throws its backlog away. Lag
// reconnects back off (r_lag_reconnects); while held off the camera stays
// connected, behind, and flagged. Lag that a reconnect didn't remove is
// accepted instead (r_lag_reconnects::decide).
bool r_stream_keeper::_lag_reconnect(const string& camera_id, r_recording_context& rc)
{
    auto lag = rc.ingest_lag();
    // A lagging episode is a stall; a new stream starts its count again from 0.
    for(int n = _stall_episodes.fresh(camera_id, lag.episodes); n > 0; --n)
        _health_events.record(camera_id, health_event::stall);
    // Sending video again ends a run of failures.
    if(rc.receiving_video())
        _failure_runs.streaming(camera_id);
    if(!lag.wants_reconnect)
        return false;

    auto now_ms = chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now().time_since_epoch()).count();
    auto c = rc.camera();
    auto name = c.friendly_name.is_null() ? camera_id : c.friendly_name.value();
    const auto action = _lag_reconnects.decide(camera_id, lag, now_ms);
    if(action == lag_accept)
    {
        rc.accept_ingest_lag();
        R_LOG_WARNING("ingest lag[%s]: still %lld ms behind live, steadily (camera time at %.2fx real time), soon after a lag reconnect; "
                      "keeping the stream and measuring from here",
                      name.c_str(), (long long)lag.lag_ms, lag.rate);
    }
    if(action != lag_reconnect)
        return false;

    _health_events.record(camera_id, health_event::lag_reconnect);
    R_LOG_WARNING("ingest lag[%s]: %lld ms behind live for %lld ms (camera time at %.2fx real time); reconnecting to drop the backlog "
                  "(lag reconnect %d in the last hour; the next is held off %llds)%s%s",
                  name.c_str(), (long long)lag.lag_ms, (long long)lag.behind_for_ms, lag.rate,
                  _lag_reconnects.recent(camera_id, now_ms), (long long)(_lag_reconnects.held_off_ms(camera_id, now_ms) / 1000),
                  _lag_reconnects.flagged(camera_id, now_ms) ? ": " : "",
                  _lag_reconnects.flagged(camera_id, now_ms) ? lag_flag_message(c).c_str() : "");
    return true;
}

vector<uint8_t> r_stream_keeper::get_jpg(const string& camera_id, int64_t ts, uint16_t w, uint16_t h)
{
    return query_get_jpg(_top_dir, _devices, camera_id, r_time_utils::epoch_millis_to_tp(ts), w, h);
}

r_nullable<r_frame_tap_result> r_stream_keeper::ptz_view_frame(const string& camera_id, uint16_t long_edge, int64_t after)
{
    {
        // Only a camera recording here sends frames to tap.
        std::lock_guard<std::mutex> lock(_streams_mutex);
        if(_streams.find(camera_id) == _streams.end())
            return r_nullable<r_frame_tap_result>();
    }
    return r_nullable<r_frame_tap_result>(_frame_taps.newest(camera_id, long_edge, after));
}

bool r_stream_keeper::receiving_video_now(const string& camera_id)
{
    std::lock_guard<std::mutex> lock(_streams_mutex);
    auto it = _streams.find(camera_id);
    return it != _streams.end() && it->second->video_age_ms() < RECEIVING_NOW_MS;
}

std::chrono::hours r_stream_keeper::get_retention_hours(const string& camera_id)
{
    std::lock_guard<std::mutex> lock(_retention_cache_mutex);
    auto it = _retention_cache.find(camera_id);
    if(it != _retention_cache.end())
        return it->second;
    return std::chrono::hours(0);
}

void r_stream_keeper::_tend_recording_access()
{
    const auto now = std::chrono::steady_clock::now();
    if(!_recording_access_due && now - _last_recording_access < std::chrono::minutes(5))
        return;
    _recording_access_due = false;
    _last_recording_access = now;
    try
    {
        _recording_access.tend(recording_folders(_top_dir, _devices.get_all_cameras()));
    }
    catch(const std::exception& e)
    {
        R_LOG_WARNING("Couldn't look at who may open the recordings: %s", e.what());
    }
}

std::string r_stream_keeper::recording_folder_note(const r_camera& camera) const
{
    if(camera.record_file_path.is_null() || camera.record_file_path.value().empty())
        return std::string();
    return _recording_access.note(recording_folder(_top_dir, camera.record_file_path.value()));
}

void r_stream_keeper::_update_retention_cache()
{
    auto now = std::chrono::steady_clock::now();

    // Update every 5 minutes, or immediately on first run (when _last_retention_update is epoch).
    // Retention is measured in days for a ring-buffer recording, so it doesn't change much
    // minute-to-minute, but 5 minutes keeps the UI responsive after a camera is added or
    // removed without spamming storage file reads on the hot path.
    if(_last_retention_update.time_since_epoch().count() != 0 &&
       (now - _last_retention_update) < std::chrono::minutes(5))
        return;

    _last_retention_update = now;

    // Build new cache from all current streams
    // First, get a snapshot of camera IDs under the lock
    std::vector<std::string> camera_ids;
    {
        std::lock_guard<std::mutex> lock(_streams_mutex);
        camera_ids.reserve(_streams.size());
        for(const auto& stream : _streams)
            camera_ids.push_back(stream.first);
    }

    // Now query retention without holding the lock (queries can be slow)
    std::map<std::string, std::chrono::hours> new_cache;
    for(const auto& camera_id : camera_ids)
    {
        try
        {
            auto retention = query_get_retention_hours(_top_dir, _devices, camera_id);
            new_cache[camera_id] = retention;
        }
        catch(const std::exception& e)
        {
            R_LOG_WARNING("Failed to get retention for camera %s: %s", camera_id.c_str(), e.what());
            new_cache[camera_id] = std::chrono::hours(0);
        }
    }

    // Swap in the new cache
    {
        std::lock_guard<std::mutex> lock(_retention_cache_mutex);
        _retention_cache = std::move(new_cache);
    }
}

std::set<std::string> r_stream_keeper::cameras_with_events()
{
    std::set<std::string> ids;
    for(const auto& c : _devices.get_assigned_cameras_to_contact())
        ids.insert(c.id);
    return ids;
}

int r_stream_keeper::talk_capable(const string& camera_id) const
{
    return _talk ? _talk->talk_capable(camera_id) : -1;
}

r_devices& r_stream_keeper::get_devices()
{
    return _devices;
}

void r_stream_keeper::set_system_password(const std::string& password)
{
    _ws.set_system_password(password);
}

bool r_stream_keeper::system_password_set() const
{
    return _ws.system_password_set();
}

void r_stream_keeper::clear_system_password()
{
    _ws.clear_system_password();
}

bool r_stream_keeper::remote_access_configured() const
{
    return _ws.remote_access_configured();
}

bool r_stream_keeper::remote_access_active() const
{
    return _ws.remote_access_active();
}

void r_stream_keeper::set_remote_access(bool enabled)
{
    _ws.set_remote_access(enabled);
}

string r_stream_keeper::tls_fingerprint() const
{
    return _ws.get_tls_fingerprint();
}

void r_stream_keeper::write_metadata(const string& camera_id, const string& stream_tag, const string& json_data, int64_t timestamp_ms)
{
    std::shared_ptr<r_recording_context> rc;
    {
        std::lock_guard<std::mutex> lock(_streams_mutex);
        auto it = _streams.find(camera_id);
        if(it != _streams.end())
            rc = it->second;
    }

    if(rc)
    {
        rc->write_metadata(stream_tag, json_data, timestamp_ms);
    }
    else
    {
        R_LOG_ERROR("Camera %s not found for metadata write", camera_id.c_str());
    }
}

std::vector<std::string> r_stream_keeper::get_loaded_system_plugins() const
{
    return _system_plugin_host.get_loaded_plugins();
}

bool r_stream_keeper::is_system_plugin_enabled(const std::string& plugin_name) const
{
    return _system_plugin_host.is_plugin_enabled(plugin_name);
}

void r_stream_keeper::set_system_plugin_enabled(const std::string& plugin_name, bool enabled)
{
    _system_plugin_host.set_plugin_enabled(plugin_name, enabled);
}

bool r_stream_keeper::run_system_plugin_action(const std::string& plugin_name, const std::string& action)
{
    return _system_plugin_host.run_plugin_action(plugin_name, action);
}

bool r_stream_keeper::queue_system_plugin_action(const std::string& plugin_name, const std::string& action)
{
    return _system_plugin_host.queue_plugin_action(plugin_name, action);
}

size_t r_stream_keeper::run_queued_system_plugin_actions()
{
    return _system_plugin_host.run_queued_plugin_actions();
}

r_plugin_setup_result r_stream_keeper::change_system_plugin_setup(const std::string& plugin_name, const std::string& change_json)
{
    return _system_plugin_host.change_plugin_setup(plugin_name, change_json, false);
}

std::string r_stream_keeper::get_system_plugin_setup(const std::string& plugin_name) const
{
    return _system_plugin_host.get_plugin_setup(plugin_name);
}

bool r_stream_keeper::can_uninstall_system_plugin(const std::string& plugin_name) const
{
    return _system_plugin_host.can_uninstall(plugin_name);
}

bool r_stream_keeper::mark_system_plugin_for_uninstall(const std::string& plugin_name, std::string& why)
{
    return _system_plugin_host.mark_for_uninstall(plugin_name, why);
}

std::string r_stream_keeper::get_system_plugin_version(const std::string& plugin_name) const
{
    return _system_plugin_host.get_plugin_version(plugin_name);
}

r_cloud_install_status r_stream_keeper::get_cloud_install_status() const
{
    auto s = _cloud_install.status();
    // Asked here and not inside r_cloud_install: the store asks r_cloud_install for its status while it holds its
    // own lock (other_install_running), so the two mustn't call each other both ways.
    s.auto_updating = s.state == r_cloud_state::needs_update && _plugin_store.auto_updating(REVERE_CLOUD_CATALOG_ID);
    return s;
}

bool r_stream_keeper::start_cloud_install(const std::string& accepted_terms_version, std::string& why)
{
    return _cloud_install.start(accepted_terms_version, why);
}

std::string r_stream_keeper::get_system_plugin_status(const std::string& plugin_name) const
{
    return _system_plugin_host.get_plugin_status(plugin_name);
}

std::string r_stream_keeper::get_system_plugin_status_message(const std::string& plugin_name) const
{
    return _system_plugin_host.get_plugin_status_message(plugin_name);
}

void r_stream_keeper::bounce(const std::string& camera_id)
{
    r_stream_keeper_cmd cmd;
    cmd.cmd = R_SK_STOP;
    cmd.id = camera_id;

    _cmd_q.post(cmd).get();
}

void r_stream_keeper::set_audio_policy(const r_audio_policy& policy)
{
    {
        std::lock_guard<std::mutex> g(_audio_policy_mutex);
        if(policy == _audio_policy)
            return;
        _audio_policy = policy;
    }
    save_audio_policy(_top_dir, policy);
}

void r_stream_keeper::release_audio_policy()
{
    set_audio_policy(audio_policy_released(audio_policy()));
}

r_audio_policy r_stream_keeper::audio_policy() const
{
    std::lock_guard<std::mutex> g(_audio_policy_mutex);
    return _audio_policy;
}

bool r_stream_keeper::records_audio(const std::string& camera_id) const
{
    std::lock_guard<std::mutex> g(_audio_policy_mutex);
    return _audio_policy.records_audio(camera_id);
}

static const char* const ANOTHER_STORAGE_OPERATION = "Another storage operation is still running.";

bool r_stream_keeper::suspend(const std::string& camera_id, std::chrono::milliseconds wait, const std::function<bool()>& give_up)
{
    r_stream_keeper_cmd cmd;
    cmd.cmd = R_SK_SUSPEND;
    cmd.id = camera_id;

    // Asked and taken in one step, on the keeper's thread: of two at the same moment one gets it.
    if(!_cmd_q.post(cmd).get().suspended_now)
        throw std::runtime_error(ANOTHER_STORAGE_OPERATION);

    // Whatever recorded it closes its files on a thread of _teardowns. Waited for here, on the caller's thread, so a camera
    // that takes long holds up no other.
    // And nothing of it may be pruned either, or the files would change while they're moved.
    if(_teardowns.wait_gone(camera_id, wait, give_up) && _prune.hold(camera_id, wait, give_up))
        return true;

    // The caller never got its suspend, so it won't resume.
    std::lock_guard<std::mutex> lock(_streams_mutex);
    _suspended_cameras.erase(camera_id);
    return false;
}

void r_stream_keeper::refuse_suspended(const std::string& camera_id) const
{
    std::lock_guard<std::mutex> lock(_streams_mutex);
    if(_suspended_cameras.count(camera_id) > 0)
        throw std::runtime_error(ANOTHER_STORAGE_OPERATION);
}

void r_stream_keeper::resume(const std::string& camera_id)
{
    r_stream_keeper_cmd cmd;
    cmd.cmd = R_SK_RESUME;
    cmd.id = camera_id;

    _cmd_q.post(cmd).get();
    _prune.release(camera_id);   // after it: this waits for what is being pruned now, perhaps another camera's
}

// The decoder for each audio encoding the Opus restream takes; false for one it
// doesn't. AAC needs none here: it is decoded before its appsrc (restream_pcm).
static bool _opus_decoder(r_pipeline::r_encoding audio_encoding, string& decoder, vector<string>& elements)
{
    switch(audio_encoding)
    {
        case r_pipeline::r_encoding::AAC_GENERIC_ENCODING:
            decoder.clear();
            return true;
        case r_pipeline::r_encoding::PCMU_ENCODING:
            elements = {"mulawdec"};
            decoder = "mulawdec";
            return true;
        case r_pipeline::r_encoding::PCMA_ENCODING:
            elements = {"alawdec"};
            decoder = "alawdec";
            return true;
        default:
            return false;
    }
}

vector<uint8_t> r_vss::restream_pcm(r_av::r_audio_decoder& decoder, const uint8_t* data, size_t size)
{
    vector<uint8_t> pcm;
    decoder.attach_buffer(data, size);
    auto st = decoder.decode();
    // AGAIN_HAS_OUTPUT: a frame came out but the packet wasn't taken; send it again.
    while(st == r_av::R_CODEC_STATE_HAS_OUTPUT || st == r_av::R_CODEC_STATE_AGAIN_HAS_OUTPUT)
    {
        auto out = decoder.get(AV_SAMPLE_FMT_S16, 16000, 1);
        if(out)
            pcm.insert(pcm.end(), out->begin(), out->end());
        if(st != r_av::R_CODEC_STATE_AGAIN_HAS_OUTPUT)
            break;
        st = decoder.decode();
    }
    return pcm;
}

string r_vss::restream_opus_audio_branch(r_pipeline::r_encoding audio_encoding)
{
    vector<string> elements;
    string decoder;
    if(!_opus_decoder(audio_encoding, decoder, elements))
        return string();
    for(auto e : {"audioconvert", "audioresample", "opusenc", "rtpopuspay"})
        elements.push_back(e);
    for(const auto& e : elements)
    {
        auto f = gst_element_factory_find(e.c_str());
        if(!f)
            return string();
        gst_object_unref(f);
    }
    // 16 kHz mono in 20 ms frames: what Apple Home asks of an Opus camera.
    return (decoder.empty() ? string() : decoder + " ! ") +
           "audioconvert ! audioresample ! audio/x-raw,rate=16000,channels=1 ! "
           "opusenc bitrate=24000 frame-size=20 ! rtpopuspay";
}

string r_stream_keeper::create_restream_opus_launch_string(r_pipeline::r_encoding video_encoding, int video_format, r_utils::r_nullable<r_pipeline::r_encoding> maybe_audio_encoding)
{
    if(maybe_audio_encoding.is_null())
        return string();
    auto audio = restream_opus_audio_branch(maybe_audio_encoding.value());
    if(audio.empty())
        return string();

    // The video exactly as the camera's own restream has it, with no audio, then the Opus track.
    auto launch_str = create_restream_launch_string(video_encoding, video_format, r_nullable<r_pipeline::r_encoding>(), 0);
    launch_str.pop_back();   // its closing ')'
    const int opus_pt = video_format == 111 ? 110 : 111;
    // AAC goes in as PCM (restream_pcm), to an appsrc named for it.
    const char* src = maybe_audio_encoding.value() == r_pipeline::r_encoding::AAC_GENERIC_ENCODING ? "pcmsrc" : "audiosrc";
    return launch_str + r_string_utils::format(" appsrc name=%s ! %s name=pay1 pt=%d )", src, audio.c_str(), opus_pt);
}

string r_stream_keeper::create_restream_launch_string(r_pipeline::r_encoding video_encoding, int video_format, r_utils::r_nullable<r_pipeline::r_encoding> maybe_audio_encoding, int audio_format)
{
    string launch_str = r_string_utils::format("( appsrc name=videosrc ! ");

    if(video_encoding == r_pipeline::r_encoding::H264_ENCODING)
        launch_str += r_string_utils::format("h264parse config-interval=-1 ! rtph264pay name=pay0 pt=%d ", video_format);
    else if(video_encoding == r_pipeline::r_encoding::H265_ENCODING)
        launch_str += r_string_utils::format("h265parse config-interval=-1 ! rtph265pay name=pay0 pt=%d ", video_format);
    else
        R_THROW(("Unsupported video encoding: %s", r_pipeline::encoding_to_str(video_encoding).c_str()));

    if(!maybe_audio_encoding.is_null())
    {
        launch_str += string(" appsrc name=audiosrc ! ");

        if(maybe_audio_encoding.value() == r_pipeline::r_encoding::AAC_GENERIC_ENCODING)
            launch_str += r_string_utils::format("aacparse ! rtpmp4gpay name=pay1 pt=%d )", audio_format);
        else if(maybe_audio_encoding.value() == r_pipeline::r_encoding::AAC_LATM_ENCODING)
            launch_str += r_string_utils::format("aacparse ! rtpmp4apay name=pay1 pt=%d )", audio_format);
        else if(maybe_audio_encoding.value() == r_pipeline::r_encoding::PCMU_ENCODING)
            launch_str += r_string_utils::format("rtppcmupay name=pay1 pt=%d )", audio_format);
        else if(maybe_audio_encoding.value() == r_pipeline::r_encoding::PCMA_ENCODING)
            launch_str += r_string_utils::format("rtppcmapay name=pay1 pt=%d )", audio_format);
        else R_THROW(("Unsupported audio encoding: %s", r_pipeline::encoding_to_str(maybe_audio_encoding.value()).c_str()));
    }
    else launch_str += ")";

    return launch_str;
}

void r_stream_keeper::_entry_point()
{
    // Before anything records: a recording an earlier version moved without its index gets it back.
    if(_running && !_stopping)
        bring_back_indexes(_top_dir, _devices.get_all_cameras());

    while(_running)
    {
        try
        {
            // A tapped camera that stopped sending frames is never reaped by its own posts.
            _frame_taps.reap();

            // The address of this computer that a camera's session was made from is gone (Wi-Fi to Ethernet, a new lease).
            // Mark those dead here, so the pass below ends each one properly (TEARDOWN, sockets closed, each bounded) and
            // the next pass connects again once its teardown is done. The others record on (r_camera_network_watches).
            if(!_stopping)
            {
                std::lock_guard<std::mutex> lock(_streams_mutex);
                auto dropped = _network_watches.drop_changed(std::chrono::steady_clock::now(), _streams, way_to, any_still_here);
                if(dropped > 0)
                    R_LOG_WARNING("The network changed on the way to %d of %d cameras: ending their sessions to connect again",
                                  (int)dropped, (int)_streams.size());
            }

            // All _streams map modifications are protected by _streams_mutex.
            //
            // IMPORTANT: dead, modified and removed recording contexts are fully
            // destroyed BEFORE any are added, so when a stream is recreated the
            // old r_recording_context (and its nanots_writer) is gone before a new
            // one opens the same file path and stream tags. They are destroyed
            // outside the lock: a context whose camera has stopped answering can
            // take seconds to wind down (its event subscription finishing a
            // request), and nothing else should wait on _streams_mutex for that.
            {
                std::vector<std::shared_ptr<r_recording_context>> doomed;
                // Cameras that closed main's session when a substream opened, again: saved below, after the lock and
                // before main's context is built again (from the saved camera).
                std::vector<std::string> substreams_to_give_up;
                const auto now_steady_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
                {
                    std::lock_guard<std::mutex> lock(_streams_mutex);

                    reap_reconnects(_streams, now_steady_ms, doomed, substreams_to_give_up);

                    if(!_streams.empty())
                    {
                        auto cameras = _get_current_cameras();

                        for(auto& rc : _remove_recording_contexts(_devices.get_modified_cameras(cameras)))
                            doomed.push_back(rc);
                        for(auto& rc : _remove_recording_contexts(_devices.get_assigned_cameras_removed(cameras)))
                            doomed.push_back(rc);
                        // A camera held for a different device at its address stops recording (r_address_check.h).
                        for(auto& rc : _remove_recording_contexts(_cameras_held_for_address(cameras)))
                            doomed.push_back(rc);
                        // A camera a person stopped (r_camera::stopped) stops recording; its files stay.
                        for(auto& rc : _remove_recording_contexts(_cameras_stopped(cameras)))
                            doomed.push_back(rc);

                        // A camera whose audio setting changed starts again with it, so its next segment has its
                        // audio, or none (r_audio_policy.h).
                        std::map<std::string, bool> running;
                        for(auto& s : _streams)
                            running[s.first] = s.second->records_audio();
                        auto policy = audio_policy();
                        std::vector<r_camera> audio_changed;
                        for(auto& id : audio_policy_restarts(running, policy))
                        {
                            R_LOG_INFO("Audio for camera %s is now %s: starting its stream again", id.c_str(),
                                       policy.records_audio(id) ? "on" : "off");
                            audio_changed.push_back(_streams[id]->camera());
                        }
                        for(auto& rc : _remove_recording_contexts(audio_changed))
                            doomed.push_back(rc);

                        // A camera set to record from its smaller stream whose stream went away (or came back) changes
                        // streams: back to main, or to the smaller one again. The stored stream_config_hash does not
                        // cover this, so it is looked at here.
                        for(auto& rc : _remove_recording_contexts(_cameras_on_the_wrong_stream()))
                            doomed.push_back(rc);
                    }
                }

                // The subscriptions of cameras changed or removed end first: their contexts, still here, are told
                // what was open has ended.
                _settle_camera_events();
                for(auto& rc : doomed)
                {
                    // Its thumbnail strip is closed now: a camera removed or changed may have its files deleted as soon
                    // as it no longer counts as recording, and an open file can't be deleted on Windows.
                    _tear_down(std::move(rc));
                }
                doomed.clear();
                _warn_stuck_teardowns();
                for(auto& id : substreams_to_give_up)
                {
                    R_LOG_WARNING("substream of %s: main's recording dropped as it opened, twice", id.c_str());
                    _give_up_substream(id);
                }

                {
                    std::lock_guard<std::mutex> lock(_streams_mutex);
                    if(_streams.empty())
                        _restart_soon = _add_recording_contexts(_devices.get_assigned_cameras());
                    else
                        _restart_soon = _add_recording_contexts(_devices.get_assigned_cameras_added(_get_current_cameras()));
                }
                // The new contexts attach to their cameras' events, outside the lock.
                _settle_camera_events();
            }

            _tend_substreams();
            _tend_recording_access();

            // If the set of assigned cameras changed (one added or forgotten),
            // notify the system plugins so e.g. the cloud plugin pushes the
            // device list up right away instead of waiting for its periodic
            // poll. A stream reconnect leaves the assigned set unchanged, so it
            // won't trigger this.
            {
                std::set<std::string> assigned_ids;
                auto assigned = _devices.get_assigned_cameras();
                for(const auto& c : assigned)
                    assigned_ids.insert(c.id);
                // A camera no longer assigned has no subscription, whether or not its stream was up.
                _reap_events(_camera_events.drop_except(cameras_with_events()));
                // Nor an analytics writer: one whose stream was down when it was forgotten would otherwise hold its
                // .mdnts open (r_md_writers).
                _md_writers.release_except(assigned_ids);
                // Doorbells that send rings by email: the mail listener runs while there are any.
                if(!_stopping)
                    _tend_mail_rings(assigned);
                if(assigned_ids != _last_assigned_camera_ids)
                {
                    _last_assigned_camera_ids = std::move(assigned_ids);
                    _system_plugin_host.notify_cameras_changed();
                }
            }

            _tier_tick();

            auto c = _cmd_q.poll(std::chrono::milliseconds(_restart_soon ? PASS_SOON_MS : PASS_EVERY_MS));

            if(!c.is_null())
            {
                auto cmd = c.take();

                if(cmd.first.cmd == R_SK_IS_RECORDING)
                {
                    r_stream_keeper_result result;
                    result.is_recording = recording_now(cmd.first.id);
                    cmd.second.set_value(result);
                }
                else if(cmd.first.cmd == R_SK_STOP)
                {
                    r_stream_keeper_result result;
                    const bool again = settings_saved(_streams, cmd.first.id);
                    cmd.second.set_value(result);
                    // The pass after this one starts it again, if it has closed its files by then. That takes milliseconds;
                    // without waiting for them it would be the one after that, 2 s later.
                    if(again)
                        _teardowns.wait_gone(cmd.first.id, std::chrono::milliseconds(RESTART_WAIT_MS));
                }
                else if(cmd.first.cmd == R_SK_SUSPEND)
                {
                    r_stream_keeper_result result;

                    std::shared_ptr<r_recording_context> rc;
                    {
                        std::lock_guard<std::mutex> lock(_streams_mutex);
                        auto it = _streams.find(cmd.first.id);
                        if(it != _streams.end())
                        {
                            rc = it->second;
                            _streams.erase(it);
                        }
                        result.suspended_now = _suspended_cameras.insert(cmd.first.id).second;
                        // Not recording here now: plugins' feeds of it close.
                        _frame_feeds.close_camera(cmd.first.id);
                    }

                    // Its substream recorder too, before the ack: whatever suspended the camera (a storage move, a
                    // reset) may move or delete the ring next.
                    _substream_governor.forget(cmd.first.id);
                    _substream_files.forget(cmd.first.id);
                    _motion_governor.forget(cmd.first.id);
                    _motion_applied.erase(cmd.first.id);
                    _motion_views.erase(cmd.first.id);
                    _substreams.erase(cmd.first.id);
                    _frame_feeds.substream_fresh(cmd.first.id, false);
                    _forget_substream_key_frame(cmd.first.id);

                    // Its analytics writer goes with the context below, before the ack, like the context's own files:
                    // the caller may move or delete the .mdnts next.
                    _md_writers.release(cmd.first.id);

                    // And its thumbnail strip, closed before the ack for the same reason: the caller may delete, move
                    // or re-create the camera's files next, the strip among them.
                    _release_pictures(cmd.first.id);

                    if(rc)
                    {
                        rc->stop();
                        _remove_motion_work_context(cmd.first.id);
                        // Its destructor flushes its nanots write context and finalizes
                        // the current segment in the camera's index. suspend() waits
                        // for that before it returns: a caller that then deletes or moves
                        // the camera's storage files (Change Retention, Move Storage)
                        // would otherwise do it under an open writer. Windows refuses to
                        // delete an open file, and elsewhere the last segment would be
                        // finalized in whatever index is there by then. The same goes for
                        // a recording that ended just before and is still closing, which
                        // is why it's waited for there and not destroyed here.
                        _tear_down(std::move(rc));
                    }

                    cmd.second.set_value(result);
                }
                else if(cmd.first.cmd == R_SK_RESUME)
                {
                    r_stream_keeper_result result;

                    {
                        std::lock_guard<std::mutex> lock(_streams_mutex);
                        _suspended_cameras.erase(cmd.first.id);
                    }

                    // A resume follows a storage repair (move / reset / re-create),
                    // so drop any failure backoff: retry on the next poll instead
                    // of waiting out up to 300s from the previous failed attempt.
                    _failed_cameras.erase(cmd.first.id);

                    cmd.second.set_value(result);
                }
                else if(cmd.first.cmd == R_SK_CREATE_PLAYBACK_MOUNT)
                {
                    r_stream_keeper_result result;
                    try
                    {
                        _create_playback_mount(cmd.first.friendly_name, cmd.first.url, cmd.first.start_ts, cmd.first.end_ts);
                    }
                    catch(const std::exception& e)
                    {
                        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
                    }
                    cmd.second.set_value(result);
                }
                else R_THROW(("Unknown command sent to stream keeper!"));
            }

            // Update caches for non-blocking reads from GUI thread
            _update_status_cache();
            _update_retention_cache();
        }
        catch(const std::exception& e)
        {
            R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
        }
    }
}

// Runs the RTSP server's GLib context on its own thread. The loop blocks in poll() until a socket or timer needs it, so
// with no clients the thread is asleep (it used to wake every millisecond to ask whether anything was pending).
void r_stream_keeper::_rtsp_server_entry_point()
{
    r_utils::r_std_utils::set_thread_name("rtsp-server");

    GMainContext* context = g_main_context_new();
    GMainLoop* loop = g_main_loop_new(context, FALSE);
    g_main_context_push_thread_default(context);
    gst_rtsp_server_attach(_server, context);

    {
        std::lock_guard<std::mutex> g(_rtsp_loop_mutex);
        _rtsp_context = context;
        _rtsp_loop = loop;
        // stop() ran before the loop was published: nothing will ask it to quit.
        if(!_running)
            g_main_loop_quit(loop);
    }
    // If stop() queues its quit before this starts, the quit runs as soon as the loop does (a plain g_main_loop_quit
    // before g_main_loop_run would be lost).
    if(_running)
        g_main_loop_run(loop);

    {
        std::lock_guard<std::mutex> g(_rtsp_loop_mutex);
        _rtsp_loop = nullptr;
        _rtsp_context = nullptr;
    }
    g_main_context_pop_thread_default(context);
    g_main_loop_unref(loop);
    g_main_context_unref(context);
}

// The running cameras that are held for a different device at their address. Called with _streams_mutex held.
vector<r_camera> r_stream_keeper::_cameras_held_for_address(const vector<r_camera>& running)
{
    vector<r_camera> held;
    for(const auto& c : running)
        if(r_disco::address_hold_action_for(true, !_devices.get_address_check(c.id).is_null()) == r_disco::address_hold_action::stop)
        {
            R_LOG_WARNING("Camera %s: a different device answers at its address; its recording is stopped", c.id.c_str());
            held.push_back(c);
        }
    return held;
}

// The running cameras a person has stopped (r_camera::stopped), from the stored cameras: the running copies are from
// when each started. Called with _streams_mutex held.
vector<r_camera> r_stream_keeper::_cameras_stopped(const vector<r_camera>& running)
{
    std::set<std::string> stopped;
    for(const auto& c : _devices.get_assigned_cameras_cached())
        if(c.stopped)
            stopped.insert(c.id);
    vector<r_camera> out;
    for(const auto& c : running)
        if(stopped.count(c.id) > 0)
        {
            R_LOG_INFO("Camera %s is stopped: its recording ends, and its recordings are kept", c.id.c_str());
            out.push_back(c);
        }
    return out;
}

// The recording cameras whose stream is not the one they should be on now: recording from main but set to the smaller
// stream and it works, or the other way round. The stored camera, not the context's copy: the substream's state changes
// in the database. Called with _streams_mutex held.
vector<r_camera> r_stream_keeper::_cameras_on_the_wrong_stream()
{
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    auto assigned = _devices.get_assigned_cameras();

    // A camera set to the smaller stream, which works as stored: is that stream delivering? A camera whose context is
    // on it and gets no video for a couple of minutes, or has none to get it on, goes to main for a while.
    for(const auto& c : assigned)
    {
        if(!recording_from_sub(c))
        {
            _sub_record_governor.forget(c.id);
            continue;
        }
        auto s = _streams.find(c.id);
        auto from = _recording_from_sub.find(c.id);
        const bool on_sub = s != _streams.end() && from != _recording_from_sub.end() && from->second;
        // A frame lately, not "got a first frame once": a stream that gave a frame and stalled is not delivering.
        const bool receiving = on_sub && s->second->receiving_video() && s->second->video_age_ms() < SUB_RECORD_FRESH_MS;
        const bool was_away = _sub_record_governor.away(c.id, now_ms);
        if(!_sub_record_governor.pass(c.id, on_sub, receiving, now_ms) && !was_away)
            R_LOG_WARNING("Camera %s: its smaller stream is not delivering video; recording from main, and trying it again in %lld s",
                          c.id.c_str(), (long long)(_sub_record_governor.retry_in_ms(c.id, now_ms) / 1000));
    }

    // What is running, by whether each context was built on the smaller stream.
    map<string, bool> running;
    for(const auto& s : _streams)
    {
        auto from = _recording_from_sub.find(s.first);
        if(from != _recording_from_sub.end())
            running[s.first] = from->second;
    }
    vector<r_camera> wrong;
    for(const auto& id : cameras_on_the_wrong_stream(running, assigned, _sub_record_governor.away_cameras(now_ms)))
    {
        for(const auto& c : assigned)
        {
            if(c.id != id)
                continue;
            R_LOG_INFO("Camera %s changes streams: %s", id.c_str(), running[id] ? "its smaller stream is away, so main" : "its smaller stream is back, so it");
            wrong.push_back(c);
        }
    }
    return wrong;
}

vector<r_camera> r_stream_keeper::_get_current_cameras()
{
    vector<r_camera> cameras;
    cameras.reserve(_streams.size());
    for(auto& c : _streams)
        cameras.push_back(c.second->camera());
    return cameras;
}

bool r_stream_keeper::_add_recording_contexts(const vector<r_camera>& cameras)
{
    if(_stopping)
        return false;
    bool soon = false;
    auto now = std::chrono::steady_clock::now();
    const auto all_assigned = _devices.get_assigned_cameras();
    for(const auto& camera : cameras)
    {
        if(_streams.count(camera.id) > 0 || _suspended_cameras.count(camera.id) > 0)
            continue;

        // Its old context still holds the camera's files and stream tags. That's usually over in milliseconds.
        if(_teardowns.pending(camera.id))
        {
            // Asked this way round, one that closes between the two questions counts as closing, and is started soon.
            if(!camera.stopped && !_teardowns.pending_for_at_least(camera.id, std::chrono::milliseconds(PASS_SOON_FOR_MS)))
                soon = true;
            continue;
        }

        // Stopped by a person: not started, and not a failure either (its card says stopped, from /cameras).
        if(camera.stopped)
        {
            _failed_cameras.erase(camera.id);
            continue;
        }

        auto name = camera.friendly_name.is_null() ?
            (camera.camera_name.is_null() ? camera.id : camera.camera_name.value()) :
            camera.friendly_name.value();

        // Another assigned camera records to this camera's file and is running: two writers would corrupt both, so this
        // one is not started, and its card says why.
        if(auto owner = r_disco::record_file_blocked_by(all_assigned, camera, [this](const string& id) { return _streams.count(id) > 0; }))
        {
            auto& fc = _failed_cameras[camera.id];
            fc.friendly_name = name;
            fc.last_error = "Its recording file is already used by another camera, so it is not recording.";
            fc.next_retry_time = now;
            if(_record_file_clash_logged.insert(camera.id).second)
                R_LOG_ERROR("Not starting camera %s: its recording file %s is already used by camera %s", camera.id.c_str(), camera.record_file_path.value().c_str(), owner->id.c_str());
            continue;
        }
        _record_file_clash_logged.erase(camera.id);

        // A different device answers at the camera's address (r_address_check.h): not started, until a person confirms
        // it is the camera. Shown on its card like an alert; unlike one, a re-interrogation does not clear it.
        if(r_disco::address_hold_action_for(false, !_devices.get_address_check(camera.id).is_null()) == r_disco::address_hold_action::do_not_start)
        {
            auto& fc = _failed_cameras[camera.id];
            fc.friendly_name = name;
            fc.last_error = r_disco::address_check_message();
            fc.next_retry_time = now;
            continue;
        }

        // r_agent may have raised an alert for this camera (e.g. background
        // re-interrogation discovered a codec/profile change it can't safely
        // auto-apply). Don't attempt to start the recording context — surface
        // the alert via the existing _failed_cameras → r_stream_status path so
        // the UI shows the message on the camera's card.
        auto alert_n = _devices.get_camera_alert(camera.id);
        if(!alert_n.is_null())
        {
            auto& fc = _failed_cameras[camera.id];
            fc.friendly_name = name;
            fc.last_error = alert_n.value();
            // Don't bump attempt_count for alert-driven skips — the camera
            // isn't "trying and failing", it's flagged for user attention.
            // Leave next_retry_time at "now" (not pushed into the future) so
            // that once r_agent clears the alert, we proceed to construction
            // immediately on the next iteration without a leftover cooldown.
            fc.next_retry_time = now;
            continue;
        }

        // If this camera previously failed, honor the backoff window before retrying.
        // Without this, the main loop spins and floods logs when an r_recording_context
        // constructor throws (e.g. legacy nanots v1 .nts file rejected by v2 lib).
        auto fc_it = _failed_cameras.find(camera.id);
        if(fc_it != _failed_cameras.end() && fc_it->second.next_retry_time > now)
            continue;

        // A stream that died without sending video waits its turn (r_restart_backoff), unless
        // the camera's settings changed since.
        auto bo_it = _restart_backoffs.find(camera.id);
        if(bo_it != _restart_backoffs.end() && !bo_it->second.may_start(now, camera.stream_config_hash))
            continue;

        // UDP when the camera is set to it; otherwise TCP, or UDP standing in
        // for TCP the camera refused (r_rtsp_transport)
        auto protocols = (!camera.rtsp_transport.is_null() && camera.rtsp_transport.value() == "UDP") ?
            string("UDP") : _rtsp_transports[camera.id].protocols();
        R_LOG_INFO("Starting camera stream: %s (%s) over RTSP/%s", name.c_str(), camera.id.c_str(), protocols.c_str());
        starting_from(camera);
        try
        {
            // From the camera's smaller stream when it is set to record from it and that works: its address and details
            // stand in for main's, and main is not opened.
            const bool sub_away = _sub_record_governor.away(camera.id, std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
            const bool from_sub = recording_from_sub(camera, sub_away);
            _network_watches.starting(now, camera.id, stream_address(recording_camera(camera, sub_away)), way_to);
            _streams[camera.id] = make_shared<r_recording_context>(this, recording_camera(camera, sub_away), _top_dir, _ws, _sim_mttf_seconds, protocols, &_md_writers);
            _recording_from_sub[camera.id] = from_sub;
            _recording_access_due = true;
            if(from_sub)
                R_LOG_INFO("Camera %s records from its smaller stream", camera.id.c_str());
            // Which logins the stream's address offers: asked on the watch's thread, never here.
            {
                auto opened = recording_camera(camera, sub_away);
                if(!opened.rtsp_url.is_null())
                    _login_watch.check(camera.id, opened.rtsp_url.value());
            }
            // Its events: the camera's subscription, kept from before when it's the same camera with the same
            // settings (a reconnect); made and attached once the lock is let go (_settle_camera_events), since a
            // subscription replaced tells the context it was attached to, which may be one going away.
            if(r_cameras::camera_events_wanted(camera))
            {
                _events_to_ensure.push_back(camera);
                _events_to_attach.push_back(_streams[camera.id]);
            }
            // Construction succeeded — clear any prior failure state for this camera.
            _failed_cameras.erase(camera.id);
        }
        catch(const std::exception& e)
        {
            auto& fc = _failed_cameras[camera.id];
            fc.attempt_count++;
            if(_failure_runs.failed(camera.id))
                _health_events.record(camera.id, health_event::stream_failure);
            fc.friendly_name = name;
            fc.last_error = e.what();
            // Exponential backoff: 1, 2, 4, 8, ..., capped at 300s (5 min).
            int shift = std::min(8, fc.attempt_count - 1);
            int delay_seconds = std::min(300, 1 << shift);
            fc.next_retry_time = now + std::chrono::seconds(delay_seconds);
            R_LOG_ERROR(
                "Failed to start camera stream %s (%s): %s -- backing off %ds (attempt %d)",
                name.c_str(), camera.id.c_str(), e.what(), delay_seconds, fc.attempt_count);
        }
    }
    return soon;
}

// Starts, keeps or stops each recording camera's substream recorder (r_substream_recorder.h). A recorder is only
// ever started after its camera's main recording gets video, and it never touches main's context. What to do is
// r_substream_governor's: this reads the cameras, carries it out, and saves a give-up.
void r_stream_keeper::_tend_substreams()
{
    struct camera_now
    {
        std::shared_ptr<r_recording_context> context;
        r_camera camera;
        bool main_receiving {false};
        string protocols;
        int64_t video_age_ms {0};
    };
    map<string, camera_now> recording;
    {
        std::lock_guard<std::mutex> lock(_streams_mutex);
        for(auto& s : _streams)
            recording[s.first] = {s.second, s.second->camera(), s.second->receiving_video(), s.second->rtsp_protocols(), s.second->video_age_ms()};
    }

    auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    vector<unique_ptr<r_substream_recorder>> doomed;

    // A camera that's no longer recording takes its substream with it.
    for(auto it = _substreams.begin(); it != _substreams.end();)
    {
        if(recording.count(it->first) == 0)
        {
            _frame_feeds.substream_fresh(it->first, false);
            _forget_substream_key_frame(it->first);
            _substream_governor.forget(it->first);
            _substream_files.forget(it->first);
            _motion_governor.forget(it->first);
            _motion_applied.erase(it->first);
            _motion_views.erase(it->first);
            it->second->set_feeds_motion(false);
            doomed.push_back(std::move(it->second));
            it = _substreams.erase(it);
        }
        else
            ++it;
    }

    for(auto& [id, c] : recording)
    {
        auto& cam = c.camera;
        // This is the context's copy of the camera, as old as the context: a give-up saved to the camera is held off
        // by the governor until the context is replaced.
        bool wanted = substream_wanted(cam);
        auto running = _substreams.find(id);
        const bool is_running = running != _substreams.end();
        // Never to a file that is another camera's recording: that camera's comes first, whichever starts first.
        if(!wanted)
            _substream_files.forget(id);
        else if(!is_running)
            wanted = _substream_files.may_record(id, substream_ring_path(storage_path(_top_dir, cam.record_file_path.value())), now_ms,
                [&]() { return substream_file_check(_top_dir, _devices.get_all_cameras(), cam); });

        r_substream_pass in;
        in.wanted = wanted;
        in.context = c.context;
        in.main_receiving = c.main_receiving;
        in.running = is_running;
        in.dead = is_running && running->second->dead();
        in.frames_written = is_running ? running->second->frames_written() : 0;
        in.ring_moved = is_running && !cam.record_file_path.is_null() &&
                        running->second->ring_path() != substream_ring_path(storage_path(_top_dir, cam.record_file_path.value()));
        in.main_video_age_ms = c.video_age_ms;
        in.now_ms = now_ms;

        auto d = _substream_governor.pass(id, in);
        if(d.step == substream_step::stop)
        {
            _forget_substream_key_frame(id);
            running->second->set_feeds_motion(false);
            doomed.push_back(std::move(running->second));
            _substreams.erase(running);
        }
        else if(d.step == substream_step::start)
        {
            try
            {
                auto ring = substream_ring_path(storage_path(_top_dir, cam.record_file_path.value()));
                ensure_substream_ring(ring);
                _substreams[id] = make_unique<r_substream_recorder>(cam, ring, c.protocols, &_frame_feeds, this, [this, id](const r_live_key_frame& kf) {
                    // On the recorder's source thread: kept for "now" snapshots (latest_substream_key_frame).
                    auto at_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
                    std::lock_guard<std::mutex> g(_sub_key_frames_lock);
                    auto& slot = _sub_key_frames[id];
                    slot.key_frame = kf;
                    slot.at_ms = at_ms;
                },
                    [this, id](const r_pipeline::r_gst_buffer& buffer, int64_t ts, const string& codec_name, const string& codec_parameters) {
                        // Only while the motion engine is fed from the smaller stream (set_feeds_motion), on the
                        // recorder's source thread; its frames are key frames.
                        post_frame_to_motion_engine(buffer, ts, codec_name, codec_parameters, id, true, 0);
                    });
                _recording_access_due = true;
                R_LOG_INFO("substream of %s: recording to %s", id.c_str(), ring.c_str());
            }
            catch(const exception& e)
            {
                R_LOG_ERROR("substream of %s didn't start: %s", id.c_str(), e.what());
            }
        }
        if(d.gave_up)
            _give_up_substream(id);

        // Which stream feeds this camera's motion engine: main's key frames, or the smaller stream's when the camera
        // asks for that and it can be trusted to (r_motion_source_governor).
        {
            auto sub_rec = _substreams.find(id);
            const bool have_rec = sub_rec != _substreams.end();
            motion_source_inputs mi;
            mi.sub_analysis = !cam.sub_analysis.is_null() && cam.sub_analysis.value() != 0;
            mi.sub_in_use = substream_in_use(cam);
            mi.sub_fresh = have_rec && sub_rec->second->fresh();
            mi.do_motion = !cam.do_motion_detection.is_null() && cam.do_motion_detection.value();
            mi.tier_1 = motion_tier(id) == motion_tier_1;
            mi.sub_w = cam.sub_width.is_null() ? 0 : cam.sub_width.value();
            mi.sub_h = cam.sub_height.is_null() ? 0 : cam.sub_height.value();
            // Only for a camera set to it: the size is read out of an SPS.
            if(mi.sub_analysis)
            {
                const auto running = c.context->latest_key_codec();
                auto main_size = motion_main_size(cam, running.first, running.second);
                mi.main_w = main_size.first;
                mi.main_h = main_size.second;
            }
            mi.sub_key_interval_ms = have_rec ? sub_rec->second->key_interval_ms() : -1;
            mi.main_key_interval_ms = c.context->key_interval_ms();

            const auto want = _motion_governor.pass(id, mi, now_ms);
            auto applied = _motion_applied.find(id);
            const auto was = applied == _motion_applied.end() ? motion_source::main : applied->second;

            // Each pass makes both ends say the same thing (a new recording context starts on main's); the motion
            // engine starts over only when the source changes: it builds its decoder from the first frame it gets.
            if(want == motion_source::sub && have_rec)
            {
                c.context->set_motion_from_sub(true);          // main stops posting first
                if(was != want)
                {
                    _remove_motion_work_context(id);
                    R_LOG_INFO("motion of %s: now found in its smaller stream", id.c_str());
                }
                sub_rec->second->set_feeds_motion(true);
            }
            else
            {
                if(have_rec)
                    sub_rec->second->set_feeds_motion(false);   // the smaller stream stops posting first
                if(was != motion_source::main)
                {
                    _remove_motion_work_context(id);
                    R_LOG_INFO("motion of %s: back in its main stream", id.c_str());
                }
                c.context->set_motion_from_sub(false);
            }
            _motion_applied[id] = (want == motion_source::sub && have_rec) ? motion_source::sub : motion_source::main;
            _motion_views[id] = motion_source_view_of(mi, _motion_applied[id]);
        }
    }

    // Plugins' "sub" feeds follow the substream: on it while its recorder is getting frames, on main otherwise.
    for(auto& [id, c] : recording)
    {
        auto running = _substreams.find(id);
        _frame_feeds.substream_fresh(id, running != _substreams.end() && running->second->fresh());
    }

    // Stopped outside any lock: a recorder whose camera stopped answering can take a while to wind down.
    doomed.clear();
}

r_nullable<r_live_key_frame> r_stream_keeper::latest_substream_key_frame(const std::string& camera_id) const
{
    auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    r_nullable<r_live_key_frame> out;
    std::lock_guard<std::mutex> g(_sub_key_frames_lock);
    auto it = _sub_key_frames.find(camera_id);
    if(it != _sub_key_frames.end() && now_ms - it->second.at_ms <= SUBSTREAM_SNAPSHOT_MAX_AGE_MS)
        out.set_value(it->second.key_frame);
    return out;
}

void r_stream_keeper::_forget_substream_key_frame(const std::string& camera_id)
{
    std::lock_guard<std::mutex> g(_sub_key_frames_lock);
    _sub_key_frames.erase(camera_id);
}

// The camera allows one stream at a time (or closes its older session when a second opens): saved, so the substream
// isn't tried again until someone chooses one again. Main isn't restarted: its stream_config_hash doesn't cover the
// substream. Not under _streams_mutex: it waits on the database.
void r_stream_keeper::_give_up_substream(const string& camera_id)
{
    auto current = _devices.get_camera_by_id(camera_id);
    if(!current.is_null())
    {
        auto updated = current.value();
        r_disco::substream_clear(updated, SUBSTREAM_REFUSED_REASON);
        _devices.save_camera(updated);
    }
    R_LOG_WARNING("substream of %s: the camera allows one stream at a time; using main only", camera_id.c_str());
}

vector<shared_ptr<r_recording_context>> r_stream_keeper::_remove_recording_contexts(const std::vector<r_disco::r_camera>& cameras)
{
    vector<shared_ptr<r_recording_context>> removed;
    for(const auto& camera : cameras)
    {
        // Always clear backoff entry so a remove+re-add resets the retry counter.
        _failed_cameras.erase(camera.id);
        // Changed or gone: its subscription ends too (a changed one starts again with the new settings).
        _events_to_drop.push_back(camera.id);
        // And what its stream's login offered: a changed one is asked again when it starts.
        _login_watch.forget(camera.id);

        if(_streams.count(camera.id) > 0)
        {
            auto name = camera.friendly_name.is_null() ?
                (camera.camera_name.is_null() ? camera.id : camera.camera_name.value()) :
                camera.friendly_name.value();
            R_LOG_INFO("Stopping camera stream: %s (%s)", name.c_str(), camera.id.c_str());
            // Stop the recording context and clean up motion engine
            _stop(camera.id);
            // Take the recording context out; the caller destroys it (closing
            // its file handles) once _streams_mutex is released.
            removed.push_back(_streams[camera.id]);
            _streams.erase(camera.id);
            _frame_feeds.close_camera(camera.id);
            // Changed or gone, not a reconnect: a new writer when it starts again, maybe for a different file.
            _md_writers.release(camera.id);
        }
    }
    return removed;
}

vector<r_stream_status> r_stream_keeper::_fetch_stream_status() const
{
    vector<r_stream_status> statuses;
    statuses.reserve(_streams.size() + _failed_cameras.size());

    transform(
        _streams.begin(),
        _streams.end(),
        back_inserter(statuses),
        [this](const auto& c){
            r_stream_status s;
            s.camera = c.second->camera();
            s.bytes_per_second = c.second->bytes_per_second();
            s.receiving_video = c.second->receiving_video();
            s.mount = c.second->restream_mount_path();
            if(!s.mount.empty())
                s.id_mount = restream_id_mount_path(c.first);
            auto sub = _substreams.find(c.first);
            s.sub_fresh = sub != _substreams.end() && sub->second->fresh();
            if(sub != _substreams.end())
                s.sub_mount = sub->second->mount_path();
            if(!s.sub_mount.empty())
                s.sub_id_mount = substream_id_mount_path(c.first);
            s.storage_write_lag_ms = c.second->storage_write_lag_ms();
            s.storage_timeline_lag_ms = c.second->storage_timeline_lag_ms();
            s.clock_drift_ms = c.second->clock_drift_ms();
            s.clock_anchored_at_ms = c.second->clock_anchored_at_ms();
            s.clock_jumps = c.second->clock_jumps();
            s.has_camera_events = _camera_events.has(c.first);
            if(s.has_camera_events)
                s.camera_events = _camera_events.status(c.first);
            s.motion_tier = motion_tier_status(c.first);
            s.rtsp_transport = c.second->rtsp_protocols();
            const bool set_udp = !s.camera.rtsp_transport.is_null() && s.camera.rtsp_transport.value() == "UDP";
            s.rtsp_transport_fallback = !set_udp && s.rtsp_transport == "UDP";
            auto login = _login_watch.offer(c.first);
            if(!login.is_null())
            {
                s.rtsp_login_known = true;
                s.rtsp_login_schemes = login.value().schemes;
                s.rtsp_login_in_the_clear = rtsp_login_in_the_clear(login.value());
            }
            auto now_ms = chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now().time_since_epoch()).count();
            s.ingest_lag = c.second->ingest_lag();
            s.lag_reconnects_1h = _lag_reconnects.recent(c.first, now_ms);
            s.falling_behind = s.ingest_lag.lagging || _lag_reconnects.flagged(c.first, now_ms);
            {
                const auto steady_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
                s.sub_away = _sub_record_governor.away(c.first, steady_ms);
                s.sub_retry_in_ms = _sub_record_governor.retry_in_ms(c.first, steady_ms);
            }
            s.sub_file_note = _substream_files.note(c.first);
            {
                auto view = _motion_views.find(c.first);
                if(view != _motion_views.end())
                    s.motion_view = view->second;
            }
            return s;
        }
    );

    // A camera whose old context hasn't finished tearing down isn't recording,
    // and won't until it does: say so rather than leave it out.
    for(const auto& t : _teardowns.stuck(TEARDOWN_STUCK_MS))
    {
        if(_streams.count(t.key) > 0 || _failed_cameras.count(t.key) > 0)
            continue;
        r_stream_status s;
        s.camera.id = t.key;
        s.camera.friendly_name.set_value(t.name);
        s.failed = true;
        s.failure_message = (t.started ? "Stuck reconnecting for " : "Waiting behind another camera's reconnect for ") +
                            std::to_string(t.ms / 1000) + " s; restart Revere to record this camera again";
        statuses.push_back(std::move(s));
    }

    // Surface backoff-failed cameras to the UI so the sidebar can show a
    // meaningful error instead of "N/A". Only id + friendly_name are populated
    // on the embedded r_camera here — the UI matches by id and shows the
    // failure_message text.
    for(const auto& kv : _failed_cameras)
    {
        r_stream_status s;
        s.camera.id = kv.first;
        s.camera.friendly_name.set_value(kv.second.friendly_name);
        s.failed = true;
        s.failure_message = kv.second.last_error;
        s.failure_attempt_count = kv.second.attempt_count;
        statuses.push_back(std::move(s));
    }

    return statuses;
}

void r_stream_keeper::_live_restream_media_configure(GstRTSPMediaFactory* factory, GstRTSPMedia* media, gpointer user_data)
{
    ((r_recording_context*)user_data)->live_restream_media_configure(factory, media);
}


void r_stream_keeper::_stop(const string& camera_id)
{
    if(_streams.count(camera_id) == 0)
    {
        R_LOG_ERROR("Attempt to stop recording for camera %s that is not being recorded!", camera_id.c_str());
        return;
    }

    _streams[camera_id]->stop();

    // Clean up motion engine work context for this camera
    _remove_motion_work_context(camera_id);
}

bool r_stream_keeper::settings_saved(map<string, shared_ptr<r_recording_context>>& streams, const string& camera_id)
{
    auto saved = _devices.get_camera_by_id(camera_id);
    const bool changed = saved.is_null() || _started_from.differs(saved.value());

    std::shared_ptr<r_recording_context> rc;
    {
        std::lock_guard<std::mutex> lock(_streams_mutex);
        auto it = streams.find(camera_id);
        if(it != streams.end())
            rc = it->second;
        if(!changed && (!rc || rc->quiet_ms() < SETTINGS_QUIET_MS))
        {
            R_LOG_INFO("Settings of camera %s saved: nothing its recording has to start again for", camera_id.c_str());
            return false;
        }
        // Another connection, maybe: TCP is tried afresh, and which logins it offers is asked again.
        _rtsp_transports.erase(camera_id);
        _login_watch.forget(camera_id);
        // One that was waiting to try again doesn't wait out what the old settings ran into.
        if(changed)
            _restart_backoffs.erase(camera_id);
    }
    if(changed)
        _failed_cameras.erase(camera_id);

    // Between its old recording and the next, which starts with what is saved now, or not recorded at all.
    if(!rc)
    {
        R_LOG_INFO("Settings of camera %s saved: it isn't recording now, and starts with them when it does", camera_id.c_str());
        return false;
    }

    R_LOG_INFO("Settings of camera %s saved: starting its recording again", camera_id.c_str());

    // Stopped WITHOUT holding _streams_mutex: that prevents a deadlock if stop() triggers callbacks that need the lock.
    // Then the motion engine's context goes: a frame that came before the stop would make it again.
    rc->stop();
    _remove_motion_work_context(camera_id);

    // Out of the list, so the next pass starts it again. Left there, it would first have to be found dead, 20 s without
    // video later, and would count as a stream failure and a reconnect. Plugins' feeds of it stay open, as in a reconnect.
    {
        std::lock_guard<std::mutex> lock(_streams_mutex);
        streams.erase(camera_id);
        _frame_feeds.camera_restarted(camera_id);
    }
    _tear_down(std::move(rc));
    return true;
}

void r_stream_keeper::_release_pictures(const string& camera_id)
{
    if(_thumb_maker)
        _thumb_maker->release(camera_id);
    if(_event_pictures)
        _event_pictures->release(camera_id);
    _release_best_frames(camera_id);
}

void r_stream_keeper::_tear_down(std::shared_ptr<r_recording_context> rc)
{
    const auto camera = rc->camera();
    _release_pictures(camera.id);
    _teardowns.push(camera.id, _display_name(camera), std::move(rc));
}

void r_stream_keeper::_client_connected_cbs(GstRTSPServer*, GstRTSPClient* client, r_stream_keeper* sk)
{
    g_signal_connect(
        client,
        "options-request",
        (GCallback)_options_cbs,
        sk
    );
}

void r_stream_keeper::_options_cbs(GstRTSPClient* client, GstRTSPContext* ctx, r_stream_keeper* sk)
{
    sk->_options_cb(client, ctx);
}

void r_stream_keeper::_options_cb(GstRTSPClient* client, GstRTSPContext* ctx)
{
    // gst-rtsp-server leaves ctx->uri NULL when the request URI doesn't parse
    // as an RTSP URL, e.g. "OPTIONS * RTSP/1.0" (curl sends that). This runs
    // before any authentication and the port listens on every interface, so
    // without these checks one unauthenticated request crashed Revere.
    if(!ctx || !ctx->uri)
        return;

    GstRTSPClientClass* klass = GST_RTSP_CLIENT_GET_CLASS(client);
    if(!klass || !klass->make_path_from_uri)
        return;
    shared_ptr<gchar> raw_path(klass->make_path_from_uri(client, ctx->uri), [](gchar* p){if(p) g_free(p);});
    if(!raw_path)
        return;
    auto path = string(raw_path.get());

    if(r_string_utils::starts_with(path, "/"))
        path = path.substr(1);

    auto parts = r_string_utils::split(path, '_');

    // playback urls look like this: the_porch_2024-12-10T12:00:00.000Z_2024-12-10T13:00:00.000Z
    if(parts.size() < 3)
        return;

    auto end_time_s = parts.back();
    parts.pop_back();

    if(!r_utils::r_time_utils::is_valid_iso_8601(end_time_s))
        return;

    auto start_time_s = parts.back();
    parts.pop_back();

    if(!r_utils::r_time_utils::is_valid_iso_8601(start_time_s))
        return;

    string friendly_name = r_string_utils::join(parts, '_');

    // Now, we have the friendly name, start time, and end time. Ultimately we need to send
    // this request to the proper r_recording_context, but to do that we need to access _streams
    // but that all happens on the thread processing our command q. So, we'll post a command to
    // it to take it from here.

    try
    {
        r_stream_keeper_cmd cmd;
        cmd.cmd = R_SK_CREATE_PLAYBACK_MOUNT;
        cmd.friendly_name = friendly_name;
        cmd.start_ts = r_time_utils::tp_to_epoch_millis(r_time_utils::iso_8601_to_tp(start_time_s));
        cmd.end_ts = r_time_utils::tp_to_epoch_millis(r_time_utils::iso_8601_to_tp(end_time_s));
        cmd.url = "/" + path;

        // Why wait here? Because we need to wait for the mount to be created before we can send the response
        // because the client might get their DESCRIBE request in before the mount is created and then we'll
        // get a failure. We dont wait forever here however, just in case (also note, wait_for() will return
        // immediately when the response is ready... so in most cases this wait will be very short).
        _cmd_q.post(cmd).wait_for(chrono::seconds(1));
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }
}

void r_stream_keeper::_create_playback_mount(const string& friendly_name, const string& url, uint64_t start_ts, uint64_t end_ts)
{
    // Any assigned camera, connected or not: playback reads only storage. Looked up among the recording contexts, a
    // camera between reconnects (its context dropped, waiting out its restart backoff) had no playback at all.
    auto camera = playback_camera(_devices.get_assigned_cameras(), friendly_name);
    if(camera.is_null())
    {
        R_LOG_ERROR("no camera for playback restream mount: %s", friendly_name.c_str());
        return;
    }
    add_playback_mount(_mounts, url, _top_dir, _devices, camera.value().id, start_ts, end_ts);
}

void r_stream_keeper::add_live_restreaming_state(GstRTSPMedia* media, std::shared_ptr<live_restreaming_state> lrs)
{
    lock_guard<mutex> g(_live_restreaming_states_lok);
    _live_restreaming_states[media] = lrs;
}

void r_stream_keeper::remove_live_restreaming_state(GstRTSPMedia* media)
{
    lock_guard<mutex> g(_live_restreaming_states_lok);
    _live_restreaming_states.erase(media);
}

void r_stream_keeper::iterate_live_restreaming_states(const std::string& camera_id, std::function<void(live_restreaming_state&)> fn)
{
    // Create a snapshot of matching states to avoid holding lock during callback
    // This prevents deadlock if fn() needs to acquire locks or perform blocking operations
    std::vector<std::shared_ptr<live_restreaming_state>> snapshot;
    {
        lock_guard<mutex> g(_live_restreaming_states_lok);
        for(auto& lrs : _live_restreaming_states)
        {
            if(lrs.second->camera_id == camera_id)
                snapshot.push_back(lrs.second);
        }
    }

    // Call fn() without holding any locks
    for(auto& lrs : snapshot)
        fn(*lrs);
}

size_t r_stream_keeper::get_motion_engine_dropped_count()
{
    return _motionEngine.get_and_reset_dropped_count();
}

size_t r_stream_keeper::get_motion_engine_queue_size() const
{
    return _motionEngine.get_queue_size();
}

r_overflow_type r_stream_keeper::get_current_overflow_flags() const
{
    return _current_overflow_flags;
}

size_t r_stream_keeper::get_total_dropped_frames() const
{
    return _total_motion_dropped + _total_restream_dropped;
}
