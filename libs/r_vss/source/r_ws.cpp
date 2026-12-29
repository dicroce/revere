
#include "r_vss/r_substream_recorder.h"
#include "r_disco/r_substream.h"
#include "r_vss/r_ws.h"
#include "r_vss/r_plugin_action_request.h"
#include "r_vss/r_plugin_setup_request.h"
#include "r_vss/r_ts_discipline.h"
#include "r_vss/r_appliance.h"
#include "r_vss/r_erase_check.h"
#include "r_vss/r_export_name.h"
#include "r_vss/r_request_origin.h"
#include <cstdlib>
#include "r_vss/r_storage_summary.h"
#include "r_vss/r_video_range.h"
#include "r_vss/r_ws_client_errors.h"
#include "r_vss/r_fmp4_window.h"
#include "r_vss/r_fmp4_reply.h"
#include "r_vss/r_export_output.h"
#include "r_vss/r_export_pieces.h"
#include "r_vss/r_export_audio.h"
#include "r_vss/r_recap.h"
#include "r_vss/r_stream_keeper.h"
#include "r_vss/r_rtsp_address.h"
#include "r_vss/r_rtsp_auth.h"
#include "r_vss/r_rtsp_logins_api.h"
#include "r_vss/r_query.h"
#include "r_vss/r_vss_utils.h"
#include "r_vss/r_camera_source_info.h"
#include "r_vss/r_motion_engine.h"
#include "r_vss/r_build_info.h"
#include "r_vss/r_storage_folder.h"
#include "r_utils/3rdparty/json/json.h"
#include "r_utils/r_time_utils.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_file.h"
#include "r_utils/r_ssl_server_socket.h"
#include "r_utils/r_local_api_token.h"
#include "r_utils/r_recorder_id.h"
#include "r_utils/r_blob_tree.h"
#include "r_utils/r_qr_code.h"
#include "r_utils/3rdparty/json/json.h"
#include "r_disco/r_camera.h"
#include "r_disco/r_url_login.h"
#include "r_disco/providers/r_onvif_provider.h"
#include "r_storage/r_storage_file.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_storage/r_ring.h"
#include "r_pipeline/r_stream_info.h"
#include "r_av/r_muxer.h"
#include "r_av/r_video_decoder.h"
#include "r_av/r_video_encoder.h"
#include "r_av/r_audio_decoder.h"
#include "r_av/r_audio_encoder.h"
#include <functional>
#include <array>
#include <fstream>
#include <filesystem>
#include <algorithm>
#include <cmath>

using namespace r_utils;
using namespace r_http;
using namespace r_disco;
using namespace r_storage;
using namespace r_av;
using namespace r_vss;
using namespace std;
using namespace std::chrono;
using namespace std::placeholders;
using json = nlohmann::json;

// What a smaller-stream setup asked for from elsewhere does here (r_substream_setup.h): it asks the camera with its
// saved credentials, as the camera's properties do, saves what it found, and starts the camera's recording again.
static substream_setup_hooks _substream_setup_hooks(r_devices& devices, r_agent& agent, r_stream_keeper& stream_keeper)
{
    substream_setup_hooks hooks;
    hooks.get_camera = [&devices](const string& camera_id) { return devices.get_camera_by_id(camera_id); };
    hooks.find = [&devices, &agent](r_camera& camera) {
        auto creds = devices.get_credentials(camera.id);
        pair<uint16_t, uint16_t> size {0, 0};
        if(!camera.video_codec.is_null() && !camera.video_codec_parameters.is_null())
            size = r_disco::main_picture_size(camera.video_codec.value(), camera.video_codec_parameters.value());
        agent.find_camera_substream(camera, creds.first, creds.second, size.first, size.second);
    };
    hooks.save_camera = [&devices](const r_camera& camera) { devices.save_camera(camera); };
    hooks.changed = [&stream_keeper](const string& camera_id) { stream_keeper.bounce(camera_id); };
    return hooks;
}

// A camera's smaller stream as a reply carries it: what /cameras says of it. sub_away: the stream isn't delivering
// video just now (the stream keeper's status), so the recording is from the main stream meanwhile. motion: where the
// keeper last found its motion; recording: the camera is being recorded, or is starting again after a change.
static json _substream_state_json(const r_camera& c, bool sub_away, const motion_source_view& motion, bool recording)
{
    const bool analysis = !c.sub_analysis.is_null() && c.sub_analysis.value() != 0;
    const auto found = motion_source_shown(analysis, recording, motion);
    return json{
        {"sub_mode", r_disco::substream_on(c) ? "on" : "off"},
        {"sub_status", c.sub_status.is_null() ? "" : c.sub_status.value()},
        {"sub_profile", c.sub_onvif_profile_token.is_null() ? "" : c.sub_onvif_profile_token.value()},
        {"record_from", r_disco::record_from_sub(c) ? "sub" : "main"},
        {"record_from_effective", recording_from_sub(c, sub_away) ? "sub" : "main"},
        // Set to find motion in the smaller stream (r_camera::sub_analysis); where it is found now, and for a camera
        // set to the smaller stream whose motion is found in main, a short code for why (motion_source_view).
        {"sub_analysis", analysis},
        {"analysis_effective", found.from_sub ? "sub" : "main"},
        {"analysis_reason", found.reason}
    };
}

// The camera with this id: 404 for one this recorder doesn't have, rather than an empty answer.
static r_camera _camera_or_404(r_devices& devices, const string& camera_id)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_http::r_http_404_exception, ("Unknown camera id: %s", camera_id.c_str()));
    return maybe_camera.value();
}

const int WEB_SERVER_PORT = 8088;
const int WEB_SERVER_TLS_PORT = 8443;

namespace {

r_server_response mcp_ok(const json& id, const json& result)
{
    r_server_response resp;
    resp.set_content_type("application/json");
    resp.set_body(json({{"jsonrpc","2.0"},{"id",id},{"result",result}}).dump());
    return resp;
}

r_server_response mcp_err(const json& id, int code, const string& msg)
{
    r_server_response resp;
    resp.set_content_type("application/json");
    resp.set_body(json({{"jsonrpc","2.0"},{"id",id},{"error",{{"code",code},{"message",msg}}}}).dump());
    return resp;
}

// Cap on exports that are queued or running at once. Each export streams and
// (optionally) re-encodes footage to a file on disk, so an unbounded number of
// enqueued jobs is a CPU/disk exhaustion vector.
constexpr size_t MAX_INFLIGHT_EXPORTS = 8;

// The camera's resolution and framerate from its last recorded key frame
// (r_vss/r_camera_source_info.h). Empty for a camera that has no recording.
camera_source_info _camera_source_info(const std::string& top_dir, const r_disco::r_camera& c)
{
    if(c.record_file_path.is_null())
        return camera_source_info();

    // Path resolution mirrors _get_storage_path() in r_query.cpp.
    const auto& rfp = c.record_file_path.value();
    std::string path = (rfp.find('/') != std::string::npos || rfp.find('\\') != std::string::npos)
        ? rfp
        : (top_dir + PATH_SLASH + "video" + PATH_SLASH + rfp);
    return read_camera_source_info(path);
}

} // namespace

template<class SOK_T>
void r_ws::_add_routes(r_http::r_web_server<SOK_T>& server)
{
    // Handlers are transport-agnostic (they take r_socket_base&); this adapts
    // them to whichever socket type the server is instantiated with, so the
    // same table serves plain HTTP and HTTPS.
    //
    // Every route requires a valid token (r_ws_auth.h) except the handful
    // registered with open_route: what a client needs before it has one.
    // (The web UI's static files are served by the server's bundle route,
    // which is open too.)
    using handler = r_http::r_server_response (r_ws::*)(r_utils::r_socket_base&, const r_http::r_server_request&);
    auto add = [this, &server](int method, const char* path, handler fn, bool requires_auth)
    {
        server.add_route(method, path,
            [this, fn, requires_auth](const r_http::r_web_server<SOK_T>&, SOK_T& conn, const r_http::r_server_request& request)
            {
                if(requires_auth)
                    _require_auth(request);
                return (this->*fn)(conn, request);
            });
    };
    auto route = [&add](int method, const char* path, handler fn) { add(method, path, fn, true); };
    auto open_route = [&add](int method, const char* path, handler fn) { add(method, path, fn, false); };

    open_route(METHOD_GET, "/version", &r_ws::_get_version);
    route(METHOD_GET, "/system_load", &r_ws::_get_system_load);
    route(METHOD_POST, "/system_load_enabled", &r_ws::_post_system_load_enabled);
    route(METHOD_GET, "/cameras", &r_ws::_get_cameras);
    route(METHOD_GET, "/contents", &r_ws::_get_contents);
    route(METHOD_GET, "/motion_events", &r_ws::_get_motion_events);
    route(METHOD_GET, "/camera_events", &r_ws::_get_camera_events);
    route(METHOD_GET, "/doorbell_presses", &r_ws::_get_doorbell_presses);
    route(METHOD_GET, "/doorbell_mail_setup", &r_ws::_get_doorbell_mail_setup);
    route(METHOD_POST, "/doorbell_mail_login", &r_ws::_post_doorbell_mail_login);
    route(METHOD_POST, "/doorbell_press_test", &r_ws::_post_doorbell_press_test);
    route(METHOD_GET, "/analytics", &r_ws::_get_analytics);
    route(METHOD_GET, "/thumbnails", &r_ws::_get_thumbnails);
    route(METHOD_GET, "/best_frames", &r_ws::_get_best_frames);
    route(METHOD_POST, "/best_frames", &r_ws::_post_best_frames);

    route(METHOD_GET, "/key_frame", &r_ws::_get_key_frame);
    route(METHOD_GET, "/recap", &r_ws::_get_recap);
    route(METHOD_GET, "/video", &r_ws::_get_video);
    route(METHOD_GET, "/jpg", &r_ws::_get_jpg);
    route(METHOD_GET, "/webp", &r_ws::_get_webp);

    route(METHOD_GET, "/create_transcode_stream", &r_ws::_get_create_transcode_stream);
    route(METHOD_GET, "/transcode", &r_ws::_get_transcode);
    route(METHOD_GET, "/transcode_fmp4", &r_ws::_get_transcode_fmp4);
    route(METHOD_GET, "/finalize_transcode_stream", &r_ws::_get_finalize_transcode_stream);

    route(METHOD_GET, "/export", &r_ws::_get_export);
    route(METHOD_GET, "/transcode_export", &r_ws::_get_transcode_export);
    route(METHOD_GET, "/export_progress", &r_ws::_get_export_progress);
    route(METHOD_GET, "/export_download", &r_ws::_get_export_download);

    route(METHOD_POST, "/mcp", &r_ws::_post_mcp);

    // "Record" web flow: discover profiles, measure bitrate + snapshot, then
    // configure the camera for recording.
    route(METHOD_GET, "/camera_profiles", &r_ws::_get_camera_profiles);
    route(METHOD_POST, "/ptz", &r_ws::_post_ptz);
    route(METHOD_POST, "/imaging", &r_ws::_post_imaging);
    route(METHOD_POST, "/reboot", &r_ws::_post_reboot);
    route(METHOD_GET, "/ptz_view/frame", &r_ws::_get_ptz_view_frame);
    route(METHOD_GET, "/measure_camera", &r_ws::_get_measure_camera);
    route(METHOD_GET, "/measure_progress", &r_ws::_get_measure_progress);
    route(METHOD_GET, "/measure_result", &r_ws::_get_measure_result);
    route(METHOD_POST, "/configure_camera", &r_ws::_post_configure_camera);
    route(METHOD_POST, "/remove_camera", &r_ws::_post_remove_camera);
    // Stop or start an added camera's recording; its recordings stay (r_camera::stopped).
    route(METHOD_POST, "/stop_camera", &r_ws::_post_stop_camera);
    route(METHOD_POST, "/start_camera", &r_ws::_post_start_camera);
    route(METHOD_POST, "/update_camera_properties", &r_ws::_post_update_camera_properties);
    route(METHOD_POST, "/camera_substream", &r_ws::_post_camera_substream);
    route(METHOD_POST, "/forget_camera", &r_ws::_post_forget_camera);
    route(METHOD_POST, "/camera_move_confirm", &r_ws::_post_camera_move_confirm);
    route(METHOD_POST, "/camera_move_dismiss", &r_ws::_post_camera_move_dismiss);
    route(METHOD_POST, "/camera_address_confirm", &r_ws::_post_camera_address_confirm);
    route(METHOD_GET, "/camera_move_policy", &r_ws::_get_camera_move_policy);
    route(METHOD_POST, "/camera_move_policy", &r_ws::_post_camera_move_policy);
    route(METHOD_GET, "/audio_policy", &r_ws::_get_audio_policy);
    route(METHOD_POST, "/audio_policy", &r_ws::_post_audio_policy);
    route(METHOD_POST, "/audio_policy_release", &r_ws::_post_audio_policy_release);
    route(METHOD_GET, "/discovery_status", &r_ws::_get_discovery_status);
    route(METHOD_POST, "/add_rtsp_camera", &r_ws::_post_add_rtsp_camera);
    route(METHOD_GET, "/storage_info", &r_ws::_get_storage_info);
    route(METHOD_GET, "/storage_summary", &r_ws::_get_storage_summary);
    route(METHOD_POST, "/storage_move", &r_ws::_post_storage_move);
    route(METHOD_POST, "/storage_change_retention", &r_ws::_post_storage_change_retention);
    route(METHOD_GET, "/storage_op", &r_ws::_get_storage_op);
    route(METHOD_POST, "/storage_op_cancel", &r_ws::_post_storage_op_cancel);
    route(METHOD_GET, "/system_plugins", &r_ws::_get_system_plugins);
    route(METHOD_POST, "/system_plugin_enabled", &r_ws::_post_system_plugin_enabled);
    route(METHOD_POST, "/system_plugin_action", &r_ws::_post_system_plugin_action);
    route(METHOD_GET, "/system_plugin_setup", &r_ws::_get_system_plugin_setup);
    route(METHOD_POST, "/system_plugin_setup", &r_ws::_post_system_plugin_setup);
    route(METHOD_GET, "/revere_cloud_install", &r_ws::_get_revere_cloud_install);
    route(METHOD_POST, "/revere_cloud_install", &r_ws::_post_revere_cloud_install);
    route(METHOD_GET, "/plugin_store", &r_ws::_get_plugin_store);
    route(METHOD_POST, "/plugin_store/open", &r_ws::_post_plugin_store_open);
    route(METHOD_POST, "/plugin_store/install", &r_ws::_post_plugin_store_install);
    route(METHOD_POST, "/plugin_store/remove", &r_ws::_post_plugin_store_remove);
    route(METHOD_POST, "/plugin_store/undo", &r_ws::_post_plugin_store_undo);
    route(METHOD_POST, "/plugin_store/restart", &r_ws::_post_plugin_store_restart);
    route(METHOD_GET, "/keep_awake", &r_ws::_get_keep_awake);
    route(METHOD_POST, "/keep_awake", &r_ws::_post_keep_awake);

    open_route(METHOD_GET, "/auth_status", &r_ws::_get_auth_status);
    open_route(METHOD_POST, "/login", &r_ws::_post_login);
    open_route(METHOD_POST, "/logout", &r_ws::_post_logout);
    // Authenticates itself: the first password may be set without a token
    // (from this machine only), a change needs a token or the current one.
    open_route(METHOD_POST, "/set_password", &r_ws::_post_set_password);
    route(METHOD_POST, "/session", &r_ws::_post_session);
    route(METHOD_GET, "/rtsp_credentials", &r_ws::_get_rtsp_credentials);

    // Per-client RTSP logins for local plugins: the local token, from this machine, and nothing else
    // (r_rtsp_logins_api.h). They check for themselves, so they are not `route`s.
    rtsp_logins_api logins_api;
    logins_api.request_token = [this](const r_http::r_server_request& request) {
        auto token = _request_token(request);
        return token.is_null() ? string() : token.value();
    };
    logins_api.is_local_token = [this](const string& token) {
        auto local = _auth.local_token();
        return !local.empty() && r_ws_auth::constant_time_equal(token, local);
    };
    add_rtsp_login_routes(server, _stream_keeper.rtsp_logins(), logins_api);
}

r_ws::r_ws(const string& top_dir, r_devices& devices, r_agent& agent, r_stream_keeper& stream_keeper) :
    _top_dir(top_dir),
    _devices(devices),
    _agent(agent),
    _stream_keeper(stream_keeper),
    _substream_setups(_substream_setup_hooks(devices, agent, stream_keeper)),
    _coverage([this](const r_disco::r_camera& camera) { return gather_coverage(_top_dir, _devices, camera, std::chrono::system_clock::now()); }),
    // Plain HTTP is always loopback only: this machine's web UI, vision, the
    // MCP bridge and plugins. HTTPS is loopback only too unless the user has
    // turned on remote access, in which case it listens on every interface so
    // vision and browsers elsewhere on the network can connect (every endpoint
    // requires a token; see r_ws_auth.h).
    _http(WEB_SERVER_PORT, "127.0.0.1"),
    _https(WEB_SERVER_TLS_PORT, _read_remote_access(top_dir) ? string() : string("127.0.0.1")),
    _password(top_dir, _auth)
{
    _remote_access_active = _read_remote_access(top_dir);
    if(_password.appliance())
        R_LOG_INFO("r_ws: appliance mode: the local web password is managed by the Revere app");
    _recorder_id = r_recorder_id::get_or_create(top_dir);

    {
        const auto config_dir = top_dir + PATH_SLASH + "config";
        try { r_fs::mkdir_p(config_dir); } catch(const std::exception& ex) { R_LOG_WARNING("r_ws: couldn't make %s: %s", config_dir.c_str(), ex.what()); }
        _reboots = make_unique<r_camera_reboots>(config_dir + PATH_SLASH + "camera_reboots.json");
        r_reboot_keeper_deps deps;
        deps.cameras = [this]() { return _devices.get_assigned_cameras(); };
        deps.camera_by_id = [this](const string& id) { return _devices.get_camera_by_id(id); };
        deps.address_held = [this](const string& id) { return !_devices.get_address_check(id).is_null(); };
        deps.check = [this](const r_disco::r_camera& c) {
            return _agent.check_reboot_support(c.ipv4.value(), c.xaddrs.value(), c.rtsp_username, c.rtsp_password, c.onvif_port, c.onvif_protocol);
        };
        deps.reboot = [this](const r_disco::r_camera& c) {
            return _agent.reboot_camera(c.ipv4.value(), c.xaddrs.value(), c.rtsp_username, c.rtsp_password, c.onvif_port, c.onvif_protocol);
        };
        deps.receiving_video = [this]() {
            map<string, bool> out;
            for(auto& s : _stream_keeper.fetch_stream_status())
                out[s.camera.id] = s.receiving_video;
            return out;
        };
        deps.failed_streams = [this]() {
            set<string> out;
            for(auto& s : _stream_keeper.fetch_stream_status())
                if(s.failed)
                    out.insert(s.camera.id);
            return out;
        };
        deps.now_ms = []() {
            return (int64_t)chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
        };
        _reboot_keeper = make_unique<r_reboot_keeper>(*_reboots, std::move(deps));
    }
    if(_recorder_id.empty())
        R_LOG_WARNING("r_ws: couldn't keep a recorder id in %s; /version reports none", top_dir.c_str());
    _add_routes(_http);
    _add_routes(_https);

    // Before any route: the request is addressed to this machine, and a changing one from a browser comes from
    // the recorder's own pages (r_request_origin.h).
    {
        const char* allowed = getenv("REVERE_ALLOWED_HOSTS");
        _own_names = r_request_origin::own_names(r_request_origin::machine_name(), allowed ? string(allowed) : string());
        const char* origins = getenv("REVERE_ALLOWED_ORIGINS");
        _allowed_origins = r_request_origin::allowed_origins(origins ? string(origins) : string());
    }
    _http.set_request_check([this](r_socket& conn, const r_server_request& request) { _check_request_origin(conn, request); });
    _https.set_request_check([this](r_ssl_server_socket& conn, const r_server_request& request) { _check_request_origin(conn, request); });

    // Cache the OS-protected master key once (used to encrypt/decrypt the system
    // password). Best-effort: if secure storage is unavailable the auth helpers
    // will fail closed (no token can be issued).
    try { _password.set_master_key(r_secure_store().get_master_key()); }
    catch(const exception& ex) { R_LOG_WARNING("r_ws: secure store unavailable, auth disabled: %s", ex.what()); }

    // No password yet: the code the web UI's first-run screen asks for.
    _password.prepare_setup_code();

    // TLS identity for the HTTPS listener: a self-signed certificate persisted
    // under <top_dir>/tls so its fingerprint stays stable for clients that pin
    // it. If this fails only the plain-HTTP listener comes up.
    try
    {
        _load_or_create_tls();
        _https.get_socket().set_config(_tls);
    }
    catch(const exception& ex)
    {
        R_LOG_ERROR("r_ws: TLS setup failed, HTTPS listener disabled: %s", ex.what());
        _tls.reset();
    }

    // Before the servers start (and before system plugins, which the stream
    // keeper starts after constructing us): local clients find it at once.
    try
    {
        _publish_local_token();
    }
    catch(const exception& ex)
    {
        R_LOG_ERROR("r_ws: could not publish the local API token; local clients (vision, MCP, plugins) will be refused: %s", ex.what());
    }

    // Load the web UI bundle if present alongside the binary (CWD is set to
    // the binary directory by _set_working_dir() before this is constructed).
    if(r_fs::file_exists("ui.rbt"))
    {
        try
        {
            ifstream f("ui.rbt", ios::binary);
            vector<uint8_t> buf((istreambuf_iterator<char>(f)), {});
            uint32_t version = 0;
            auto bundle = r_blob_tree::deserialize(buf.data(), buf.size(), version);
            _http.serve_bundle("/", bundle);
            _https.serve_bundle("/", std::move(bundle));
            R_LOG_INFO("Web UI available at http://localhost:%d/ and https://localhost:%d/", WEB_SERVER_PORT, WEB_SERVER_TLS_PORT);
        }
        catch(const exception& ex)
        {
            R_LOG_WARNING("Failed to load web UI bundle (ui.rbt): %s", ex.what());
        }
    }

    _http.start();
    if(_tls)
    {
        _https.start();
        R_LOG_INFO("r_ws: TLS certificate fingerprint (SHA-256) %s", _tls->fingerprint_sha256().c_str());
        if(_remote_access_active)
            R_LOG_INFO("r_ws: remote access ON: HTTPS listening on all interfaces, port %d", WEB_SERVER_TLS_PORT);
    }

    _export_running = true;
    _export_th = thread(&r_ws::_export_entry_point, this);

    _measure_running = true;
    for(size_t i = 0; i < MEASURE_WORKERS; ++i)
        _measure_ths.emplace_back(&r_ws::_measure_entry_point, this);

    _reboot_keeper->start();
}

r_ws::~r_ws()
{
    stop();
}

void r_ws::stop()
{
    // First: its pass reads the stream keeper and asks cameras.
    if(_reboot_keeper)
        _reboot_keeper->stop();
    if(_export_running.exchange(false))
    {
        _export_q.wake();
        _export_th.join();
    }
    if(_measure_running.exchange(false))
    {
        // Workers poll with a timeout and look at _measure_running, so no wake-up can be lost between them.
        for(auto& th : _measure_ths)
            th.join();
        _measure_ths.clear();
    }
    // A smaller-stream setup under way saves and restarts nothing from here on; the one that already began to is
    // waited for while the stream keeper's thread, which serves its restart, is still running.
    _substream_setups.stop();

    // A storage operation runs to its end (only its wait for the camera's
    // recording to finish, and a move's copy, can stop early);
    // its suspend/resume are served by the stream keeper's thread, which is
    // still running here.
    _storage_op.cancel_requested = true;
    if(_storage_th.joinable())
        _storage_th.join();
    _http.stop();
    _https.stop();

    // Withdraw the local token, but only if the file is still ours.
    auto ours = _auth.local_token();
    auto published = r_local_api_token::read(_top_dir);
    if(!ours.empty() && !published.is_null() && published.value() == ours)
        r_local_api_token::remove(_top_dir);
}

bool r_ws::_stopping() const
{
    return _http.stopping() || _https.stopping();
}

void r_ws::_publish_local_token()
{
    auto token = r_ws_auth::generate_token();
    _auth.set_local_token(token);
    r_local_api_token::write(_top_dir, token);
    R_LOG_INFO("r_ws: published local API token to %s", r_local_api_token::path(_top_dir).c_str());
}

r_nullable<string> r_ws::_request_token(const r_server_request& request)
{
    return r_web_password::request_token(request);
}

string r_ws::_peer_ip(r_socket_base& conn)
{
    return r_web_password::peer_ip(conn);
}

bool r_ws::_from_the_agent(r_socket_base& conn, const r_http::r_server_request& request, const char* route)
{
    if(!appliance())
        return false;
    auto token = _request_token(request);
    auto agent = check_agent_token(request.get_header(AGENT_TOKEN_HEADER), read_agent_token_hash(AGENT_TOKEN_HASH_FILE));
    const bool ok = from_the_appliance_agent(_auth, token, true, _peer_ip(conn), agent);
    if(!token.is_null() && _auth.is_local_token(token.value()))
        log_agent_token(agent, route, ok);
    return ok;
}

bool r_ws::_is_tls(r_socket_base& conn)
{
    return r_web_password::is_tls(conn);
}

void r_ws::_load_or_create_tls()
{
    auto dir = _top_dir + PATH_SLASH + "tls";
    auto crt_path = dir + PATH_SLASH + "server.crt";
    auto key_path = dir + PATH_SLASH + "server.key";

    if(r_fs::file_exists(crt_path) && r_fs::file_exists(key_path))
    {
        try
        {
            auto crt = r_fs::read_file(crt_path);
            auto key = r_fs::read_file(key_path);
            _tls = make_shared<r_ssl_server_config>(string(crt.begin(), crt.end()), string(key.begin(), key.end()));
            return;
        }
        catch(const exception& ex)
        {
            // Regenerate rather than refuse to start; clients that pinned the
            // old fingerprint will be asked to trust the new one.
            R_LOG_ERROR("r_ws: stored TLS certificate unusable (%s); generating a new one.", ex.what());
        }
    }

    auto pems = r_ssl_server_config::generate_self_signed("revere");
    r_fs::mkdir_p(dir);
    r_fs::atomic_write_file((const uint8_t*)pems.first.data(), pems.first.size(), crt_path);
    r_fs::atomic_write_private_file((const uint8_t*)pems.second.data(), pems.second.size(), key_path);
    _tls = make_shared<r_ssl_server_config>(pems.first, pems.second);
    R_LOG_INFO("r_ws: generated new TLS certificate, fingerprint %s", _tls->fingerprint_sha256().c_str());
}

string r_ws::get_tls_fingerprint() const
{
    return _tls ? _tls->fingerprint_sha256() : string();
}

string r_ws::get_tls_cert_pem() const
{
    return _tls ? _tls->cert_pem() : string();
}

bool r_ws::_read_remote_access(const string& top_dir)
{
    auto path = top_dir + PATH_SLASH + "web_settings.json";
    try
    {
        if(!r_fs::file_exists(path))
            return false;
        auto bytes = r_fs::read_file(path);
        auto j = json::parse(string(bytes.begin(), bytes.end()));
        return j.is_object() && j.value("remote_access", false);
    }
    catch(const exception& ex)
    {
        R_LOG_WARNING("r_ws: ignoring unreadable %s (remote access stays off): %s", path.c_str(), ex.what());
        return false;
    }
}

bool r_ws::remote_access_configured() const
{
    return _read_remote_access(_top_dir);
}

bool r_ws::appliance() const
{
    return _password.appliance();
}

bool r_ws::remote_access_active() const
{
    return _remote_access_active;
}

void r_ws::set_remote_access(bool enabled)
{
    auto path = _top_dir + PATH_SLASH + "web_settings.json";
    json j = json::object();
    try
    {
        if(r_fs::file_exists(path))
        {
            auto bytes = r_fs::read_file(path);
            auto existing = json::parse(string(bytes.begin(), bytes.end()));
            if(existing.is_object())
                j = existing;
        }
    }
    catch(...) {}
    j["remote_access"] = enabled;
    auto text = j.dump(2);
    r_fs::atomic_write_file((const uint8_t*)text.data(), text.size(), path);
    R_LOG_INFO("r_ws: remote access set %s (applies when Revere restarts)", enabled ? "on" : "off");
}

// Clamp a caller-supplied snapshot dimension into something the decode/encode
// path can actually handle. s_to_uint16() yields 0 for a missing, non-numeric
// or zero argument, and 0 propagates all the way into
// av_image_get_buffer_size(), which answers with a negative error that then
// gets read as an enormous unsigned allocation. These values arrive from HTTP
// query args — including snapshot requests relayed from the cloud, whose width
// and height come off the wire — so treat them as untrusted.
static uint16_t _clamp_snapshot_dim(uint16_t v, uint16_t fallback)
{
    constexpr uint16_t MIN_DIM = 16;
    constexpr uint16_t MAX_DIM = 8192;   // beyond any camera we support

    if(v == 0)
        return fallback;
    if(v < MIN_DIM)
        return MIN_DIM;
    if(v > MAX_DIM)
        return MAX_DIM;
    return v;
}

// /jpg calls at least this slow are logged with their time.
static constexpr long long SLOW_JPG_MS = 2000;

r_http::r_server_response r_ws::_get_jpg(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();

        if(args.find("camera_id") == end(args))
            R_STHROW(r_http_400_exception, ("Missing camera_id."));

        if(args.find("start_time") == end(args))
            R_STHROW(r_http_400_exception, ("Missing start_time."));

        // w/h are a bounding box (query_get_jpg preserves aspect ratio inside it).
        // long_edge=N is shorthand for an NxN box, i.e. "cap the longer edge at N"
        // regardless of camera orientation.
        uint16_t w = 640, h = 480;
        if(args.find("long_edge") != end(args))
        {
            uint16_t le = _clamp_snapshot_dim(request_number(args["long_edge"], "long_edge", r_string_utils::s_to_uint16), 640);
            w = le;
            h = le;
        }
        else
        {
            if(args.find("width") != end(args))
                w = _clamp_snapshot_dim(request_number(args["width"], "width", r_string_utils::s_to_uint16), 640);
            if(args.find("height") != end(args))
                h = _clamp_snapshot_dim(request_number(args["height"], "height", r_string_utils::s_to_uint16), 480);
        }

        auto t_start = steady_clock::now();
        int64_t frame_ts = 0;

        // A "now" picture can come from the camera's smaller stream: its newest key frame is held in memory, so
        // there is no disk read, and the decode is of a fraction of the pixels. Only when the box fits inside that
        // stream and has main's shape; anything else (a picture at a time, a bigger box) is main's, as before.
        const auto requested_tp = request_time(args["start_time"], "start_time");
        {
            const auto off_now_ms = duration_cast<milliseconds>(system_clock::now() - requested_tp).count();
            if(off_now_ms >= -SNAPSHOT_NOW_MS && off_now_ms <= SNAPSHOT_NOW_MS)
            {
                try
                {
                    auto sub_kf = _stream_keeper.latest_substream_key_frame(args["camera_id"]);
                    auto maybe_camera = sub_kf.is_null() ? r_nullable<r_disco::r_camera>() : _devices.get_camera_by_id(args["camera_id"]);
                    if(!maybe_camera.is_null() && r_disco::substream_on(maybe_camera.value()))
                    {
                        const auto& cam = maybe_camera.value();
                        auto main_size = (cam.video_codec.is_null() || cam.video_codec_parameters.is_null()) ?
                            std::pair<uint16_t, uint16_t>(0, 0) : r_disco::main_picture_size(cam.video_codec.value(), cam.video_codec_parameters.value());
                        if(!cam.sub_width.is_null() && !cam.sub_height.is_null() &&
                           substream_snapshot_fits(w, h, cam.sub_width.value(), cam.sub_height.value(), main_size.first, main_size.second))
                        {
                            auto jpeg = jpg_from_live_key_frame(args["camera_id"], sub_kf.value(), w, h);
                            r_server_response sub_response;
                            sub_response.set_content_type("image/jpeg");
                            sub_response.set_body(jpeg.size(), jpeg.data());
                            sub_response.add_additional_header("X-Frame-Ts", std::to_string(sub_kf.value().ts));
                            sub_response.add_additional_header("X-Stream", "sub");
                            return sub_response;
                        }
                    }
                }
                catch(const std::exception& ex)
                {
                    // Main's picture is still there.
                    R_LOG_INFO("[JPG] the substream's picture for %s didn't work (%s); using main's", args["camera_id"].c_str(), ex.what());
                }
            }
        }

        auto result = query_get_jpg(
            _top_dir,
            _devices,
            args["camera_id"],
            requested_tp,
            w,
            h,
            &frame_ts
        );

        // Only the slow ones: /jpg is called for every event frame and snapshot.
        auto elapsed_ms = (long long)duration_cast<milliseconds>(steady_clock::now() - t_start).count();
        if(elapsed_ms >= SLOW_JPG_MS)
            R_LOG_INFO("[JPG] %s at %s (%ux%u): %lld ms", args["camera_id"].c_str(), args["start_time"].c_str(), w, h, elapsed_ms);

        r_server_response response;
        response.set_content_type("image/jpeg");
        response.set_body(result.size(), result.data());
        // The key frame decoded, which can differ from start_time: callers record which frame they got.
        response.add_additional_header("X-Frame-Ts", std::to_string(frame_ts));
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }

    R_STHROW(r_http_500_exception, ("Failed to create jpg."));
}

r_http::r_server_response r_ws::_get_webp(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();

        if(args.find("camera_id") == end(args))
            R_STHROW(r_http_400_exception, ("Missing camera_id."));

        if(args.find("start_time") == end(args))
            R_STHROW(r_http_400_exception, ("Missing start_time."));

        // w/h are a bounding box (query_get_webp preserves aspect ratio inside it).
        // long_edge=N is shorthand for an NxN box, i.e. "cap the longer edge at N"
        // regardless of camera orientation.
        uint16_t w = 640, h = 480;
        if(args.find("long_edge") != end(args))
        {
            uint16_t le = _clamp_snapshot_dim(request_number(args["long_edge"], "long_edge", r_string_utils::s_to_uint16), 640);
            w = le;
            h = le;
        }
        else
        {
            if(args.find("width") != end(args))
                w = _clamp_snapshot_dim(request_number(args["width"], "width", r_string_utils::s_to_uint16), 640);
            if(args.find("height") != end(args))
                h = _clamp_snapshot_dim(request_number(args["height"], "height", r_string_utils::s_to_uint16), 480);
        }

        int64_t frame_ts = 0;
        auto result = query_get_webp(
            _top_dir,
            _devices,
            args["camera_id"],
            request_time(args["start_time"], "start_time"),
            w,
            h,
            &frame_ts
        );

        r_server_response response;
        response.set_content_type("image/webp");
        response.set_body(result.size(), result.data());
        // The key frame decoded, which can differ from start_time: callers record which frame they got.
        response.add_additional_header("X-Frame-Ts", std::to_string(frame_ts));
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }

    R_STHROW(r_http_500_exception, ("Failed to create webp."));
}

r_http::r_server_response r_ws::_get_key_frame(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();

        if(args.find("camera_id") == end(args))
            R_STHROW(r_http_400_exception, ("Missing camera_id."));

        if(args.find("start_time") == end(args))
            R_STHROW(r_http_400_exception, ("Missing start_time."));

        auto result = query_get_key_frame(
            _top_dir,
            _devices,
            args["camera_id"],
            request_time(args["start_time"], "start_time")
        );

        r_server_response response;
        response.set_content_type("application/octet-stream");
        response.set_body(result.size(), result.data());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }

    R_STHROW(r_http_500_exception, ("Failed to fetch key frame."));
}

// One recap is built at a time; a request waits up to RECAP_WAIT for the one before it.
static std::timed_mutex& _recap_lock()
{
    static std::timed_mutex lock;
    return lock;
}
static const std::chrono::seconds RECAP_WAIT(30);

r_http::r_server_response r_ws::_get_recap(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    auto args = request.get_uri().get_get_args();

    if(args.find("camera_id") == end(args) || args.find("start_time") == end(args) || args.find("end_time") == end(args))
        R_STHROW(r_http_400_exception, ("Missing camera_id, start_time or end_time."));

    std::chrono::system_clock::time_point start, end_tp;
    try
    {
        start = request_time(args["start_time"], "start_time");
        end_tp = request_time(args["end_time"], "end_time");
    }
    catch(const std::exception&)
    {
        R_STHROW(r_http_400_exception, ("Bad start_time or end_time."));
    }
    if(end_tp < start || end_tp - start > std::chrono::milliseconds(RECAP_MAX_SPAN_MS))
        R_STHROW(r_http_400_exception, ("A recap covers a span of up to an hour."));

    std::unique_lock<std::timed_mutex> lock(_recap_lock(), std::defer_lock);
    if(!lock.try_lock_for(RECAP_WAIT))
        R_STHROW(r_http_500_exception, ("Busy making another recap."));

    try
    {
        auto t_start = steady_clock::now();
        auto recap = query_get_recap(_top_dir, _devices, args["camera_id"], start, end_tp);
        auto elapsed_ms = (long long)duration_cast<milliseconds>(steady_clock::now() - t_start).count();
        R_LOG_INFO("[RECAP] %s %s to %s: %zu frames at %d fps%s, %zu bytes, %lld ms",
            args["camera_id"].c_str(), args["start_time"].c_str(), args["end_time"].c_str(),
            recap.frames, recap.fps, recap.decode_all ? " (every frame decoded)" : "", recap.mp4.size(), elapsed_ms);

        r_server_response response;
        response.set_content_type("video/mp4");
        response.set_body(recap.mp4.size(), recap.mp4.data());
        response.add_additional_header("X-Recap-Frames", std::to_string(recap.frames));
        response.add_additional_header("X-Recap-Fps", std::to_string(recap.fps));
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }

    R_STHROW(r_http_500_exception, ("Failed to make a recap."));
}

r_http::r_server_response r_ws::_get_contents(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();

        auto start_time_s = args["start_time"];

        bool input_z_time = start_time_s.find("Z") != std::string::npos;

        if(args.find("end_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing end_time."));
        
        auto end_time_s = args["end_time"];

        auto contents = query_get_contents(
            _top_dir,
            _devices,
            args["camera_id"],
            request_time(start_time_s, "start_time"),
            request_time(end_time_s, "end_time")            
        );

        json j;
        j["first_ts"] = contents.first_ts.is_null() ? "" : r_time_utils::tp_to_iso_8601(contents.first_ts.value(), input_z_time);
        j["last_ts"]  = contents.last_ts.is_null()  ? "" : r_time_utils::tp_to_iso_8601(contents.last_ts.value(),  input_z_time);
        j["segments"] = json::array();

        for(auto& s : contents.segments)
        {
            j["segments"].push_back({{"start_time", r_time_utils::tp_to_iso_8601(s.start, input_z_time)},
                                    {"end_time", r_time_utils::tp_to_iso_8601(s.end, input_z_time)}});
        }

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }

    R_STHROW(r_http_500_exception, ("Failed to get contents."));
}

// Which build this is, and which recorder, for the web UI, the cloud plugin and support:
//   {"version": "0.0.31-dirty", "build_number": 273, "build_time": "2026-10-15T20:01:02Z",
//    "git_revision": "abc1234", "build_type": "Release", "recorder_id": "0f8fad5b-d9cb-469f-a165-70867728950e",
//    "plugins": [{"name": "...", "version": "0.9.2"}]}
// A plugin that doesn't report its version has "version": null. recorder_id
// (r_utils/r_recorder_id.h) is null if it couldn't be kept. It identifies
// this recorder and proves nothing. No secrets, so no auth, like /auth_status.
r_http::r_server_response r_ws::_get_version(r_utils::r_socket_base&, const r_http::r_server_request&)
{
    try
    {
        json plugins = json::array();
        for(const auto& name : _stream_keeper.get_loaded_system_plugins())
        {
            auto v = _stream_keeper.get_system_plugin_version(name);
            plugins.push_back({{"name", name}, {"version", v.empty() ? json(nullptr) : json(v)}});
        }

        json j = {
            {"version", revere_version()},
            {"build_number", revere_build_number()},
            {"build_time", revere_build_time()},
            {"git_revision", revere_git_revision()},
            {"build_type", revere_build_type()},
            {"recorder_id", _recorder_id.empty() ? json(nullptr) : json(_recorder_id)},
            {"plugins", plugins}
        };

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }

    R_STHROW(r_http_500_exception, ("Failed to get version."));
}

static json _coverage_json(const coverage_cache& cache, const string& camera_id)
{
    auto cov = cache.get(camera_id);
    if(!cov)
        return nullptr;
    json gaps = json::array();
    for(const auto& g : cov->gaps)
        gaps.push_back({
            {"start_ms", std::chrono::duration_cast<std::chrono::milliseconds>(g.start.time_since_epoch()).count()},
            {"end_ms", std::chrono::duration_cast<std::chrono::milliseconds>(g.end.time_since_epoch()).count()}});
    return {{"recorded_s", cov->recorded.count()}, {"window_s", cov->window.count()}, {"gaps", gaps}};
}

// Revere's own pressure (r_pressure.h): the level, why, each signal's state (unknown where nothing reports it), the
// machine's CPU busy fraction now and its 95th percentile over the last day, and the cores, with "enabled": true.
// What a plugin gets from get_pressure(); the desktop and the web read it for their own displays. Off (the default,
// r_pressure.h): only {"enabled": false}, and nothing samples the CPU.
r_http::r_server_response r_ws::_get_system_load(r_utils::r_socket_base&, const r_http::r_server_request&)
{
    try
    {
        auto pressure = _stream_keeper.pressure_json();
        auto body = pressure.empty() ? json::object() : json::parse(pressure, nullptr, false);
        if(!body.is_object())
            body = json::object();
        body["enabled"] = !pressure.empty();
        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(body.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }

    R_STHROW(r_http_500_exception, ("Failed to get the system load."));
}

r_http::r_server_response r_ws::_get_cameras(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto cameras = query_get_cameras(_devices);

        // Live recording health, keyed by camera id (assigned cameras only). Lets
        // the UI show a real connected/not-connected indicator like the desktop.
        std::map<std::string, r_stream_status> status_by_id;
        for(auto& s : _stream_keeper.fetch_stream_status())
            status_by_id[s.camera.id] = s;

        json j;
        j["cameras"] = json::array();

        // Starts a read of one camera's recording when one is due; this answer uses what the last reads found.
        _coverage.poll(cameras);
        const auto now_wall = std::chrono::system_clock::now();
        const auto day_ago = now_wall - std::chrono::hours(24);
        const auto& health = _stream_keeper.health_events();

        for(auto stored : cameras)
        {
            // While its smaller stream is being set up from elsewhere, the camera reads as that: sub_status "pending".
            auto c = _substream_setups.view(stored);
            bool do_motion_detection = (c.do_motion_detection.is_null())?false:c.do_motion_detection.value();
            auto src = _camera_source_info(_top_dir, c);
            const auto& res = src.resolution;

            bool receiving_video = false;
            bool sub_fresh = false;
            std::string mount;
            std::string sub_mount;
            std::string id_mount;
            std::string sub_id_mount;
            bool sub_away = false;
            int64_t sub_retry_in_ms = 0;
            string sub_file_note;
            motion_source_view motion_view;
            // Being recorded (a status that isn't a failure), or starting again after a change made from elsewhere.
            bool recording_now = _substream_setups.restarting(c.id);
            const bool sub_analysis_on = !c.sub_analysis.is_null() && c.sub_analysis.value() != 0;
            bool stream_failed = false;
            int64_t storage_write_lag_ms = 0;
            int64_t storage_timeline_lag_ms = 0;
            json camera_events = nullptr;
            json motion_tier = nullptr;
            json ingest_lag = nullptr;
            json recording_clock = nullptr;
            json rtsp_login = nullptr;
            auto sit = status_by_id.find(c.id);
            if(sit != status_by_id.end())
            {
                if(sit->second.rtsp_login_known)
                    rtsp_login = {
                        {"schemes", sit->second.rtsp_login_schemes},
                        {"unencrypted", sit->second.rtsp_login_in_the_clear},
                        {"message", sit->second.rtsp_login_in_the_clear ? string(rtsp_login_message()) : string()}
                    };
                receiving_video = sit->second.receiving_video;
                sub_fresh = sit->second.sub_fresh;
                sub_away = sit->second.sub_away;
                motion_view = sit->second.motion_view;
                recording_now = recording_now || !sit->second.failed;
                sub_retry_in_ms = sit->second.sub_retry_in_ms;
                sub_file_note = sit->second.sub_file_note;
                mount = sit->second.mount;
                sub_mount = sit->second.sub_mount;
                id_mount = sit->second.id_mount;
                sub_id_mount = sit->second.sub_id_mount;
                stream_failed = sit->second.failed;
                storage_write_lag_ms = sit->second.storage_write_lag_ms;
                storage_timeline_lag_ms = sit->second.storage_timeline_lag_ms;
                recording_clock = recording_clock_json(sit->second.receiving_video, sit->second.clock_drift_ms,
                                                       sit->second.clock_anchored_at_ms, sit->second.clock_jumps);
                if(sit->second.has_camera_events)
                {
                    const auto& oe = sit->second.camera_events;
                    camera_events = {
                        {"source", oe.source},
                        {"up", oe.up},
                        {"state", oe.state},
                        {"port", oe.port},
                        {"motion_topic", oe.motion_topic},
                        {"classes", oe.classes},
                        {"last_event_ms", oe.last_event_ms},
                        {"failures", oe.failures},
                        {"last_error", oe.last_error}
                    };
                }
                const auto& il = sit->second.ingest_lag;
                ingest_lag = {
                    {"lag_ms", il.lag_ms},
                    {"behind_for_ms", il.behind_for_ms},
                    {"rate", il.rate},
                    {"lagging", il.lagging},
                    {"episodes", il.episodes},
                    {"lag_reconnects_1h", sit->second.lag_reconnects_1h},
                    {"falling_behind", sit->second.falling_behind},
                    {"message", sit->second.falling_behind ? lag_flag_message(sit->second.camera) : string()}
                };
                const auto& mt = sit->second.motion_tier;
                motion_tier = {
                    {"tier", mt.tier},
                    {"automatic", mt.automatic},
                    {"reason", mt.reason},
                    {"checked", mt.checked},
                    {"matched", mt.matched},
                    {"person_checked", mt.person_checked},
                    {"person_matched", mt.person_matched}
                };
            }

            // An address change for this camera, held (waiting for the user, or
            // to be followed) or followed; null when none.
            // A different device answers at the camera's address (r_disco/r_address_check.h): the camera is stopped
            // until a person confirms it is theirs (POST /camera_address_confirm with this since_ms); null when not.
            json address_check = nullptr;
            auto check_n = _devices.get_address_check(c.id);
            if(!check_n.is_null())
                address_check = {{"ipv4", check_n.value().ipv4}, {"since_ms", check_n.value().since_ms},
                                 {"message", r_disco::address_check_message()}};
            json camera_move = nullptr;
            auto move_n = _devices.get_camera_move(c.id);
            if(!move_n.is_null())
            {
                const auto& mv = move_n.value();
                camera_move = {
                    {"status", mv.status},
                    {"old_ipv4", mv.old_ipv4},
                    {"new_ipv4", mv.new_ipv4},
                    {"old_port", mv.old_port},
                    {"new_port", mv.new_port},
                    {"seen_at_ms", mv.seen_at_ms},
                    {"followed_at_ms", mv.followed_at_ms},
                    {"message", r_disco::camera_move_message(mv)}
                };
                // Why a held move isn't followed yet (r_disco::hold_reason_for);
                // left out until the first check.
                if(mv.status == "held" && !mv.hold_reason.empty())
                    camera_move["hold_reason"] = mv.hold_reason;
                // How the camera's MAC compared at the new address, on a followed move (r_disco::mac_check_for).
                if(mv.status == "followed" && !mv.mac_check.empty())
                    camera_move["mac_check"] = mv.mac_check;
            }

            j["cameras"].push_back(
                {
                    {"id", c.id},
                    {"camera_name", (c.camera_name.is_null())?"":c.camera_name.value()},
                    {"friendly_name", (c.friendly_name.is_null())?"":c.friendly_name.value()},
                    {"ipv4", (c.ipv4.is_null())?"":c.ipv4.value()},
                    {"manufacturer", (c.manufacturer.is_null())?"":c.manufacturer.value()},
                    {"model", (c.model.is_null())?"":c.model.value()},
                    {"firmware_version", (c.firmware_version.is_null())?"":c.firmware_version.value()},
                    // Never with a login in it: that's kept with the camera's credentials.
                    {"rtsp_url", (c.rtsp_url.is_null())?"":r_disco::split_url_login(c.rtsp_url.value()).url},
                    {"video_codec", (c.video_codec.is_null())?"":c.video_codec.value()},
                    {"audio_codec", (c.audio_codec.is_null())?"":c.audio_codec.value()},
                    {"state", c.state},
                    // Stopped (POST /stop_camera): not recording, on purpose, until started again. By whom
                    // ("person", "agent" or "plugin", r_erase_check.h caller_kind; "desktop", the recorder's own
                    // window) and when (ms since the epoch);
                    // "" and 0 while it isn't stopped.
                    {"stopped", c.stopped},
                    {"stopped_by", c.stopped_by},
                    {"stopped_at_ms", c.stopped_at_ms},
                    // Rebooting it (r_camera_reboots.h): whether its login may, the auto-reboot preference, its last
                    // reboot and the wait before the next. What's kept; the camera isn't asked.
                    {"reboot", _reboot_keeper->state(c.id)},
                    {"do_motion_detection", do_motion_detection},
                    {"do_motion_pruning", (c.do_motion_pruning.is_null())?false:c.do_motion_pruning.value()},
                    {"min_continuous_recording_hours", (c.min_continuous_recording_hours.is_null())?24:c.min_continuous_recording_hours.value()},
                    {"record_file_path", (c.record_file_path.is_null())?"":c.record_file_path.value()},
                    {"receiving_video", receiving_video},
                    {"storage_write_lag_ms", storage_write_lag_ms},
                    {"storage_timeline_lag_ms", storage_timeline_lag_ms},
                    {"stream_failed", stream_failed},
                    {"manual", (c.xaddrs.is_null() && !c.rtsp_url.is_null())},
                    {"width", res.is_null() ? 0 : res.value().first},
                    {"height", res.is_null() ? 0 : res.value().second},
                    // 0 / "" when unknown, like width/height.
                    {"fps", src.framerate.is_null() ? 0.0 : (double)src.framerate.value()},
                    {"onvif_profile", (c.onvif_profile_token.is_null())?"":c.onvif_profile_token.value()},
                    // Where the camera's ONVIF device service last answered; 0 / "" when unknown.
                    {"onvif_port", (c.onvif_port.is_null())?0:c.onvif_port.value()},
                    {"onvif_protocol", (c.onvif_protocol.is_null())?"":c.onvif_protocol.value()},
                    // The substream (r_camera::sub_*): sub_mode "on" or "off", sub_status "ok",
                    // "pending" or "none:<reason>"; "" / 0 when unknown.
                    {"sub_mode", r_disco::substream_on(c)?"on":"off"},
                    {"sub_status", (c.sub_status.is_null())?"":c.sub_status.value()},
                    {"sub_profile", (c.sub_onvif_profile_token.is_null())?"":c.sub_onvif_profile_token.value()},
                    {"sub_codec", (c.sub_video_codec.is_null())?"":c.sub_video_codec.value()},
                    {"sub_width", (c.sub_width.is_null())?0:c.sub_width.value()},
                    {"sub_height", (c.sub_height.is_null())?0:c.sub_height.value()},
                    // Why the smaller stream isn't recorded although it works, for a person to read: the file it needs
                    // is another camera's recording. "" otherwise.
                    {"sub_file_note", sub_file_note},
                    // Set to find motion in the smaller stream (r_camera::sub_analysis). That is the setting: where
                    // motion is found now is analysis_effective, "main" or "sub", and analysis_reason says why it is
                    // main for a camera set to the smaller stream ("" otherwise): "substream_off", "substream_down",
                    // "motion_off", "camera_motion", "size_unknown", "shape", "key_frames" (motion_on_sub_blocker), or
                    // "starting" while the smaller stream proves steady (seconds), or "not_recording".
                    {"sub_analysis", sub_analysis_on},
                    {"analysis_effective", motion_source_shown(sub_analysis_on, recording_now, motion_view).from_sub ? "sub" : "main"},
                    {"analysis_reason", motion_source_shown(sub_analysis_on, recording_now, motion_view).reason},
                    // The substream ring got a frame within the last few seconds (r_substream_recorder::fresh):
                    // /video?stream=sub has live video.
                    {"sub_fresh", sub_fresh},
                    // The camera's live restream mounts (rtsp://<revere>:<rtsp port><path>): the main stream's and
                    // the smaller stream's; "" until each is up. Use sub_mount only with sub_fresh, and check the
                    // stream's size: a request for a path that isn't mounted can reach main's.
                    {"mount", mount},
                    {"sub_mount", sub_mount},
                    // The same two by camera id: "/camera/<id>" and "/camera/<id>/sub". They stay put when the camera
                    // is renamed, so a client can save them; "" with the mounts above.
                    {"mount_by_id", id_mount},
                    {"sub_mount_by_id", sub_id_mount},
                    // The camera's ONVIF event subscription; null when it has none.
                    {"camera_events", camera_events},
                    // An address change (r_disco/r_camera_move.h): held or followed; null when none.
                    {"camera_move", camera_move},
                    {"address_check", address_check},
                    // "auto", "1", "2" or "3": where motion and object classes come from.
                    {"motion_tier_setting", (c.motion_tier.is_null())?"auto":c.motion_tier.value()},
                    // "camera" or "doorbell" (r_disco::camera_kind): what it was set to, or what its model says.
                    {"kind", r_disco::camera_kind(c)},
                    // Which stream it records from, as it was set: "main" or "sub". "sub" only takes effect while
                    // record_from_available (the camera's smaller stream works).
                    {"record_from", r_disco::record_from_sub(c) ? "sub" : "main"},
                    {"record_from_available", substream_usable(c)},
                    // "sub" while it records from the smaller stream, "main" otherwise: set to "sub" with the smaller
                    // stream away, it records from main (and says so below) and goes back when the stream does.
                    {"record_from_effective", recording_from_sub(c, sub_away) ? "sub" : "main"},
                    {"record_from_note", !(r_disco::record_from_sub(c) && !recording_from_sub(c, sub_away)) ? string() :
                        (sub_away ? string("Set to record from the smaller stream, which isn't delivering video: recording from the main stream, and trying the smaller one again in about ") +
                                        to_string((sub_retry_in_ms + 59999) / 60000) + " minutes." :
                                    string("Set to record from the smaller stream, which isn't available now: recording from the main stream."))},
                    // What a person set it to; null until someone chooses.
                    {"kind_setting", c.kind.is_null() ? json(nullptr) : json(c.kind.value())},
                    // A doorbell's press source (r_disco::camera_press_source): "onvif" or "reolink_email".
                    {"press_source", r_disco::camera_press_source(c)},
                    // Whether a person can talk through it (its ONVIF backchannel, r_talk_manager.h): true or false,
                    // or null until revere has asked it.
                    {"talk", [&]() { auto t = _stream_keeper.talk_capable(c.id); return t < 0 ? json(nullptr) : json(t == 1); }()},
                    // The tier in use now and why; null while not recording.
                    {"motion_tier", motion_tier},
                    // How far its frames reach us behind live; null while not recording.
                    {"ingest_lag", ingest_lag},
                    // The logins its stream's address offered when it was last started (r_rtsp_login.h): schemes (lower
                    // case), and unencrypted with a message when Basic is the best of them, so the password crosses
                    // the network readable; null until the camera has answered.
                    {"rtsp_login", rtsp_login},
                    // Its clock against ours, which the recording is corrected for (r_ts_discipline): drift_ms
                    // (negative: the camera's clock is fast), since_ms (when it started building up: the stream's
                    // start or the clock's last jump) and jumps; null while not recording.
                    {"recording_clock", recording_clock},
                    // What its stream went through in the last 24 hours, counted since revere started
                    // (counted_since_ms: when; a shorter time than a day means the counts are partial).
                    {"lag_reconnects_24h", health.count_since(c.id, health_event::lag_reconnect, day_ago)},
                    {"stream_failures_24h", health.count_since(c.id, health_event::stream_failure, day_ago)},
                    {"stalls_24h", health.count_since(c.id, health_event::stall, day_ago)},
                    {"counted_since_ms", std::chrono::duration_cast<std::chrono::milliseconds>(health.started_at().time_since_epoch()).count()},
                    // How much of the last day the recording covers, from its own segments: recorded_s, window_s
                    // (24 hours, or less when recording began later) and the longest gaps (start_ms, end_ms),
                    // oldest first; null until it has been read.
                    {"coverage_24h", _coverage_json(_coverage, c.id)}
                }
            );
        }

        // This build's version (git describe), so clients such as the cloud
        // plugin can report it. /version has the build number and time too.
        j["version"] = revere_version();

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }

    R_STHROW(r_http_500_exception, ("Failed to get cameras."));
}

static float _compute_framerate(const r_blob_tree& bt)
{
    if(!bt.has_key("frames"))
        R_THROW(("Blob tree missing frames array."));

    auto frame_count = bt.at("frames").size();

    int64_t last_video_ts = 0;
    bool has_last_video_ts = false;;

    vector<int64_t> deltas;

    for(size_t fi = 0; fi < frame_count; ++fi)
    {
        if(!bt.at("frames").has_index(fi))
            R_THROW(("Blob tree missing frame."));

        if(!bt.at("frames").at(fi).has_key("stream_id"))
            R_THROW(("Blob tree missing stream_id."));

        auto stream_id = bt.at("frames").at(fi).at("stream_id").get_value<int>();
        if(stream_id == r_storage::R_STORAGE_MEDIA_TYPE_VIDEO)
        {
            if(!bt.at("frames").at(fi).has_key("ts"))
                R_THROW(("Blob tree missing ts."));

            auto ts = bt.at("frames").at(fi).at("ts").get_value<int64_t>();

            if(has_last_video_ts && (ts > last_video_ts))
                deltas.push_back(ts - last_video_ts);

            last_video_ts = ts;
            has_last_video_ts = true;
        }
    }

    // Need at least one inter-frame delta to average; otherwise the division
    // below is a divide-by-zero (SIGFPE). Reachable when a piece has 0 or 1 video
    // frames, or non-increasing timestamps.
    if(deltas.empty())
        R_THROW(("Cannot compute framerate: no usable video frame deltas."));

    int64_t avg_delta = (std::accumulate(begin(deltas), end(deltas), (int64_t)0, [](int64_t a, int64_t b) {return a + b;}) / deltas.size());

    return (float)1000 / (float)avg_delta;
}

// Drops frames already written by an earlier export piece (see _export()). Tracks the
// last accepted timestamp per stream; a frame is accepted only if it is strictly later.
struct export_ts_filter
{
    bool has_video = false, has_audio = false;
    int64_t last_video = 0, last_audio = 0;

    bool accept(int sid, int64_t ts)
    {
        bool& has = (sid == r_storage::R_STORAGE_MEDIA_TYPE_VIDEO) ? has_video : has_audio;
        int64_t& last = (sid == r_storage::R_STORAGE_MEDIA_TYPE_VIDEO) ? last_video : last_audio;
        if(has && ts <= last)
            return false;
        has = true;
        last = ts;
        return true;
    }
};

static void _check_timestamps(const r_blob_tree& bt)
{
    if(!bt.has_key("frames"))
        R_THROW(("Blob tree missing frames array."));

    auto frame_count = bt.at("frames").size();

    int64_t last_video_ts = 0;
    bool has_last_video_ts = false;;

    for(size_t fi = 0; fi < frame_count; ++fi)
    {
        if(!bt.at("frames").has_index(fi))
            R_THROW(("Blob tree missing frame."));

        if(!bt.at("frames").at(fi).has_key("stream_id"))
            R_THROW(("Blob tree missing stream_id."));

        auto stream_id = bt.at("frames").at(fi).at("stream_id").get_value<int>();
        if(stream_id == r_storage::R_STORAGE_MEDIA_TYPE_VIDEO)
        {
            if(!bt.at("frames").at(fi).has_key("ts"))
                R_THROW(("Blob tree missing ts."));

            auto ts = bt.at("frames").at(fi).at("ts").get_value<int64_t>();

            if(has_last_video_ts)
            {
                if(ts < last_video_ts)
                    R_THROW(("Timestamp is not monotonically increasing."));
            }

            last_video_ts = ts;
            has_last_video_ts = true;
        }
    }
}

// Says how an export carries the camera's audio when it isn't copied as stored.
static void _log_export_audio(const string& job_id, const string& codec_name, const r_export_audio& audio)
{
    if(audio.what() == r_export_audio::mode::aac)
        R_LOG_INFO("[EXPORT] Job %s: the camera's %s audio is encoded as AAC for this file type.", job_id.c_str(), codec_name.c_str());
    else if(audio.what() == r_export_audio::mode::drop)
        R_LOG_WARNING("[EXPORT] Job %s: exported without audio: %s.", job_id.c_str(), audio.why_dropped().c_str());
}

// A new export's place among those in progress, with the file it will leave: /export_download finds the file here, for
// a plain export and a transcoded one alike. Throws when too many are running.
void r_ws::_admit_export(const export_job& job)
{
    lock_guard<mutex> lock(_export_progress_mutex);

    size_t inflight = 0;
    for(const auto& kv : _export_progress)
        if(kv.second.percent_complete < 100) ++inflight;
    if(inflight >= MAX_INFLIGHT_EXPORTS)
        R_THROW(("Too many exports in progress; try again later."));

    auto& p = _export_progress[job.id];
    p.percent_complete = 0;
    p.completed_at = {};
    p.file_path = job.exports_path + PATH_SLASH + job.file_name;
}

// While the export runs. 100 is left to _export_entry_point(), once the file is written and renamed (or the job
// failed): the last piece is read well before that, and a client that downloads at 100% must find the file there.
void r_ws::_set_export_percent(const string& job_id, int percent)
{
    lock_guard<mutex> lock(_export_progress_mutex);
    auto it = _export_progress.find(job_id);
    if(it != _export_progress.end())
        it->second.percent_complete = min(percent, 99);
}

void r_ws::_export_entry_point()
{
    while(true)
    {
        auto item = _export_q.poll();
        if(item.is_null())
            break;

        auto job = item.value();
        auto job_id = job.id;

        bool failed = false;
        try
        {
            if(job.type == export_type::standard)
                _export(job);
            else
                _transcode_export(job);
        }
        catch(const exception& ex)
        {
            failed = true;
            R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
        }

        {
            lock_guard<mutex> lock(_export_progress_mutex);
            auto it = _export_progress.find(job_id);
            if(it != _export_progress.end())
            {
                it->second.percent_complete = 100;
                it->second.completed_at = steady_clock::now();
                it->second.failed = failed;
            }
            auto cutoff = steady_clock::now() - minutes(5);
            for(auto it2 = _export_progress.begin(); it2 != _export_progress.end(); )
            {
                if(it2->second.percent_complete == 100 && it2->second.completed_at < cutoff)
                    it2 = _export_progress.erase(it2);
                else
                    ++it2;
            }
        }
    }
}

r_http::r_server_response r_ws::_get_export(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto exports_path = _top_dir + PATH_SLASH + "exports";
        if(!r_fs::file_exists(exports_path))
            r_fs::mkdir(exports_path);

        auto args = request.get_uri().get_get_args();

        if(args.find("camera_id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));
        if(args.find("start_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing start_time."));
        if(args.find("end_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing end_time."));
        if(args.find("file_name") == args.end())
            R_STHROW(r_http_400_exception, ("Missing file name."));
        if(!is_safe_export_filename(args["file_name"]))
            R_STHROW(r_http_400_exception, ("Invalid file_name."));
        _camera_or_404(_devices, args["camera_id"]);

        export_job job;
        job.id = r_uuid::generate();
        job.type = export_type::standard;
        job.camera_id = args["camera_id"];
        job.start_time = request_time(args["start_time"], "start_time");
        job.end_time = request_time(args["end_time"], "end_time");
        job.file_name = args["file_name"];
        job.exports_path = exports_path;

        _admit_export(job);

        _export_q.post(job);

        json j;
        j["id"] = job.id;

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }

    R_STHROW(r_http_500_exception, ("Failed to enqueue export."));
}

void r_ws::_export(export_job& job)
{
    r_export_output output(job.exports_path, job.file_name);   // before the muxer: see r_export_output

    r_muxer muxer(output.temp_path());
    muxer.enable_faststart();

    int64_t ts_first_frame = 0;

    // query_get_video() backs up to the key frame before each piece's start, so every
    // piece after the first begins with frames the previous piece already wrote. Writing
    // them again sends DTS backwards, the muxer throws, and the whole piece used to be
    // dropped: exports lost every other piece. Skip anything at or before the
    // last timestamp written for that stream.
    export_ts_filter ts_filter;

    unique_ptr<r_export_audio> audio;

    // A short piece at a time: see EXPORT_PIECE.
    r_export_pieces pieces(job.start_time, job.end_time);
    system_clock::time_point rs, re;
    while(pieces.next(rs, re))
    {
        if(!_export_running) break;

        auto qr_buffer = query_get_video(_top_dir, _devices, job.camera_id, rs, re);
        _set_export_percent(job.id, pieces.percent_done());

        try
        {
            uint32_t version = 0;
            auto bt = r_blob_tree::deserialize(qr_buffer.data(), qr_buffer.size(), version);
            qr_buffer = vector<uint8_t>();

            // No frames: a gap in the recording. Nothing to write, and nothing went wrong.
            if(!bt.has_key("frames"))
                continue;

            _check_timestamps(bt);

            if(!output.is_open())
            {
                if(!bt.has_key("has_audio"))
                    R_THROW(("Blob tree missing audio indicator."));

                bool has_audio = (bt["has_audio"].get_string() == "true")?true:false;

                if(!bt.has_key("video_codec_name"))
                    R_THROW(("Blob tree missing video codec name."));

                auto video_codec_name = bt["video_codec_name"].get_string();

                if(!bt.has_key("video_codec_parameters"))
                    R_THROW(("Blob tree missing video codec parameters."));

                auto video_codec_parameters = bt["video_codec_parameters"].get_string();

                string audio_codec_name, audio_codec_parameters;
                if(has_audio)
                {
                    if(!bt.has_key("audio_codec_name"))
                        R_THROW(("Blob tree missing audio codec name but has audio!"));
                    audio_codec_name = bt["audio_codec_name"].get_string();

                    if(!bt.has_key("audio_codec_parameters"))
                        R_THROW(("Blob tree missing audio codec parameters but has audio!"));
                    audio_codec_parameters = bt["audio_codec_parameters"].get_string();
                }

                auto fr = r_pipeline::get_video_codec_framerate(video_codec_parameters);

                if(fr.is_null())
                    fr.set_value(_compute_framerate(bt));

                auto video_codec_id = r_av::encoding_to_av_codec_id(video_codec_name);

                if(video_codec_id == AV_CODEC_ID_H264)
                {
                    auto maybe_sps = r_pipeline::get_h264_sps(video_codec_parameters);
                    if(!maybe_sps.is_null())
                    {
                        auto sps_info = r_pipeline::parse_h264_sps(maybe_sps.value());
                        muxer.add_video_stream(av_d2q(fr.value(), 10000), video_codec_id, sps_info.width, sps_info.height, sps_info.profile_idc, sps_info.level_idc);
                    }
                    auto maybe_pps = r_pipeline::get_h264_pps(video_codec_parameters);
                    muxer.set_video_extradata(r_pipeline::make_h264_extradata(maybe_sps, maybe_pps));
                }
                else if(video_codec_id == AV_CODEC_ID_HEVC)
                {
                    auto maybe_vps = r_pipeline::get_h265_vps(video_codec_parameters);
                    auto maybe_sps = r_pipeline::get_h265_sps(video_codec_parameters);
                    if(!maybe_sps.is_null())
                    {
                        auto sps_info = r_pipeline::parse_h265_sps(maybe_sps.value());
                        muxer.add_video_stream(av_d2q(fr.value(), 10000), video_codec_id, sps_info.width, sps_info.height, sps_info.profile_idc, sps_info.level_idc);
                    }
                    auto maybe_pps = r_pipeline::get_h265_pps(video_codec_parameters);
                    muxer.set_video_extradata(r_pipeline::make_h265_extradata(maybe_vps, maybe_sps, maybe_pps));
                }

                if(has_audio)
                {
                    audio = make_unique<r_export_audio>(audio_codec_name, audio_codec_parameters, job.file_name);
                    _log_export_audio(job.id, audio_codec_name, *audio);
                    audio->add_stream(muxer);
                }

                muxer.open();
                output.opened();
            }

            auto n_frames = bt["frames"].size();
            for(size_t fi = 0; fi < n_frames; ++fi)
            {
                if(!bt["frames"].has_index(fi))
                    R_THROW(("Blob tree missing frame."));
                if(!bt["frames"][fi].has_key("stream_id"))
                    R_THROW(("Blob tree missing stream id."));

                auto sid = bt["frames"][fi]["stream_id"].get_value<int>();

                if(!bt["frames"][fi].has_key("key"))
                    R_THROW(("Blob tree missing key."));

                auto key = (bt["frames"][fi]["key"].get_string() == "true");

                if(!bt["frames"][fi].has_key("data"))
                    R_THROW(("Blob tree missing data."));

                auto frame = bt["frames"][fi]["data"].get_blob();

                if(!bt["frames"][fi].has_key("ts"))
                    R_THROW(("Blob tree missing ts."));

                auto ts = bt["frames"][fi]["ts"].get_value<int64_t>();

                if(!ts_filter.accept(sid, ts))
                    continue;

                if(ts_first_frame == 0)
                    ts_first_frame = ts;

                if(sid == R_STORAGE_MEDIA_TYPE_VIDEO)
                    muxer.write_video_frame(frame.data(), frame.size(), ts-ts_first_frame, ts-ts_first_frame, {1, 1000}, key);
                else if(sid == R_STORAGE_MEDIA_TYPE_AUDIO && audio)
                    audio->write(muxer, frame.data(), frame.size(), ts-ts_first_frame);
            }
        }
        catch(const exception& ex)
        {
            R_LOG_WARNING("_export(): skipping piece [%s -> %s]: %s",
                r_time_utils::tp_to_iso_8601(rs, false).c_str(),
                r_time_utils::tp_to_iso_8601(re, false).c_str(),
                ex.what()
            );
            output.skipped(ex.what());
        }
    }

    if(output.is_open() && audio)
        audio->flush(muxer);

    output.finish(muxer);
}

r_http::r_server_response r_ws::_get_analytics(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();

        if(args.find("camera_id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));

        if(args.find("start_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing start_time."));

        auto start_time_s = args["start_time"];
        auto start_tp = request_time(start_time_s, "start_time");

        if(args.find("end_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing end_time."));

        auto end_time_s = args["end_time"];
        auto end_tp = request_time(end_time_s, "end_time");

        // Check for optional stream_tag parameter
        r_nullable<string> stream_tag;
        if(args.find("stream_tag") != args.end()) {
            stream_tag.set_value(args["stream_tag"]);
        }

        // With the events that began before the window and are still going at its start (r_query.h).
        auto analytics_data = query_get_analytics_reaching(_top_dir, _devices, args["camera_id"], start_tp, end_tp, stream_tag);

        json j;
        j["analytics"] = json::array();

        for(const auto& entry : analytics_data)
        {
            // Parse the JSON data and extract the analytics object
            try {
                auto parsed = json::parse(entry.json_data);
                if(parsed.contains("analytics")) {
                    j["analytics"].push_back(parsed["analytics"]);
                }
            } catch(const exception&) {
                // Skip entries that don't parse or don't contain analytics
            }
        }

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }

    R_STHROW(r_http_500_exception, ("Failed to query analytics."));
}


// A camera's thumbnail strip for a span, all in one answer (r_storage/r_thumb_storage_file.h): for each picture its time
// (8 bytes, ms since the epoch, big-endian), the length of what is known of it (2 bytes, big-endian) and that as JSON
// ({"why":"coverage","w":320,"h":180,...}: thumbnail_about), the length of its image (4 bytes, big-endian) and its image
// (a WebP; a JPEG from a file written before pictures were kept as WebP: its first bytes say which).
// every_s thins it to at most one picture per that many seconds, for a wide span. An empty body when there are none.
// X-Strip-From says where the camera's strip begins, so an empty answer for an older time is known to be "no strip
// then". kind=events gives the camera's event pictures in the same form.
r_http::r_server_response r_ws::_get_thumbnails(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();

        if(args.find("camera_id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));

        if(args.find("start_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing start_time."));
        auto start_tp = request_time(args["start_time"], "start_time");

        if(args.find("end_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing end_time."));
        auto end_tp = request_time(args["end_time"], "end_time");

        int64_t every_s = 0;
        if(args.find("every_s") != args.end())
        {
            const auto& text = args["every_s"];
            if(text.empty() || text.size() > 6 || text.find_first_not_of("0123456789") != string::npos)
                R_STHROW(r_http_400_exception, ("every_s must be a whole number of seconds."));
            every_s = stoll(text);
        }

        // kind=events reads the camera's event pictures (the frames its motion and object detection decoded) in place
        // of its strip. Each picture says why it was kept either way.
        bool event_pictures = false;
        if(args.find("kind") != args.end())
        {
            if(args["kind"] == "events")
                event_pictures = true;
            else if(args["kind"] != "coverage")
                R_STHROW(r_http_400_exception, ("kind must be coverage or events."));
        }

        auto strip = query_get_thumbnails(_top_dir, _devices, args["camera_id"], start_tp, end_tp, every_s * 1000, event_pictures);
        const auto& pictures = strip.pictures;
        auto body = r_storage::pack_thumbnails(pictures);

        r_server_response response;
        response.set_content_type("application/octet-stream");
        response.add_additional_header("X-Thumbnail-Count", std::to_string(pictures.size()));
        // Where this camera's strip begins (ms since the epoch), 0 for a camera with none: before it, an empty answer
        // means no strip was kept then, and the picture is asked of the recording (/jpg) instead.
        response.add_additional_header("X-Strip-From", std::to_string(strip.strip_from_ms));
        // 1 when the span holds more pictures than one answer does (these are its oldest), else 0.
        response.add_additional_header("X-Thumbnail-More", strip.more ? "1" : "0");
        // None in the span is an empty body, not an error.
        response.set_body(std::move(body));
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }

    R_STHROW(r_http_500_exception, ("Failed to read thumbnails."));
}

static json _press_test_json(const r_press_test& t)
{
    json sources = json::array();
    for(auto& s : t.sources)
    {
        json j = {{"source", s.source}, {"seen", s.seen}};
        if(s.seen)
        {
            j["press_ms"] = s.press_ms;
            j["arrived_ms"] = s.arrived_ms;
            j["after_ms"] = s.arrived_ms - s.press_ms;   // how late the report was
        }
        sources.push_back(j);
    }
    return {{"open", t.open}, {"started_ms", t.started_ms}, {"ends_ms", t.ends_ms}, {"ring_phones", t.ring_phones}, {"sources", sources},
            {"other_mail", t.other_mail}};
}

// A doorbell's mail setup as GET /doorbell_mail_setup and POST /doorbell_mail_login give it.
static json _doorbell_mail_json(const r_stream_keeper::doorbell_mail_status& v, bool with_login)
{
    json j = {
        {"server", v.setup.server},
        {"port", v.setup.port},
        {"tls", true},
        {"sender", v.setup.sender},
        {"recipient", v.setup.recipient},
        {"listening", v.listening},
        {"rings", v.counts.rings},
        {"other_mail", v.counts.other_mail},
        {"bad_logins", v.counts.bad_logins},
        {"locked_for_ms", v.locked_for_ms},
        {"last_ring_ms", v.counts.last_ring_ms ? json(v.counts.last_ring_ms) : json(nullptr)},
        {"last_error", v.counts.last_error},
    };
    if(with_login)
        j["password"] = v.setup.password;
    return j;
}

// GET /doorbell_mail_setup?camera_id=<id>[&login=0]: what to type in a Reolink doorbell's email settings for its
// presses to reach this box (r_stream_keeper::doorbell_mail_setup), and how the listener is doing. The password is in
// it: the route needs a login, as every route does. login=0 leaves the password out, for a status read made every few
// seconds. 404 for a camera that isn't a doorbell.
r_http::r_server_response r_ws::_get_doorbell_mail_setup(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    try
    {
        auto args = request.get_uri().get_get_args();
        if(args.find("camera_id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));
        _camera_or_404(_devices, args["camera_id"]);
        const bool with_login = args.find("login") == args.end() || args["login"] != "0";
        auto s = _stream_keeper.doorbell_mail_setup(args["camera_id"], with_login);
        if(s.is_null())
            R_STHROW(r_http_404_exception, ("Not a doorbell."));
        r_server_response response;
        response.set_content_type("application/json");
        response.set_body(_doorbell_mail_json(s.value(), with_login).dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to read the doorbell's mail setup."));
}

// POST /doorbell_mail_login?camera_id=<id>: a new password for the doorbells' mail login
// (r_stream_keeper::new_doorbell_mail_login), and the setup with it, as GET /doorbell_mail_setup gives it. Every
// doorbell sending presses by email needs the new password typed in its app. 404 for a camera that isn't a doorbell,
// with nothing changed.
r_http::r_server_response r_ws::_post_doorbell_mail_login(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    try
    {
        auto args = request.get_uri().get_get_args();
        if(args.find("camera_id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));
        _camera_or_404(_devices, args["camera_id"]);
        auto s = _stream_keeper.new_doorbell_mail_login(args["camera_id"]);
        if(s.is_null())
            R_STHROW(r_http_404_exception, ("Not a doorbell."));
        r_server_response response;
        response.set_content_type("application/json");
        response.set_body(_doorbell_mail_json(s.value(), true).dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to make a new mail login."));
}

// GET /doorbell_presses?camera_id=<id>: a doorbell's press source, when each source last reported a press (null:
// never, since revere started), whether to suggest ONVIF again, and its press test (null: none yet). 404 for a camera
// that isn't a doorbell.
r_http::r_server_response r_ws::_get_doorbell_presses(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();
        if(args.find("camera_id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));
        _camera_or_404(_devices, args["camera_id"]);
        auto s = _stream_keeper.doorbell_presses(args["camera_id"]);
        if(s.is_null())
            R_STHROW(r_http_404_exception, ("Not a doorbell."));
        auto& v = s.value();
        auto ms = [](const r_nullable<int64_t>& m) { return m.is_null() ? json(nullptr) : json(m.value()); };
        json j = {
            {"press_source", v.press_source},
            {"last_press_ms", {{"onvif", ms(v.last_onvif_ms)}, {"reolink_email", ms(v.last_email_ms)}}},
            {"suggest_onvif", v.suggest_onvif},
            {"clock_offset_ms", ms(v.clock_offset_ms)},
            {"test", v.test.any ? _press_test_json(v.test) : json(nullptr)},
        };
        r_server_response response;
        response.set_content_type("application/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to read the doorbell's presses."));
}

// POST /doorbell_press_test?camera_id=<id>[&ring_phones=1]: "Press the doorbell now". Opens a 60 s window in which
// each source's report of a press is noted (GET /doorbell_presses shows it); its press rings the phones only with
// ring_phones=1. 404 for a camera that isn't a doorbell.
r_http::r_server_response r_ws::_post_doorbell_press_test(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();
        if(args.find("camera_id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));
        _camera_or_404(_devices, args["camera_id"]);
        bool ring_phones = args.find("ring_phones") != args.end() && args["ring_phones"] == "1";
        auto t = _stream_keeper.start_doorbell_press_test(args["camera_id"], ring_phones);
        if(t.is_null())
            R_STHROW(r_http_404_exception, ("Not a doorbell."));
        r_server_response response;
        response.set_content_type("application/json");
        response.set_body(_press_test_json(t.value()).dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to start the doorbell's press test."));
}

// GET /camera_events?camera_id=<id>[&since_ms=<epoch ms>]: the camera's own
// event spans (motion, person, vehicle, ...) on Revere's clock, as its ONVIF
// subscription reported them (shadow mode, kept in memory, newest 500). For
// comparing with /motion_events.
r_http::r_server_response r_ws::_get_camera_events(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();
        if(args.find("camera_id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));
        _camera_or_404(_devices, args["camera_id"]);
        int64_t since_ms = 0;
        if(args.find("since_ms") != args.end())
            since_ms = request_number(args["since_ms"], "since_ms", r_string_utils::s_to_int64);

        json j;
        j["camera_events"] = json::array();
        for(auto& s : _stream_keeper.camera_spans(args["camera_id"], since_ms))
            j["camera_events"].push_back({{"what", s.what}, {"start_ms", s.start_ms}, {"end_ms", s.end_ms}});

        // The detection pass's sessions over those spans (boxes normalised like analytics).
        auto dets_json = [](const std::vector<r_detection>& dets) {
            json a = json::array();
            for(auto& d : dets)
                a.push_back({{"class_name", d.class_name}, {"confidence", d.confidence}, {"ts", d.ts},
                             {"x1", d.x1 / 640.0f}, {"y1", d.y1 / 640.0f}, {"x2", d.x2 / 640.0f}, {"y2", d.y2 / 640.0f}});
            return a;
        };
        j["detection_sessions"] = json::array();
        for(auto& s : _stream_keeper.detection_sessions(args["camera_id"], since_ms))
            j["detection_sessions"].push_back({
                {"start_ms", s.start_ms},
                {"end_ms", s.end_ms},
                {"camera_classes", s.camera_classes},
                {"looks", s.looks},
                {"failed_looks", s.failed_looks},
                {"dropped_static", s.dropped_static},
                {"first_found_ms", s.first_found_ms},
                {"first_found", dets_json(s.first_found)},
                {"detections", dets_json(s.detections)}
            });

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }

    R_STHROW(r_http_500_exception, ("Failed to get ONVIF events."));
}

r_http::r_server_response r_ws::_get_motion_events(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();

        if(args.find("camera_id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));

        if(args.find("start_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing start_time."));

        auto start_time_s = args["start_time"];

        auto start_tp = request_time(start_time_s, "start_time");

        bool input_z_time = start_time_s.find("Z") != std::string::npos;

        if(args.find("end_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing end_time."));
        
        auto end_time_s = args["end_time"];

        auto end_tp = request_time(end_time_s, "end_time");

        auto motion_events = query_get_motion_events(_top_dir, _devices, args["camera_id"], start_tp, end_tp);

        json j;
        j["motion_events"] = json::array();

        for(auto e : motion_events)
        {
            json j_motion;

            j_motion["start_time"] = r_time_utils::tp_to_iso_8601(e.start, input_z_time);
            j_motion["end_time"] = r_time_utils::tp_to_iso_8601(e.end, input_z_time);
            j_motion["motion"] = e.motion;
            j_motion["avg_motion"] = e.avg_motion;
            j_motion["stddev"] = e.stddev;

            j["motion_events"].push_back(j_motion);
        }

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }

    R_STHROW(r_http_500_exception, ("Failed to query motions."));
}

r_http::r_server_response r_ws::_get_video(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();

        if(args.find("camera_id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));

        if(args.find("start_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing start_time."));

        if(args.find("end_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing end_time."));

        // stream=sub: the camera's substream ring, for live view; main otherwise.
        bool substream = false;
        if(args.find("stream") != args.end())
        {
            if(args["stream"] == "sub")
                substream = true;
            else if(args["stream"] != "main")
                R_STHROW(r_http_400_exception, ("Unknown stream: %s", args["stream"].c_str()));
        }

        // newest_gop=1: a live view's first read, which answers a start past the newest frame with the newest GOP
        // rather than nothing (r_storage_file_reader::query). Anything else is as before.
        auto newest_gop = args.find("newest_gop") != args.end() && args["newest_gop"] == "1";

        auto start = request_time(args["start_time"], "start_time");
        auto end = request_time(args["end_time"], "end_time");

        // The answer is built whole in memory, so one request covers a short stretch (r_video_range.h).
        if(video_range_too_long(start, end))
            R_STHROW(r_http_400_exception, ("One /video request can cover %d seconds at most: ask for a longer range in pieces.", (int)VIDEO_RANGE_MAX.count()));

        auto qr_buffer = query_get_video(
            _top_dir,
            _devices,
            args["camera_id"],
            start,
            end,
            substream,
            newest_gop
        );

        r_server_response response;
        response.set_content_type("application/vnd.revere.blobtree.v1");
        response.set_body(qr_buffer.size(), qr_buffer.data());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to get video."));
}


void r_ws::_evict_oldest_transcode_session()
{
    if(_sessions.empty()) return;

    auto oldest = _sessions.begin();
    for(auto it = next(_sessions.begin()); it != _sessions.end(); ++it)
    {
        if(it->second->last_used < oldest->second->last_used)
            oldest = it;
    }
    _sessions.erase(oldest);
}

r_http::r_server_response r_ws::_get_create_transcode_stream(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();

        if(args.find("width") == args.end())
            R_STHROW(r_http_400_exception, ("Missing width."));
        if(args.find("height") == args.end())
            R_STHROW(r_http_400_exception, ("Missing height."));
        if(args.find("bitrate") == args.end())
            R_STHROW(r_http_400_exception, ("Missing bitrate."));
        if(args.find("framerate_num") == args.end())
            R_STHROW(r_http_400_exception, ("Missing framerate_num."));
        if(args.find("framerate_den") == args.end())
            R_STHROW(r_http_400_exception, ("Missing framerate_den."));

        // codec defaults to "h264"; "h265" is also supported.
        string output_codec = "h264";
        if(args.find("codec") != args.end())
            output_codec = r_string_utils::to_lower(args["codec"]);

        if(output_codec != "h264" && output_codec != "h265" && output_codec != "hevc")
            R_STHROW(r_http_400_exception, ("Unsupported output codec: %s", output_codec.c_str()));

        auto session = make_shared<r_transcode_session>();
        session->output_width      = request_number(args["width"], "width", r_string_utils::s_to_uint16);
        session->output_height     = request_number(args["height"], "height", r_string_utils::s_to_uint16);
        session->bitrate           = request_number(args["bitrate"], "bitrate", r_string_utils::s_to_uint32);
        session->framerate_num     = request_number(args["framerate_num"], "framerate_num", r_string_utils::s_to_uint32);
        session->framerate_den     = request_number(args["framerate_den"], "framerate_den", r_string_utils::s_to_uint32);
        session->output_codec_name = output_codec;
        session->codec_initialized = false;
        session->last_used         = steady_clock::now();

        if(args.find("audio_sample_rate") != args.end())
            session->target_audio_sample_rate = request_number(args["audio_sample_rate"], "audio_sample_rate", r_string_utils::s_to_int);
        if(args.find("audio_channels") != args.end())
            session->target_audio_channels = request_number(args["audio_channels"], "audio_channels", r_string_utils::s_to_int);

        auto handle = r_utils::r_uuid::generate();

        {
            lock_guard<mutex> lock(_sessions_mutex);
            if(_sessions.size() >= MAX_TRANSCODE_SESSIONS)
                _evict_oldest_transcode_session();
            _sessions[handle] = move(session);
        }

        json j;
        j["handle"] = handle;

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to create transcode stream."));
}

// Scan an Annex-B H.264 bitstream and return the first NAL unit of the given type,
// prefixed with a 4-byte start code (00 00 00 01). Returns empty if not found.
static vector<uint8_t> _extract_annexb_nalu(const uint8_t* data, size_t size, uint8_t target_type)
{
    if(!data || size < 4) return {};

    // Collect (nal_data_start, nal_data_end) pairs by scanning for 00 00 01 patterns.
    vector<pair<size_t,size_t>> nals;
    size_t i = 0;
    while(i + 2 < size)
    {
        if(data[i] == 0 && data[i+1] == 0 && data[i+2] == 1)
        {
            size_t nal_start = i + 3;
            if(!nals.empty())
            {
                // Close previous NAL, trimming any trailing zero bytes (part of next start code).
                size_t nal_end = i;
                while(nal_end > nals.back().first && data[nal_end - 1] == 0)
                    --nal_end;
                nals.back().second = nal_end;
            }
            nals.push_back({nal_start, size});
            i = nal_start;
        }
        else ++i;
    }

    for(size_t n = 0; n < nals.size(); ++n)
    {
        size_t ns = nals[n].first;
        size_t ne = nals[n].second;
        if(ns < ne && ns < size && (data[ns] & 0x1F) == target_type)
        {
            vector<uint8_t> result;
            result.push_back(0); result.push_back(0); result.push_back(0); result.push_back(1);
            result.insert(result.end(), data + ns, data + ne);
            return result;
        }
    }
    return {};
}

r_http::r_server_response r_ws::_get_transcode(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();

        if(args.find("handle") == args.end())
            R_STHROW(r_http_400_exception, ("Missing handle."));
        if(args.find("camera_id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));
        if(args.find("start_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing start_time."));
        if(args.find("end_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing end_time."));

        auto handle    = args["handle"];
        auto start_tp  = request_time(args["start_time"], "start_time");
        auto end_tp    = request_time(args["end_time"], "end_time");
        // Pre-roll frames (ts < start_ms) are needed to prime the decoder but must
        // not appear in the output blob tree — the cloud service uses start_ms as
        // its PTS=0 reference and would clamp earlier frames to 0, causing a frozen
        // still image at the start of the clip.
        auto start_ms  = (int64_t)chrono::duration_cast<chrono::milliseconds>(start_tp.time_since_epoch()).count();

        auto t_start = steady_clock::now();

        // The map lock only to find the session; then the session's own lock for the
        // whole window, so a long transcode never holds up another session's
        // create, transcode or finalize.
        shared_ptr<r_transcode_session> session_ptr;
        {
            lock_guard<mutex> map_lock(_sessions_mutex);
            auto it = _sessions.find(handle);
            if(it == _sessions.end())
                R_STHROW(r_http_404_exception, ("Unknown transcode handle: %s", handle.c_str()));
            session_ptr = it->second;
            session_ptr->last_used = steady_clock::now();
        }
        lock_guard<mutex> lock(session_ptr->mtx);
        auto& session = *session_ptr;
        auto t_locked = steady_clock::now();

        // Fetch the raw video blobtree for the requested range.
        auto qr_buffer = query_get_video(_top_dir, _devices, args["camera_id"], start_tp, end_tp);
        auto t_read = steady_clock::now();

        uint32_t version = 0;
        auto in_bt = r_blob_tree::deserialize(qr_buffer.data(), qr_buffer.size(), version);

        bool has_audio = in_bt.has_key("has_audio") && (in_bt["has_audio"].get_string() == "true");

        // Lazy-initialize decoder and encoder on the first transcode call.
        if(!session.codec_initialized)
        {
            if(!in_bt.has_key("video_codec_name"))
                R_THROW(("Blob tree missing video_codec_name."));
            if(!in_bt.has_key("video_codec_parameters"))
                R_THROW(("Blob tree missing video_codec_parameters."));

            auto video_codec_name   = in_bt["video_codec_name"].get_string();
            auto video_codec_params = in_bt["video_codec_parameters"].get_string();

            auto codec_id     = r_av::encoding_to_av_codec_id(video_codec_name);
            auto out_codec_id = r_av::encoding_to_av_codec_id(session.output_codec_name);

            auto extradata = r_pipeline::get_video_codec_extradata(video_codec_name, video_codec_params);

            session.decoder = make_unique<r_video_decoder>(codec_id, r_av::r_find_best_hw_accel(codec_id));
            if(!extradata.empty())
                session.decoder->set_extradata(extradata);

            AVRational framerate{(int)session.framerate_num, (int)session.framerate_den};

            bool is_h265 = (session.output_codec_name == "h265" || session.output_codec_name == "hevc");
            int profile = is_h265 ? AV_PROFILE_HEVC_MAIN : AV_PROFILE_H264_MAIN;
            int level   = is_h265 ? 120 : 41;

            session.encoder = make_unique<r_video_encoder>(
                out_codec_id,
                session.bitrate,
                session.output_width,
                session.output_height,
                framerate,
                AV_PIX_FMT_YUV420P,
                0,
                (uint16_t)session.framerate_num,
                profile,
                level,
                "",
                "",
                r_find_best_hw_accel_encoder(out_codec_id)
            );
            R_LOG_INFO("[TRANSCODE] Encoding with %s", session.encoder->name());

            float fr = (float)session.framerate_num / (float)session.framerate_den;
            try
            {
                session.output_video_codec_params = r_pipeline::build_video_codec_params(
                    session.output_codec_name, session.encoder->get_extradata(), fr
                );
            }
            catch(const std::exception& ex)
            {
                R_LOG_WARNING("Could not build codec params at encoder init (will retry after first frame): %s", ex.what());
            }

            // Initialize audio transcoding if the input stream has audio.
            if(has_audio && in_bt.has_key("audio_codec_name") && in_bt.has_key("audio_codec_parameters"))
            {
                auto audio_codec_name   = in_bt["audio_codec_name"].get_string();
                auto audio_codec_params = in_bt["audio_codec_parameters"].get_string();
                auto audio_codec_id     = r_av::encoding_to_av_codec_id(audio_codec_name);

                // Parse sample rate and channel count from stored codec parameters.
                r_nullable<int> audio_rate, audio_channels;
                for(auto& part : r_string_utils::split(audio_codec_params, ","))
                {
                    auto kv = r_string_utils::split(part, "=");
                    if(kv.size() != 2) continue;
                    if(r_string_utils::strip(kv[0]) == "sc_audio_rate")
                        audio_rate.set_value(r_string_utils::s_to_int(kv[1]));
                    if(r_string_utils::strip(kv[0]) == "sc_audio_channels")
                        audio_channels.set_value(r_string_utils::s_to_int(kv[1]));
                }
                if(audio_channels.is_null()) audio_channels.set_value(1);
                if(audio_rate.is_null())
                {
                    if(audio_codec_id == AV_CODEC_ID_PCM_MULAW || audio_codec_id == AV_CODEC_ID_PCM_ALAW)
                        audio_rate.set_value(8000);
                }
                if(audio_rate.is_null() && session.target_audio_sample_rate == 0)
                    R_THROW(("Cannot determine audio sample rate for transcoding."));

                // Use caller-requested target params if provided; otherwise use source params.
                int effective_channels = (session.target_audio_channels != 0) ? session.target_audio_channels : audio_channels.value();
                int effective_rate     = (session.target_audio_sample_rate != 0) ? session.target_audio_sample_rate : audio_rate.value();

                session.audio_channels    = effective_channels;
                session.audio_sample_rate = effective_rate;

                session.audio_decoder = make_unique<r_audio_decoder>(audio_codec_id);
                auto input_asc = r_pipeline::get_audio_codec_extradata(audio_codec_params);
                if(!input_asc.empty())
                    session.audio_decoder->set_extradata(input_asc);
                // PCM codecs have no extradata; sample_rate and channels must be set explicitly.
                if(audio_codec_id == AV_CODEC_ID_PCM_MULAW || audio_codec_id == AV_CODEC_ID_PCM_ALAW)
                    session.audio_decoder->set_pcm_params(audio_rate.value(), audio_channels.value());

                // Always transcode to AAC; bitrate scales with channel count.
                uint32_t audio_bitrate = (uint32_t)(64000 * session.audio_channels);
                session.audio_encoder = make_unique<r_audio_encoder>(
                    AV_CODEC_ID_AAC,
                    audio_bitrate,
                    session.audio_sample_rate,
                    session.audio_channels,
                    AV_SAMPLE_FMT_FLTP
                );

                session.audio_channel_buffers.assign(session.audio_channels, {});
                session.output_audio_codec_params = r_pipeline::build_audio_codec_params(
                    session.audio_encoder->get_extradata(),
                    session.audio_sample_rate,
                    session.audio_channels
                );

                session.audio_initialized = true;
                R_LOG_INFO("[TRANSCODE] Audio initialized: %s -> aac, rate=%d, channels=%d, frame_size=%d",
                           audio_codec_name.c_str(), session.audio_sample_rate,
                           session.audio_channels, session.audio_encoder->get_frame_size());
            }

            session.codec_initialized = true;
        }

        // Build the output blobtree with transcoded video and transcoded audio.
        r_blob_tree out_bt;
        out_bt["has_audio"]              = string(session.audio_initialized ? "true" : "false");
        out_bt["video_codec_name"]       = session.output_codec_name;
        out_bt["video_codec_parameters"] = session.output_video_codec_params;

        if(session.audio_initialized)
        {
            out_bt["audio_codec_name"]       = string("aac");
            out_bt["audio_codec_parameters"] = session.output_audio_codec_params;
        }

        size_t n_frames     = in_bt.has_key("frames") ? in_bt["frames"].size() : 0;
        size_t out_frame_idx = 0;
        size_t video_in = 0, video_decoded = 0;  // transcode_mostly_failed

        for(size_t fi = 0; fi < n_frames; ++fi)
        {
            // Cooperative shutdown: abandon a long decode/encode rather than
            // making teardown wait for the whole clip. The connection is being
            // torn down, so the unwound 500 never has to reach the client.
            if(_stopping())
                R_THROW(("Transcode aborted: server shutting down."));
            // Likewise once the client has gone (timed out): nobody will read it.
            if(conn.peer_closed())
                R_THROW(("Transcode aborted: client disconnected."));

            if(!in_bt["frames"].has_index(fi)) continue;

            auto sid = in_bt["frames"][fi]["stream_id"].get_value<int>();
            auto ts  = in_bt["frames"][fi]["ts"].get_value<int64_t>();
            auto& frame_data = in_bt["frames"][fi]["data"].get_blob();

            if(sid == R_STORAGE_MEDIA_TYPE_VIDEO)
            {
                ++video_in;
                session.decoder->attach_buffer(frame_data.data(), frame_data.size());
                auto dec_state = session.decoder->decode();

                if(dec_state != R_CODEC_STATE_HAS_OUTPUT && dec_state != R_CODEC_STATE_AGAIN_HAS_OUTPUT)
                    continue;
                ++video_decoded;

                auto decoded = session.decoder->get(AV_PIX_FMT_YUV420P, session.output_width, session.output_height, 1);

                // Record the first frame's timestamp so we can compute relative positions.
                if(session.first_ts == -1)
                    session.first_ts = ts;

                // Convert relative ms timestamp to encoder timebase units (e.g. 1/30 s for 30fps),
                // using midpoint rounding: pts = (rel_ms * fps_num + 500 * fps_den) / (1000 * fps_den)
                int64_t relative_ts  = ts - session.first_ts;
                int64_t rescaled_pts = (relative_ts  * (int64_t)session.framerate_num
                                        + 500LL       * (int64_t)session.framerate_den)
                                       / (1000LL      * (int64_t)session.framerate_den);

                if(session.next_pts == -1)
                    session.next_pts = rescaled_pts;

                // Drop: frame is behind where the encoder already is — discard it.
                if(rescaled_pts < session.next_pts)
                    continue;

                // Fill: input is ahead — duplicate the last encoded frame into the gap.
                while(rescaled_pts > session.next_pts && session.last_decoded_frame)
                {
                    int64_t dup_ts = session.first_ts
                                     + session.next_pts * 1000LL * (int64_t)session.framerate_den
                                     / (int64_t)session.framerate_num;

                    session.encoder->attach_buffer(session.last_decoded_frame->data(),
                                                   session.last_decoded_frame->size(),
                                                   session.next_pts);
                    while(true)
                    {
                        auto enc_state = session.encoder->encode();
                        if(enc_state != R_CODEC_STATE_HAS_OUTPUT) break;
                        auto pi = session.encoder->get();
                        if(dup_ts >= start_ms)
                        {
                            out_bt["frames"][out_frame_idx]["stream_id"] = to_string((int)R_STORAGE_MEDIA_TYPE_VIDEO);
                            out_bt["frames"][out_frame_idx]["ts"]        = to_string(dup_ts);
                            out_bt["frames"][out_frame_idx]["key"]       = string(pi.key ? "true" : "false");
                            out_bt["frames"][out_frame_idx]["data"]      = vector<uint8_t>(pi.data, pi.data + pi.size);
                            ++out_frame_idx;
                        }
                    }
                    ++session.next_pts;
                }

                // Encode the current frame at next_pts.
                session.encoder->attach_buffer(decoded->data(), decoded->size(), session.next_pts);
                session.last_decoded_frame = decoded;

                while(true)
                {
                    auto enc_state = session.encoder->encode();
                    if(enc_state != R_CODEC_STATE_HAS_OUTPUT)
                        break;

                    auto pi = session.encoder->get();
                    if(ts >= start_ms)
                    {
                        out_bt["frames"][out_frame_idx]["stream_id"] = to_string((int)R_STORAGE_MEDIA_TYPE_VIDEO);
                        out_bt["frames"][out_frame_idx]["ts"]        = to_string(ts);
                        out_bt["frames"][out_frame_idx]["key"]       = string(pi.key ? "true" : "false");
                        out_bt["frames"][out_frame_idx]["data"]      = vector<uint8_t>(pi.data, pi.data + pi.size);
                        ++out_frame_idx;
                    }
                }
                ++session.next_pts;
            }
            else if(sid == R_STORAGE_MEDIA_TYPE_AUDIO && session.audio_initialized && ts >= start_ms)
            {
                if(session.audio_first_ts == -1)
                    session.audio_first_ts = ts;

                session.audio_decoder->attach_buffer(frame_data.data(), frame_data.size());
                auto dec_state = session.audio_decoder->decode();

                if(dec_state == R_CODEC_STATE_HAS_OUTPUT || dec_state == R_CODEC_STATE_AGAIN_HAS_OUTPUT)
                {
                    // Decode to FLTP; channels are stored sequentially in the returned buffer.
                    auto decoded = session.audio_decoder->get(
                        AV_SAMPLE_FMT_FLTP, session.audio_sample_rate, session.audio_channels
                    );

                    int nb_samples = (int)(decoded->size() / (session.audio_channels * sizeof(float)));
                    const float* src = reinterpret_cast<const float*>(decoded->data());
                    for(int ch = 0; ch < session.audio_channels; ++ch)
                    {
                        auto& chbuf = session.audio_channel_buffers[ch];
                        chbuf.insert(chbuf.end(), src + ch * nb_samples, src + ch * nb_samples + nb_samples);
                    }

                    // Encode one AAC frame for every frame_size samples accumulated.
                    int frame_size = session.audio_encoder->get_frame_size();
                    while((int)session.audio_channel_buffers[0].size() >= frame_size)
                    {
                        // Pack FLTP buffer: [ch0 frame_size floats, ch1 frame_size floats, ...]
                        vector<uint8_t> enc_buf(session.audio_channels * frame_size * sizeof(float));
                        float* dst = reinterpret_cast<float*>(enc_buf.data());
                        for(int ch = 0; ch < session.audio_channels; ++ch)
                        {
                            auto& chbuf = session.audio_channel_buffers[ch];
                            memcpy(dst + ch * frame_size, chbuf.data(), frame_size * sizeof(float));
                            chbuf.erase(chbuf.begin(), chbuf.begin() + frame_size);
                        }

                        int64_t frame_sample_pos = session.audio_pts;
                        session.audio_encoder->attach_buffer(enc_buf.data(), enc_buf.size(), session.audio_pts);
                        session.audio_pts += frame_size;

                        auto enc_state = session.audio_encoder->encode();
                        if(enc_state == R_CODEC_STATE_HAS_OUTPUT)
                        {
                            // Compute a sample-accurate absolute timestamp so that each encoded
                            // AAC frame gets a unique PTS even when multiple frames are produced
                            // from a single decoded input packet.
                            int64_t audio_out_ts = session.audio_first_ts
                                                   + frame_sample_pos * 1000LL / session.audio_sample_rate;
                            auto pi = session.audio_encoder->get();
                            out_bt["frames"][out_frame_idx]["stream_id"] = to_string((int)R_STORAGE_MEDIA_TYPE_AUDIO);
                            out_bt["frames"][out_frame_idx]["ts"]        = to_string(audio_out_ts);
                            out_bt["frames"][out_frame_idx]["key"]       = string("true");
                            out_bt["frames"][out_frame_idx]["data"]      = vector<uint8_t>(pi.data, pi.data + pi.size);
                            ++out_frame_idx;
                        }
                    }
                }
            }
        }

        // A chunk that mostly didn't decode would go out as the last good picture repeated (see Fill above).
        if(transcode_mostly_failed(video_in, video_decoded))
            R_THROW(("Transcode failed: %zu of %zu video frames decoded.", video_decoded, video_in));

        // Some encoders (e.g. h264_mf on Windows) put SPS/PPS inline in IDR frames rather
        // than in global extradata. Detect this by checking AVCC num_sps==0 (ed[5] & 0x1F).
        // In that case, pull SPS/PPS from the first key frame and rebuild codec params.
        {
            auto ed = session.encoder->get_extradata();
            bool avcc_no_sps = (ed.size() >= 7 && (ed[5] & 0x1F) == 0);
            bool needs_rebuild = session.output_video_codec_params.empty() || avcc_no_sps;
            if(needs_rebuild)
            {
                r_nullable<vector<uint8_t>> sps_nal;
                r_nullable<vector<uint8_t>> pps_nal;

                for(size_t fi = 0; fi < out_frame_idx; ++fi)
                {
                    if(!out_bt["frames"].has_index(fi)) continue;
                    if(out_bt["frames"][fi]["key"].get_string() != "true") continue;

                    auto& fdata = out_bt["frames"][fi]["data"].get_blob();
                    auto sps = _extract_annexb_nalu(fdata.data(), fdata.size(), 7); // SPS = type 7
                    auto pps = _extract_annexb_nalu(fdata.data(), fdata.size(), 8); // PPS = type 8

                    if(!sps.empty() && !pps.empty())
                    {
                        sps_nal = sps;
                        pps_nal = pps;
                        R_LOG_INFO("[TRANSCODE] Extracted SPS(%zu bytes) and PPS(%zu bytes) from key frame %zu",
                                   sps.size(), pps.size(), fi);
                        break;
                    }
                }

                if(!sps_nal.is_null() && !pps_nal.is_null())
                {
                    try
                    {
                        auto new_ed = r_pipeline::make_h264_avcc_extradata(sps_nal, pps_nal);
                        float fr = (float)session.framerate_num / (float)session.framerate_den;
                        session.output_video_codec_params = r_pipeline::build_video_codec_params(
                            session.output_codec_name, new_ed, fr
                        );
                        out_bt["video_codec_parameters"] = session.output_video_codec_params;
                        R_LOG_INFO("[TRANSCODE] Rebuilt codec params from inline SPS/PPS: %s",
                                   session.output_video_codec_params.c_str());
                    }
                    catch(const std::exception& ex)
                    {
                        R_LOG_WARNING("[TRANSCODE] Failed to rebuild codec params from inline SPS/PPS: %s", ex.what());
                    }
                }
                else if(session.output_video_codec_params.empty())
                {
                    // Last resort: try with whatever extradata the encoder has.
                    float fr = (float)session.framerate_num / (float)session.framerate_den;
                    try
                    {
                        session.output_video_codec_params = r_pipeline::build_video_codec_params(
                            session.output_codec_name, ed, fr
                        );
                        out_bt["video_codec_parameters"] = session.output_video_codec_params;
                    }
                    catch(const std::exception& ex)
                    {
                        R_LOG_WARNING("[TRANSCODE] Could not build codec params after encoding: %s", ex.what());
                    }
                }
            }
        }

        auto serialized = r_blob_tree::serialize(out_bt, 0);

        auto t_done = steady_clock::now();
        auto ms = [](steady_clock::duration d) { return (long long)duration_cast<milliseconds>(d).count(); };
        R_LOG_INFO("[TRANSCODE] %s %s to %s: %lld ms (waited %lld ms for the session, read %zu bytes of video in %lld ms, decoded and encoded in %lld ms)",
                   args["camera_id"].c_str(), args["start_time"].c_str(), args["end_time"].c_str(),
                   ms(t_done - t_start), ms(t_locked - t_start), qr_buffer.size(), ms(t_read - t_locked), ms(t_done - t_read));

        r_server_response response;
        response.set_content_type("application/vnd.revere.blobtree.v1");
        response.set_body(serialized.size(), serialized.data());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
        // Say why: the caller used to learn only that it failed, and reported "no video". Returned, not thrown: the
        // web server's 500 has no body.
        r_server_response response;
        response.set_status_code(response_internal_server_error);
        response.set_content_type("text/plain");
        auto text = r_string_utils::format("Failed to transcode video: %s", r_failure_reason(ex.what()).c_str());
        response.set_body(text.size(), text.data());
        return response;
    }
    R_STHROW(r_http_500_exception, ("Failed to transcode video."));
}

// Transcode a short window of recorded video into a fragmented MP4 the browser
// can append directly via Media Source Extensions. Stateless and self-contained
// (no transcode handle): each call decodes the stored GOP covering [start,end],
// re-encodes the frames inside the window through a fresh encoder — so the output
// always begins with a leading IDR and is independently decodable — and muxes the
// result to an in-memory fragmented MP4.
//
// pts_base places the window on the client's MSE timeline: output frame PTS is
// offset by the frame distance between pts_base and the window start, re-anchored
// every call so intra-window framerate drift can't accumulate across the timeline.
// With contiguous windows sharing one pts_base, the fragments tile seamlessly and
// the client appends them back-to-back with no timestampOffset juggling.
//
// Audio is AAC, see _fmp4_aac_audio.

// Audio for the fMP4 window endpoints: decodes the stored audio (AAC or G.711
// mulaw/alaw) and re-encodes it as AAC into the window's muxer. Output is
// 0-based within the window and aligned to base_ms (via offset_samples) so it
// stays in sync with the video. Shared by the transcode path (which always
// uses it) and the passthrough path (which uses it only for G.711 — AAC is
// remuxed straight through there).
struct _fmp4_aac_audio
{
    unique_ptr<r_audio_decoder> decoder;
    unique_ptr<r_audio_encoder> encoder;
    vector<vector<float>>       channel_buffers;
    int     channels       = 0;
    int     sample_rate    = 0;
    int64_t pts            = 0;    // running sample position fed to the encoder
    int64_t first_ts       = -1;   // ts of the first in-window audio packet
    int64_t offset_samples = 0;    // (first_ts - base_ms) in samples

    bool ready() const { return (bool)encoder; }

    // Adds the AAC audio stream to `muxer` (call before muxer.open()). Returns
    // false when the stored audio can't be described (no sample rate).
    bool init(r_blob_tree& bt, r_muxer& muxer)
    {
        auto a_name   = bt["audio_codec_name"].get_string();
        auto a_params = bt["audio_codec_parameters"].get_string();
        auto a_id     = r_av::encoding_to_av_codec_id(a_name);

        r_nullable<int> a_rate, a_chans;
        for(auto& part : r_string_utils::split(a_params, ","))
        {
            auto kv = r_string_utils::split(part, "=");
            if(kv.size() != 2) continue;
            if(r_string_utils::strip(kv[0]) == "sc_audio_rate")     a_rate.set_value(r_string_utils::s_to_int(kv[1]));
            if(r_string_utils::strip(kv[0]) == "sc_audio_channels") a_chans.set_value(r_string_utils::s_to_int(kv[1]));
        }
        if(a_chans.is_null()) a_chans.set_value(1);
        if(a_rate.is_null() && (a_id == AV_CODEC_ID_PCM_MULAW || a_id == AV_CODEC_ID_PCM_ALAW))
            a_rate.set_value(8000);
        if(a_rate.is_null())
            return false;

        channels    = a_chans.value();
        sample_rate = a_rate.value();

        decoder = make_unique<r_audio_decoder>(a_id);
        auto a_asc = r_pipeline::get_audio_codec_extradata(a_params);
        if(!a_asc.empty()) decoder->set_extradata(a_asc);
        if(a_id == AV_CODEC_ID_PCM_MULAW || a_id == AV_CODEC_ID_PCM_ALAW)
            decoder->set_pcm_params(sample_rate, channels);

        encoder = make_unique<r_audio_encoder>(
            AV_CODEC_ID_AAC, (uint32_t)(64000 * channels),
            sample_rate, channels, AV_SAMPLE_FMT_FLTP);
        channel_buffers.assign(channels, {});

        muxer.add_audio_stream(AV_CODEC_ID_AAC, (uint8_t)channels, (uint32_t)sample_rate);
        muxer.set_audio_extradata(encoder->get_extradata());
        return true;
    }

    // One stored audio packet with real timestamp `ts` (epoch ms). `base_ms` is
    // the window's PTS-0 instant; the caller has already dropped packets before it.
    void feed(r_muxer& muxer, int64_t ts, int64_t base_ms, const uint8_t* data, size_t size)
    {
        if(first_ts == -1)
        {
            first_ts = ts;
            offset_samples = ((ts - base_ms) * (int64_t)sample_rate + 500LL) / 1000LL;
        }

        decoder->attach_buffer(data, size);
        auto a_dec = decoder->decode();
        if(a_dec != R_CODEC_STATE_HAS_OUTPUT && a_dec != R_CODEC_STATE_AGAIN_HAS_OUTPUT)
            return;

        auto adecoded = decoder->get(AV_SAMPLE_FMT_FLTP, sample_rate, channels);
        int nb = (int)(adecoded->size() / (channels * sizeof(float)));
        const float* src = reinterpret_cast<const float*>(adecoded->data());
        for(int ch = 0; ch < channels; ++ch)
            channel_buffers[ch].insert(channel_buffers[ch].end(), src + ch*nb, src + ch*nb + nb);

        // Encode a full AAC frame for every frame_size samples accumulated.
        int fsz = encoder->get_frame_size();
        while((int)channel_buffers[0].size() >= fsz)
        {
            vector<uint8_t> ebuf(channels * fsz * sizeof(float));
            float* dst = reinterpret_cast<float*>(ebuf.data());
            for(int ch = 0; ch < channels; ++ch)
            {
                memcpy(dst + ch*fsz, channel_buffers[ch].data(), fsz*sizeof(float));
                channel_buffers[ch].erase(channel_buffers[ch].begin(), channel_buffers[ch].begin() + fsz);
            }
            encoder->attach_buffer(ebuf.data(), ebuf.size(), pts);
            pts += fsz;
            if(encoder->encode() == R_CODEC_STATE_HAS_OUTPUT)
            {
                auto api = encoder->get();
                muxer.write_audio_frame(api.data, api.size, offset_samples + api.pts, AVRational{1, sample_rate});
            }
        }
    }

    // Drain the encoder's buffered frame(s) so the window's audio isn't clipped
    // at its tail.
    void flush(r_muxer& muxer)
    {
        auto a_flush = encoder->flush();
        while(a_flush == R_CODEC_STATE_HAS_OUTPUT)
        {
            auto api = encoder->get();
            muxer.write_audio_frame(api.data, api.size, offset_samples + api.pts, AVRational{1, sample_rate});
            a_flush = encoder->flush();
        }
    }
};

static bool _fmp4_has_audio(r_blob_tree& bt)
{
    return bt.has_key("has_audio") && bt["has_audio"].get_string() == "true"
           && bt.has_key("audio_codec_name") && bt.has_key("audio_codec_parameters");
}

r_http::r_server_response r_ws::_get_transcode_fmp4(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    // passthrough=1 selects the remux-only mode (separate budget, no codecs).
    {
        // A copy: get_uri() returns the URI by value, so a reference to its arguments dangled once this line
        // ended, and the passthrough handler read freed memory (garbled or missing arguments, and whatever sizes
        // the stale strings held).
        auto pre_args = request.get_uri().get_get_args();
        if(fmp4_wants_passthrough(pre_args))
            return _get_passthrough_fmp4(conn, pre_args);
    }

    // Concurrency ceiling: reserve a slot, or 503 so the client backs off and
    // retries. The guard releases the slot on every exit path below.
    if(_fmp4_active.fetch_add(1) >= MAX_FMP4_TRANSCODES)
    {
        _fmp4_active.fetch_sub(1);
        r_server_response busy(r_http::response_service_unavailable, "text/plain");
        busy.add_additional_header("Retry-After", "1");
        busy.set_body(string("Too many concurrent transcodes."));
        return busy;
    }
    struct slot_guard { std::atomic<int>& c; ~slot_guard() { c.fetch_sub(1); } } guard{_fmp4_active};

    try
    {
        auto args = request.get_uri().get_get_args();

        for(auto k : {"camera_id", "start_time", "end_time", "width", "height",
                      "bitrate", "framerate_num", "framerate_den"})
            if(args.find(k) == args.end())
                R_STHROW(r_http_400_exception, ("Missing %s.", k));

        auto camera_id = args["camera_id"];
        auto start_tp  = request_time(args["start_time"], "start_time");
        auto end_tp    = request_time(args["end_time"], "end_time");
        int64_t start_ms = chrono::duration_cast<chrono::milliseconds>(start_tp.time_since_epoch()).count();

        uint16_t output_width  = request_number(args["width"], "width", r_string_utils::s_to_uint16);
        uint16_t output_height = request_number(args["height"], "height", r_string_utils::s_to_uint16);
        uint32_t bitrate       = request_number(args["bitrate"], "bitrate", r_string_utils::s_to_uint32);
        uint32_t framerate_num = request_number(args["framerate_num"], "framerate_num", r_string_utils::s_to_uint32);
        uint32_t framerate_den = request_number(args["framerate_den"], "framerate_den", r_string_utils::s_to_uint32);

        string output_codec = (args.find("codec") != args.end()) ? r_string_utils::to_lower(args["codec"]) : "h264";
        if(output_codec != "h264" && output_codec != "h265" && output_codec != "hevc")
            R_STHROW(r_http_400_exception, ("Unsupported output codec: %s", output_codec.c_str()));

        AVRational framerate{(int)framerate_num, (int)framerate_den};

        // Each window is emitted 0-based (PTS starts at 0). The client positions it
        // on the MSE timeline with SourceBuffer.timestampOffset, so we don't depend
        // on how the muxer writes baseMediaDecodeTime for an independent fragment.
        r_fmp4_window window;
        r_fmp4_budget::lease memory(_fmp4_budget);
        vector<uint8_t> qr_buffer;
        r_server_response refusal;
        if(!read_fmp4_or_refuse(conn, [this](){ return _stopping(); }, start_ms,
            chrono::duration_cast<chrono::milliseconds>(end_tp.time_since_epoch()).count(),
            chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count(),
            false, window, qr_buffer, refusal, [&](const r_fmp4_read& r) {
                return query_get_video(_top_dir, _devices, camera_id, chrono::system_clock::time_point(chrono::milliseconds(r.start_ms)),
                                       chrono::system_clock::time_point(chrono::milliseconds(r.end_ms)), false, false, r.max_gop_bytes, r.extend_to_ms,
                                       [&](int64_t bytes) { return memory.take(bytes); });
            }))
            return refusal;
        start_ms = window.start_ms;
        end_tp = chrono::system_clock::time_point(chrono::milliseconds(window.end_ms));

        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(qr_buffer.data(), qr_buffer.size(), version);

        if(!bt.has_key("video_codec_name") || !bt.has_key("video_codec_parameters") || bt["video_codec_name"].get_string().empty())
        {
            // Nothing recorded in the window.
            r_server_response empty;
            empty.set_content_type("video/mp4");
            return empty;
        }

        auto in_codec_name   = bt["video_codec_name"].get_string();
        auto in_codec_params = bt["video_codec_parameters"].get_string();
        auto in_codec_id     = r_av::encoding_to_av_codec_id(in_codec_name);
        auto in_extradata    = r_pipeline::get_video_codec_extradata(in_codec_name, in_codec_params);

        // Software decode/encode on purpose: this on-demand path spins up a fresh
        // codec per short window, and churning hardware codec sessions (while the
        // recorder is also using them) intermittently stalls. 720p software is
        // plenty fast for playback windows.
        r_video_decoder decoder(in_codec_id);
        if(!in_extradata.empty())
            decoder.set_extradata(in_extradata);

        bool is_h265      = (output_codec == "h265" || output_codec == "hevc");
        auto out_codec_id = r_av::encoding_to_av_codec_id(output_codec);
        int profile       = is_h265 ? AV_PROFILE_HEVC_MAIN : AV_PROFILE_H264_MAIN;
        int level         = is_h265 ? 120 : 41;

        r_video_encoder encoder(
            out_codec_id, bitrate, output_width, output_height, framerate,
            AV_PIX_FMT_YUV420P, 0, (uint16_t)framerate_num, profile, level,
            "", "", r_hw_accel::none
        );

        r_muxer muxer("", /*output_to_buffer=*/true, "mp4");
        muxer.enable_fragmented_mp4();
        muxer.add_video_stream(framerate, out_codec_id, output_width, output_height, profile, level);
        muxer.set_video_extradata(encoder.get_extradata());

        // --- audio (AAC), only if the source stream carries it; 0-based per
        // window and aligned to start_ms so it stays in sync with the video.
        _fmp4_aac_audio audio;
        if(_fmp4_has_audio(bt))
            audio.init(bt, muxer);

        muxer.open();

        int64_t last_pts = -1;   // last emitted output PTS (encoder timebase units)

        if(bt.has_key("frames"))
        {
            size_t n_frames = bt["frames"].size();
            for(size_t fi = 0; fi < n_frames; ++fi)
            {
                // Cooperative shutdown: don't make teardown wait for the whole
                // window to transcode.
                if(_stopping())
                    R_THROW(("fMP4 transcode aborted: server shutting down."));
                if(conn.peer_closed())
                    R_THROW(("fMP4 transcode aborted: client disconnected."));

                if(!bt["frames"].has_index(fi)) continue;

                auto sid        = bt["frames"][fi]["stream_id"].get_value<int>();
                auto ts         = bt["frames"][fi]["ts"].get_value<int64_t>();
                auto frame_data = bt["frames"][fi]["data"].get_blob();

                if(sid == R_STORAGE_MEDIA_TYPE_VIDEO)
                {
                    // Decode every frame (frames before start_ms are pre-roll that prime
                    // the decoder's reference state) but only encode/emit those inside the
                    // requested window.
                    decoder.attach_buffer(frame_data.data(), frame_data.size());
                    auto dec_state = decoder.decode();
                    if(dec_state != R_CODEC_STATE_HAS_OUTPUT && dec_state != R_CODEC_STATE_AGAIN_HAS_OUTPUT)
                        continue;

                    auto decoded = decoder.get(AV_PIX_FMT_YUV420P, output_width, output_height, 1);

                    if(ts < start_ms)
                        continue;

                    // Derive the output PTS from the real frame timestamp (0-based within
                    // the window, in the encoder's framerate timebase) rather than a frame
                    // counter. A frame counter assumes the source runs at exactly
                    // framerate_num/framerate_den; any other rate (e.g. a 15fps camera with
                    // a 30fps target) would play back at the wrong speed and make the window's
                    // duration not match its 3s slot, breaking the client's timestampOffset
                    // tiling. last_pts guards against a source faster than the target.
                    int64_t window_pts = ((ts - start_ms) * (int64_t)framerate_num + 500LL * (int64_t)framerate_den)
                                         / (1000LL * (int64_t)framerate_den);
                    if(window_pts <= last_pts)
                        continue;
                    last_pts = window_pts;

                    encoder.attach_buffer(decoded->data(), decoded->size(), window_pts);

                    while(true)
                    {
                        auto enc_state = encoder.encode();
                        if(enc_state != R_CODEC_STATE_HAS_OUTPUT) break;
                        auto pi = encoder.get();
                        // libx264 lookahead can make the first packet's DTS negative; clamp
                        // so av_interleaved_write_frame doesn't reject it.
                        int64_t out_dts = max((int64_t)0, pi.dts);
                        muxer.write_video_frame(pi.data, pi.size, pi.pts, out_dts, pi.time_base, pi.key);
                    }
                }
                else if(sid == R_STORAGE_MEDIA_TYPE_AUDIO && audio.ready() && ts >= start_ms)
                {
                    audio.feed(muxer, ts, start_ms, frame_data.data(), frame_data.size());
                }
            }
        }

        // Flush the encoder so the window's trailing frames land in this fragment.
        auto flush_state = encoder.flush();
        while(flush_state == R_CODEC_STATE_HAS_OUTPUT)
        {
            auto pi = encoder.get();
            int64_t out_dts = max((int64_t)0, pi.dts);
            muxer.write_video_frame(pi.data, pi.size, pi.pts, out_dts, pi.time_base, pi.key);
            flush_state = encoder.flush();
        }

        if(audio.ready())
            audio.flush(muxer);

        muxer.finalize();

        // Tell the client the exact MSE codec string so it can create a matching
        // SourceBuffer (it can't know audio presence up front). h264 Main@4.1 here.
        string mse_codecs = is_h265 ? "hvc1.1.6.L120.90" : "avc1.4d4029";
        if(audio.ready()) mse_codecs += ",mp4a.40.2";

        r_server_response response;
        response.set_content_type("video/mp4");
        response.add_additional_header("X-Revere-Codecs", mse_codecs);
        response.set_body(muxer.buffer_size(), muxer.buffer());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to transcode fmp4."));
}

// MSE codec strings derived from the stored parameter sets. `sps` is in the
// get_h264_sps/get_h265_sps form: [00 00 00 01][NAL header][payload...].
static string _h264_mse_codec_string(const vector<uint8_t>& sps)
{
    // avc1.PPCCLL = profile_idc, constraint_set flags, level_idc, straight
    // from the first three SPS payload bytes.
    if(sps.size() < 8)
        return "avc1.4d4029";
    return r_string_utils::format("avc1.%02x%02x%02x", sps[5], sps[6], sps[7]);
}

static string _h265_mse_codec_string(uint8_t profile_idc, uint8_t level_idc)
{
    // hvc1.<profile>.<compat flags, bit-reversed hex>.<tier><level>.<constraints>
    // Compatibility flags: the profile's own bit, plus Main for Main10 streams
    // (Main10 decoders accept Main). B0 = progressive + frame-only, which is
    // what IP cameras emit. Tier is always Main.
    uint32_t compat = (profile_idc < 32) ? (1u << profile_idc) : 1u;
    if(profile_idc == 1) compat |= (1u << 2);
    return r_string_utils::format("hvc1.%u.%X.L%u.B0", (unsigned)profile_idc, compat, (unsigned)level_idc);
}

// Remux-only sibling of _get_transcode_fmp4 (selected with passthrough=1). The
// stored H.264/H.265 access units are written straight into a fragmented MP4
// with their real timestamps; no decoder or encoder is involved, so a request
// costs a storage read and a mux. This is what the Live-tab tiles use.
//
// Because frames are not re-encoded, a window can only start on a stored key
// frame, and a fragment must not end mid-GOP (the next request would have to
// re-send the GOP head). So the window is GOP-aligned, stateless, and gapless:
//
//   * emission starts at the key frame at or before start_time (the storage
//     query already backs up to it) — header X-Revere-First-Ts gives its real
//     epoch-ms, and that frame is PTS 0;
//   * emission stops *before* the last key frame inside [start,end) — header
//     X-Revere-Next-Start gives that key frame's epoch-ms. The client asks for
//     the next window starting exactly there, which lands on that key frame
//     with no pre-roll and no overlap;
//   * if the window holds only one key frame (not a whole GOP yet), the body is
//     empty and X-Revere-Next-Start repeats the window start: the client polls
//     again once more footage has been committed.
//
// Audio: AAC is passed through (X-Revere-Codecs gains ",mp4a.40.2"); G.711
// (mulaw/alaw) can't go in an MSE-playable MP4 as-is, so only the audio is
// transcoded to AAC (cheap; the video stays a pure remux). `audio=0` drops
// audio entirely — the muted Live-tab tiles use it. Only camera_id/start_time/
// end_time are required; width/height are optional fallbacks when the SPS
// can't be parsed.
//
// `through_end=1` (seeked playback at the end of a recorded segment): emit
// every frame in the window, including the final partial GOP, so the last
// seconds before a recording gap aren't lost; X-Revere-Next-Start is then one
// frame period past the last emitted frame.
//
// X-Revere-Frame-Duration-Ms carries the mean real frame period of the emitted
// video frames (measured from the stored timestamps, not the SPS, which cameras
// routinely get wrong), for the client's frame step.
r_http::r_server_response r_ws::_get_passthrough_fmp4(r_utils::r_socket_base& conn, std::map<std::string, std::string> args)
{
    if(_fmp4_passthrough_active.fetch_add(1) >= MAX_FMP4_PASSTHROUGH)
    {
        _fmp4_passthrough_active.fetch_sub(1);
        r_server_response busy(r_http::response_service_unavailable, "text/plain");
        busy.add_additional_header("Retry-After", "1");
        busy.set_body(string("Too many concurrent passthrough streams."));
        return busy;
    }
    struct slot_guard { std::atomic<int>& c; ~slot_guard() { c.fetch_sub(1); } } guard{_fmp4_passthrough_active};

    try
    {
        for(auto k : {"camera_id", "start_time", "end_time"})
            if(args.find(k) == args.end())
                R_STHROW(r_http_400_exception, ("Missing %s.", k));

        auto camera_id = args["camera_id"];
        auto start_tp  = request_time(args["start_time"], "start_time");
        auto end_tp    = request_time(args["end_time"], "end_time");
        int64_t start_ms = r_time_utils::tp_to_epoch_millis(start_tp);

        auto flag = [&](const char* k) {
            auto it = args.find(k);
            return it != args.end() && (it->second == "1" || it->second == "true");
        };
        bool want_audio  = !(args.find("audio") != args.end()
                             && (args["audio"] == "0" || args["audio"] == "false"));
        bool through_end = flag("through_end");

        r_fmp4_window window;
        r_fmp4_budget::lease memory(_fmp4_budget);
        vector<uint8_t> qr_buffer;
        r_server_response refusal;
        if(!read_fmp4_or_refuse(conn, [this](){ return _stopping(); }, start_ms, r_time_utils::tp_to_epoch_millis(end_tp),
            chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count(),
            true, window, qr_buffer, refusal, [&](const r_fmp4_read& r) {
                return query_get_video(_top_dir, _devices, camera_id, chrono::system_clock::time_point(chrono::milliseconds(r.start_ms)),
                                       chrono::system_clock::time_point(chrono::milliseconds(r.end_ms)), false, false, r.max_gop_bytes, r.extend_to_ms,
                                       [&](int64_t bytes) { return memory.take(bytes); });
            }))
            return refusal;
        start_ms = window.start_ms;

        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(qr_buffer.data(), qr_buffer.size(), version);

        if(!bt.has_key("video_codec_name") || !bt.has_key("video_codec_parameters") || bt["video_codec_name"].get_string().empty())
        {
            // Nothing recorded in the window: an empty reply, as for a window with no whole GOP.
            r_server_response empty;
            empty.set_content_type("video/mp4");
            empty.add_additional_header("X-Revere-Next-Start", r_string_utils::int64_to_s(start_ms));
            return empty;
        }

        auto codec_name   = bt["video_codec_name"].get_string();
        auto codec_params = bt["video_codec_parameters"].get_string();
        auto codec_id     = r_av::encoding_to_av_codec_id(codec_name);
        bool is_h265      = (codec_id == AV_CODEC_ID_HEVC);

        if(codec_id != AV_CODEC_ID_H264 && codec_id != AV_CODEC_ID_HEVC)
            R_THROW(("Passthrough fmp4 supports only H.264/H.265 (got %s).", codec_name.c_str()));

        // --- pass 1: index the video frames so the GOP boundaries are known
        // before anything is muxed.
        struct vf { size_t idx; int64_t ts; bool key; };
        vector<vf> vframes;
        size_t n_frames = bt.has_key("frames") ? bt["frames"].size() : 0;
        for(size_t fi = 0; fi < n_frames; ++fi)
        {
            if(!bt["frames"].has_index(fi)) continue;
            if(bt["frames"][fi]["stream_id"].get_value<int>() != R_STORAGE_MEDIA_TYPE_VIDEO) continue;
            vframes.push_back({fi,
                               bt["frames"][fi]["ts"].get_value<int64_t>(),
                               bt["frames"][fi].has_key("key") && bt["frames"][fi]["key"].get_string() == "true"});
        }

        // The last key frame at or before start_ms (the query backs up to one, so
        // this is normally [0]; if start_ms itself is a key frame — a window that
        // begins at a recorded segment's first frame — prefer it over an earlier
        // one the storage query may have backed up to across the gap), falling
        // back to the first key frame; then the last key frame after it, which
        // is where this window stops.
        size_t first_i = vframes.size();
        for(size_t i = 0; i < vframes.size(); ++i)
            if(vframes[i].key && (first_i == vframes.size() || vframes[i].ts <= start_ms))
                first_i = i;
        size_t cut_i = vframes.size();
        through_end = fmp4_through_end(through_end, window,
                                       (size_t)count_if(vframes.begin(), vframes.end(), [](const vf& f){ return f.key; }));
        if(!through_end)
            for(size_t i = vframes.size(); i > first_i + 1 && cut_i == vframes.size(); --i)
                if(vframes[i-1].key) cut_i = i - 1;

        if(first_i >= vframes.size() || (!through_end && cut_i == vframes.size()))
        {
            // Not a whole GOP in the window yet (or, with through_end, no frames
            // at all): nothing to emit, come back later.
            r_server_response empty;
            empty.set_content_type("video/mp4");
            empty.add_additional_header("X-Revere-Next-Start", r_string_utils::int64_to_s(start_ms));
            return empty;
        }

        int64_t first_ts = vframes[first_i].ts;

        // --- stream description from the stored parameter sets.
        r_nullable<float> fr = r_pipeline::get_video_codec_framerate(codec_params);

        // Mean real frame period of the emitted frames [first_i, cut_i): n frames
        // span n-1 periods. One frame: fall back to the SPS rate, then 30 fps.
        size_t n_emit = cut_i - first_i;
        double frame_ms = (!fr.is_null() && fr.value() > 0.f) ? 1000.0 / fr.value() : 1000.0 / 30.0;
        if(n_emit >= 2)
        {
            int64_t span = vframes[cut_i-1].ts - first_ts;
            if(span > 0) frame_ms = (double)span / (double)(n_emit - 1);
        }

        // Normal: stop before the last key frame. through_end: everything, and
        // the next window starts one frame period after the last frame.
        int64_t cut_ts = through_end ? vframes[cut_i-1].ts + max((int64_t)1, (int64_t)llround(frame_ms))
                                     : vframes[cut_i].ts;

        if(fr.is_null())
            fr.set_value((float)(1000.0 / frame_ms));

        uint16_t width = 0, height = 0;
        int profile = 0, level = 0;
        string mse_codecs;
        // Annex-B extradata, as the export remux uses: libavformat's mov muxer
        // builds the avcC/hvcC itself from it and, seeing Annex-B extradata,
        // converts the Annex-B access units to length-prefixed samples.
        vector<uint8_t> extradata;
        if(is_h265)
        {
            auto sps = r_pipeline::get_h265_sps(codec_params);
            if(!sps.is_null())
            {
                auto info = r_pipeline::parse_h265_sps(sps.value());
                width = info.width; height = info.height;
                profile = info.profile_idc; level = info.level_idc;
                mse_codecs = _h265_mse_codec_string(info.profile_idc, info.level_idc);
            }
            else mse_codecs = "hvc1.1.6.L120.B0";
            extradata = r_pipeline::get_video_codec_extradata(codec_name, codec_params);
        }
        else
        {
            auto sps = r_pipeline::get_h264_sps(codec_params);
            auto pps = r_pipeline::get_h264_pps(codec_params);
            if(sps.is_null())
            {
                // Stored codec params without sprop-parameter-sets: the camera
                // sends SPS/PPS inline in its IDR frames instead. Lift them from
                // the first key frame (in the start-code-prefixed form the
                // get_h264_* helpers return) so the init segment is still valid.
                auto& kf = bt["frames"][vframes[first_i].idx]["data"].get_blob();
                auto raw_sps = _extract_annexb_nalu(kf.data(), kf.size(), 7);
                auto raw_pps = _extract_annexb_nalu(kf.data(), kf.size(), 8);
                if(!raw_sps.empty())
                {
                    vector<uint8_t> v{0, 0, 0, 1}; v.insert(v.end(), raw_sps.begin(), raw_sps.end());
                    sps.set_value(v);
                }
                if(!raw_pps.empty())
                {
                    vector<uint8_t> v{0, 0, 0, 1}; v.insert(v.end(), raw_pps.begin(), raw_pps.end());
                    pps.set_value(v);
                }
            }
            if(!sps.is_null())
            {
                auto info = r_pipeline::parse_h264_sps(sps.value());
                width = info.width; height = info.height;
                profile = info.profile_idc; level = info.level_idc;
                mse_codecs = _h264_mse_codec_string(sps.value());
                extradata  = r_pipeline::make_h264_extradata(sps, pps);
            }
            else mse_codecs = "avc1.4d4029";
        }
        if(width == 0 || height == 0)
        {
            if(args.find("width") != args.end() && args.find("height") != args.end())
            {
                width  = request_number(args["width"], "width", r_string_utils::s_to_uint16);
                height = request_number(args["height"], "height", r_string_utils::s_to_uint16);
            }
            else R_THROW(("Passthrough fmp4: no SPS in stored codec parameters and no width/height given."));
        }

        // Without parameter sets the init segment can't describe the stream and
        // the mov muxer wouldn't convert the Annex-B samples; let the client fall
        // back to stills rather than hand it an unplayable fragment.
        if(extradata.empty())
            R_THROW(("Passthrough fmp4: no SPS/PPS available for %s stream.", codec_name.c_str()));

        r_muxer muxer("", /*output_to_buffer=*/true, "mp4");
        muxer.enable_fragmented_mp4();
        muxer.add_video_stream(av_d2q(fr.value(), 10000), codec_id, width, height, profile, level);
        muxer.set_video_extradata(extradata);

        // --- audio: AAC straight through; G.711 transcoded to AAC; anything
        // else (or audio=0) dropped.
        bool audio_passthrough = false;
        _fmp4_aac_audio audio_aac;
        if(want_audio && _fmp4_has_audio(bt))
        {
            auto a_name   = bt["audio_codec_name"].get_string();
            auto a_params = bt["audio_codec_parameters"].get_string();
            auto a_id     = r_av::encoding_to_av_codec_id(a_name);
            if(a_id == AV_CODEC_ID_PCM_MULAW || a_id == AV_CODEC_ID_PCM_ALAW)
            {
                audio_aac.init(bt, muxer);
            }
            else if(a_id == AV_CODEC_ID_AAC)
            {
                r_nullable<int> a_rate, a_chans;
                for(auto& part : r_string_utils::split(a_params, ","))
                {
                    auto kv = r_string_utils::split(part, "=");
                    if(kv.size() != 2) continue;
                    if(r_string_utils::strip(kv[0]) == "sc_audio_rate")     a_rate.set_value(r_string_utils::s_to_int(kv[1]));
                    if(r_string_utils::strip(kv[0]) == "sc_audio_channels") a_chans.set_value(r_string_utils::s_to_int(kv[1]));
                }
                if(a_chans.is_null()) a_chans.set_value(1);
                if(!a_rate.is_null())
                {
                    muxer.add_audio_stream(AV_CODEC_ID_AAC, (uint8_t)a_chans.value(), (uint32_t)a_rate.value());
                    auto asc = r_pipeline::get_audio_codec_extradata(a_params);
                    if(!asc.empty())
                        muxer.set_audio_extradata(asc);
                    audio_passthrough = true;
                }
            }
        }

        muxer.open();

        // --- pass 2: write every frame with ts in [first_ts, cut_ts) — selected
        // by timestamp, not index, since the query may list audio after video.
        // PTS is 0-based at first_ts in a 1/1000 timebase; DTS == PTS (IP camera
        // streams carry no B-frames, exactly as the export remux assumes).
        for(size_t fi = 0; fi < n_frames; ++fi)
        {
            if(_stopping())
                R_THROW(("fMP4 passthrough aborted: server shutting down."));
            if(conn.peer_closed())
                R_THROW(("fMP4 passthrough aborted: client disconnected."));

            if(!bt["frames"].has_index(fi)) continue;

            auto sid = bt["frames"][fi]["stream_id"].get_value<int>();
            auto ts  = bt["frames"][fi]["ts"].get_value<int64_t>();
            if(ts < first_ts || ts >= cut_ts) continue;

            auto frame = bt["frames"][fi]["data"].get_blob();

            if(sid == R_STORAGE_MEDIA_TYPE_VIDEO)
            {
                bool key = bt["frames"][fi].has_key("key") && bt["frames"][fi]["key"].get_string() == "true";
                muxer.write_video_frame(frame.data(), frame.size(), ts - first_ts, ts - first_ts, {1, 1000}, key);
            }
            else if(sid == R_STORAGE_MEDIA_TYPE_AUDIO && audio_passthrough)
            {
                muxer.write_audio_frame(frame.data(), frame.size(), ts - first_ts, {1, 1000});
            }
            else if(sid == R_STORAGE_MEDIA_TYPE_AUDIO && audio_aac.ready())
            {
                audio_aac.feed(muxer, ts, first_ts, frame.data(), frame.size());
            }
        }

        if(audio_aac.ready())
            audio_aac.flush(muxer);

        muxer.finalize();

        if(audio_passthrough || audio_aac.ready()) mse_codecs += ",mp4a.40.2";

        r_server_response response;
        response.set_content_type("video/mp4");
        response.add_additional_header("X-Revere-Codecs", mse_codecs);
        response.add_additional_header("X-Revere-First-Ts", r_string_utils::int64_to_s(first_ts));
        response.add_additional_header("X-Revere-Next-Start", r_string_utils::int64_to_s(cut_ts));
        response.add_additional_header("X-Revere-Frame-Duration-Ms", r_string_utils::format("%.3f", frame_ms));
        response.set_body(muxer.buffer_size(), muxer.buffer());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to remux passthrough fmp4."));
}

r_http::r_server_response r_ws::_get_finalize_transcode_stream(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();

        if(args.find("handle") == args.end())
            R_STHROW(r_http_400_exception, ("Missing handle."));

        auto handle = args["handle"];

        {
            lock_guard<mutex> lock(_sessions_mutex);
            auto it = _sessions.find(handle);
            if(it == _sessions.end())
                R_STHROW(r_http_404_exception, ("Unknown transcode handle: %s", handle.c_str()));
            _sessions.erase(it);
        }

        r_server_response response;
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to finalize transcode stream."));
}

r_http::r_server_response r_ws::_get_transcode_export(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto exports_path = _top_dir + PATH_SLASH + "exports";
        if(!r_fs::file_exists(exports_path))
            r_fs::mkdir(exports_path);

        auto args = request.get_uri().get_get_args();

        if(args.find("camera_id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));
        if(args.find("start_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing start_time."));
        if(args.find("end_time") == args.end())
            R_STHROW(r_http_400_exception, ("Missing end_time."));
        if(args.find("file_name") == args.end())
            R_STHROW(r_http_400_exception, ("Missing file_name."));
        if(!is_safe_export_filename(args["file_name"]))
            R_STHROW(r_http_400_exception, ("Invalid file_name."));
        _camera_or_404(_devices, args["camera_id"]);
        if(args.find("width") == args.end())
            R_STHROW(r_http_400_exception, ("Missing width."));
        if(args.find("height") == args.end())
            R_STHROW(r_http_400_exception, ("Missing height."));
        if(args.find("bitrate") == args.end())
            R_STHROW(r_http_400_exception, ("Missing bitrate."));
        if(args.find("framerate_num") == args.end())
            R_STHROW(r_http_400_exception, ("Missing framerate_num."));
        if(args.find("framerate_den") == args.end())
            R_STHROW(r_http_400_exception, ("Missing framerate_den."));

        export_job job;
        job.id = r_uuid::generate();
        job.type = export_type::transcode;
        job.camera_id = args["camera_id"];
        job.start_time = request_time(args["start_time"], "start_time");
        job.end_time = request_time(args["end_time"], "end_time");
        job.file_name = args["file_name"];
        job.exports_path = exports_path;
        job.width = request_number(args["width"], "width", r_string_utils::s_to_uint16);
        job.height = request_number(args["height"], "height", r_string_utils::s_to_uint16);
        job.bitrate = request_number(args["bitrate"], "bitrate", r_string_utils::s_to_uint32);
        job.framerate_num = request_number(args["framerate_num"], "framerate_num", r_string_utils::s_to_uint32);
        job.framerate_den = request_number(args["framerate_den"], "framerate_den", r_string_utils::s_to_uint32);
        job.codec = (args.find("codec") != args.end()) ? r_string_utils::to_lower(args["codec"]) : "h264";

        _admit_export(job);

        _export_q.post(job);

        json j;
        j["id"] = job.id;

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }

    R_STHROW(r_http_500_exception, ("Failed to enqueue transcode export."));
}

void r_ws::_transcode_export(export_job& job)
{
    r_export_output output(job.exports_path, job.file_name);   // before the muxer: see r_export_output

    r_muxer muxer(output.temp_path());
    muxer.enable_faststart();
    size_t video_in = 0, video_decoded = 0;  // transcode_mostly_failed

    auto output_width = job.width;
    auto output_height = job.height;
    auto bitrate = job.bitrate;
    auto framerate_num = job.framerate_num;
    auto framerate_den = job.framerate_den;
    string output_codec = job.codec;
    AVRational framerate{(int)framerate_num, (int)framerate_den};

    bool has_audio = false;
    int64_t ts_first_frame = 0;
    int64_t encoder_frame_count = 0;

    unique_ptr<r_video_decoder> decoder;
    unique_ptr<r_video_encoder> encoder;

    // Pieces overlap by up to a GOP (see _export()). Without this, the overlapping video
    // was decoded and re-encoded twice (a repeated stutter at every piece boundary) and the
    // overlapping audio went backwards, making the muxer throw and drop the rest of the piece.
    export_ts_filter ts_filter;

    unique_ptr<r_export_audio> audio;

    // A short piece at a time: see EXPORT_PIECE.
    r_export_pieces pieces(job.start_time, job.end_time);
    system_clock::time_point rs, re;
    while(pieces.next(rs, re))
    {
        if(!_export_running) break;

        auto qr_buffer = query_get_video(_top_dir, _devices, job.camera_id, rs, re);
        _set_export_percent(job.id, pieces.percent_done());

        try
        {
            uint32_t version = 0;
            auto bt = r_blob_tree::deserialize(qr_buffer.data(), qr_buffer.size(), version);
            qr_buffer = vector<uint8_t>();

            // No frames: a gap in the recording. Nothing to write, and nothing went wrong.
            if(!bt.has_key("frames"))
                continue;

            if(!output.is_open())
            {
                if(!bt.has_key("video_codec_name"))
                    R_THROW(("Blob tree missing video_codec_name."));
                if(!bt.has_key("video_codec_parameters"))
                    R_THROW(("Blob tree missing video_codec_parameters."));

                auto in_codec_name   = bt["video_codec_name"].get_string();
                auto in_codec_params = bt["video_codec_parameters"].get_string();

                has_audio = bt.has_key("has_audio") && (bt["has_audio"].get_string() == "true");

                auto in_codec_id  = r_av::encoding_to_av_codec_id(in_codec_name);
                auto in_extradata = r_pipeline::get_video_codec_extradata(in_codec_name, in_codec_params);

                decoder = make_unique<r_video_decoder>(in_codec_id, r_av::r_find_best_hw_accel(in_codec_id));
                if(!in_extradata.empty())
                    decoder->set_extradata(in_extradata);

                bool is_h265 = (output_codec == "h265" || output_codec == "hevc");
                auto out_codec_id = r_av::encoding_to_av_codec_id(output_codec);
                int profile = is_h265 ? AV_PROFILE_HEVC_MAIN : AV_PROFILE_H264_MAIN;
                int level   = is_h265 ? 120 : 41;

                encoder = make_unique<r_video_encoder>(
                    out_codec_id,
                    bitrate,
                    output_width,
                    output_height,
                    framerate,
                    AV_PIX_FMT_YUV420P,
                    0,
                    (uint16_t)framerate_num,
                    profile,
                    level,
                    "",
                    "",
                    r_find_best_hw_accel_encoder(out_codec_id)
                );
                R_LOG_INFO("[EXPORT] Job %s: encoding with %s", job.id.c_str(), encoder->name());

                // Use the encoder's own AVCC/HVCC extradata to configure the muxer.
                // profile and level were already computed above and used to create the
                // encoder, so they are the authoritative values for the mux header too.
                auto enc_extradata = encoder->get_extradata();
                muxer.add_video_stream(framerate, out_codec_id, output_width, output_height, profile, level);
                muxer.set_video_extradata(enc_extradata);

                if(has_audio)
                {
                    if(!bt.has_key("audio_codec_name") || !bt.has_key("audio_codec_parameters"))
                        R_THROW(("Blob tree missing audio codec name or parameters but has audio!"));
                    auto audio_codec_name = bt["audio_codec_name"].get_string();
                    audio = make_unique<r_export_audio>(audio_codec_name, bt["audio_codec_parameters"].get_string(), job.file_name);
                    _log_export_audio(job.id, audio_codec_name, *audio);
                    audio->add_stream(muxer);
                }

                muxer.open();
                output.opened();
            }

            size_t n_frames = bt["frames"].size();
            for(size_t fi = 0; fi < n_frames; ++fi)
            {
                // Cooperative shutdown: this runs on the background export
                // thread (joined separately in stop()), so it polls the export
                // running flag rather than the web server.
                if(!_export_running.load(std::memory_order_acquire))
                    R_THROW(("Transcode export aborted: server shutting down."));

                if(!bt["frames"].has_index(fi)) continue;

                auto sid        = bt["frames"][fi]["stream_id"].get_value<int>();
                auto ts         = bt["frames"][fi]["ts"].get_value<int64_t>();
                if(!ts_filter.accept(sid, ts))
                    continue;

                auto frame_data = bt["frames"][fi]["data"].get_blob();

                if(ts_first_frame == 0)
                    ts_first_frame = ts;

                int64_t rel_ts = ts - ts_first_frame;

                if(sid == R_STORAGE_MEDIA_TYPE_VIDEO)
                {
                    ++video_in;
                    decoder->attach_buffer(frame_data.data(), frame_data.size());
                    auto dec_state = decoder->decode();

                    if(dec_state != R_CODEC_STATE_HAS_OUTPUT && dec_state != R_CODEC_STATE_AGAIN_HAS_OUTPUT)
                        continue;
                    ++video_decoded;

                    auto decoded = decoder->get(AV_PIX_FMT_YUV420P, output_width, output_height, 1);

                    // Use a monotonic frame counter rather than rescaling from ms.
                    // av_rescale_q(33ms, {1,1000}, {1,30}) == 0 due to integer truncation,
                    // which produces duplicate/invalid PTS values.
                    encoder->attach_buffer(decoded->data(), decoded->size(), encoder_frame_count++);

                    while(true)
                    {
                        auto enc_state = encoder->encode();
                        if(enc_state != R_CODEC_STATE_HAS_OUTPUT) break;
                        auto pi = encoder->get();
                        // libx264 lookahead makes the first packet's DTS negative.
                        // Clamp to 0 so av_interleaved_write_frame doesn't reject it.
                        int64_t out_dts = max((int64_t)0, pi.dts);
                        muxer.write_video_frame(pi.data, pi.size, pi.pts, out_dts, pi.time_base, pi.key);
                    }
                }
                else if(sid == R_STORAGE_MEDIA_TYPE_AUDIO && audio)
                {
                    audio->write(muxer, frame_data.data(), frame_data.size(), rel_ts);
                }
            }
        }
        catch(const exception& ex)
        {
            R_LOG_WARNING("_transcode_export(): skipping piece [%s -> %s]: %s",
                r_time_utils::tp_to_iso_8601(rs, false).c_str(),
                r_time_utils::tp_to_iso_8601(re, false).c_str(),
                ex.what()
            );
            output.skipped(ex.what());
        }
    }

    // The whole export mostly didn't decode: fail it, rather than ship the last good picture repeated.
    if(output.is_open() && transcode_mostly_failed(video_in, video_decoded))
        R_THROW(("Transcode export failed: %zu of %zu video frames decoded.", video_decoded, video_in));

    if(output.is_open() && encoder)
    {
        auto flush_state = encoder->flush();
        while(flush_state == R_CODEC_STATE_HAS_OUTPUT)
        {
            auto pi = encoder->get();
            int64_t out_dts = max((int64_t)0, pi.dts);
            muxer.write_video_frame(pi.data, pi.size, pi.pts, out_dts, pi.time_base, pi.key);
            flush_state = encoder->flush();
        }
    }

    if(output.is_open() && audio)
        audio->flush(muxer);

    output.finish(muxer);
}

r_http::r_server_response r_ws::_get_export_progress(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();

        if(args.find("id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing id."));

        auto id = args["id"];

        lock_guard<mutex> lock(_export_progress_mutex);
        auto it = _export_progress.find(id);
        if(it == _export_progress.end())
            R_STHROW(r_http_404_exception, ("Export not found: %s", id.c_str()));

        json j;
        j["id"] = id;
        j["percent_complete"] = it->second.percent_complete;
        j["failed"] = it->second.failed;

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to get export progress."));
}

r_http::r_server_response r_ws::_get_export_download(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        auto args = request.get_uri().get_get_args();
        if(args.find("id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing id."));
        auto id = args["id"];

        std::string file_path;
        {
            lock_guard<mutex> lock(_export_progress_mutex);
            auto it = _export_progress.find(id);
            if(it == _export_progress.end())
                R_STHROW(r_http_404_exception, ("Export not found: %s", id.c_str()));
            if(it->second.percent_complete < 100)
                R_STHROW(r_http_500_exception, ("Export not yet complete: %s", id.c_str()));
            file_path = it->second.file_path;
        }

        if(!r_fs::file_exists(file_path))
            R_STHROW(r_http_404_exception, ("Export file missing on disk: %s", file_path.c_str()));

        // basename for Content-Disposition.
        auto slash = file_path.find_last_of("/\\");
        auto file_name = (slash == std::string::npos) ? file_path : file_path.substr(slash + 1);

        auto bytes = r_fs::read_file(file_path);

        r_server_response response;
        response.set_content_type("video/quicktime");
        response.add_additional_header(
            "Content-Disposition",
            string("attachment; filename=\"") + file_name + "\""
        );
        response.set_body(std::move(bytes));

        // Delete the file and forget the job once we've assembled the response.
        // If write_response then fails, the user can't retry — but they can just
        // re-run the export. Cleaner than letting orphaned files accumulate.
        try { r_fs::remove_file(file_path); } catch(...) {}
        {
            lock_guard<mutex> lock(_export_progress_mutex);
            _export_progress.erase(id);
        }

        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to download export."));
}

r_http::r_server_response r_ws::_get_camera_profiles(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    try
    {
        auto args = request.get_uri().get_get_args();

        if(args.find("camera_id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));

        auto maybe_camera = _devices.get_camera_by_id(args["camera_id"]);
        if(maybe_camera.is_null())
            R_STHROW(r_http_404_exception, ("Unknown camera id: %s", args["camera_id"].c_str()));
        auto camera = maybe_camera.value();

        if(camera.ipv4.is_null() || camera.xaddrs.is_null())
            R_STHROW(r_http_400_exception, ("Camera is missing ipv4/xaddrs (not an ONVIF discovery)."));

        r_nullable<string> username, password;
        if(args.find("username") != args.end()) username.set_value(args["username"]);
        if(args.find("password") != args.end()) password.set_value(args["password"]);

        auto profiles = _agent.get_camera_profiles(camera.ipv4.value(), camera.xaddrs.value(), username, password, camera.onvif_port, camera.onvif_protocol);

        json j;
        j["profiles"] = json::array();
        for(auto& p : profiles)
        {
            // Only H.264/H.265 are recordable; hide anything else (e.g. MJPEG).
            if(p.encoding != "H264" && p.encoding != "H265")
                continue;
            j["profiles"].push_back({
                {"token",    p.token},
                {"encoding", p.encoding},
                {"width",    p.width},
                {"height",   p.height}
            });
        }

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to get camera profiles."));
}

// POST /reboot {camera_id, action: "get" | "reboot" | "set_auto", auto?, after_min?}: r_reboot_keeper::request. Like
// /imaging, the local token may call it, so the cloud plugin can carry a reboot asked for in the app; who asked is logged.
r_http::r_server_response r_ws::_post_reboot(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    _require_auth(request);

    auto body = request.get_body_as_string();
    auto req = json::parse(body, nullptr, false);
    if(req.is_object() && req.value("action", json("get")) != json("get"))
    {
        const auto token = _request_token(request);
        const auto by = caller_kind(_auth, token, _from_the_agent(conn, request, "/reboot"));
        R_LOG_INFO("Camera reboot %s asked for by %s", req.value("action", json("")).dump().c_str(), caller_kind_words(by).c_str());
    }

    auto reply = _reboot_keeper->request(body);
    r_server_response response((status_code)reply.status);
    response.set_content_type("text/json");
    response.set_body(reply.body.dump());
    return response;
}

r_http::r_server_response r_ws::_post_imaging(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    // The camera's picture flip (ONVIF Media Rotate): {camera_id, action: "get" | "set_flip", flip, profile_token?}.
    // Answers {status: "ok", flip: {supported, on, reboot}}, as the camera now has it; reboot: the camera restarts to
    // apply a change (after a set, it's restarting now). A failure is {error, code}, as /ptz's:
    // "bad_request", "unknown_camera", "no_onvif" (501: no ONVIF address), "unsupported" (501: a set the camera
    // offers no flip for), "unreachable" or "camera_error" (502).
    auto failure = [](status_code status, const string& code, const string& error) {
        json j;
        j["error"] = error;
        j["code"] = code;
        r_server_response response(status);
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    };

    json req;
    try
    {
        req = json::parse(request.get_body_as_string());
    }
    catch(const std::exception&)
    {
        return failure(response_bad_request, "bad_request", "The request isn't JSON.");
    }
    if(!req.is_object() || !req.contains("camera_id") || !req["camera_id"].is_string())
        return failure(response_bad_request, "bad_request", "Missing camera_id.");
    auto camera_id = req["camera_id"].get<string>();

    auto maybe_camera = _devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        return failure(response_not_found, "unknown_camera", "No camera with that id.");
    auto camera = maybe_camera.value();
    // Held for a different device at its address: its login is not sent there (r_disco/r_address_check.h).
    if(!_devices.get_address_check(camera_id).is_null())
        return failure(response_conflict, "address_held", "A different device answers at this camera's address, so its login is not sent there until you confirm it is your camera.");
    if(camera.ipv4.is_null() || camera.xaddrs.is_null())
        return failure(response_not_implemented, "no_onvif", "This camera wasn't found by ONVIF discovery, so its picture can't be set.");

    r_disco::r_imaging_command cmd;
    try
    {
        auto action = req.value("action", string("get"));
        if(action == "set_flip")
        {
            if(!req.contains("flip") || !req["flip"].is_boolean())
                return failure(response_bad_request, "bad_request", "set_flip requires flip, true or false.");
            cmd.op = r_disco::r_imaging_command::op_t::set_flip;
            cmd.flip = req["flip"].get<bool>();
        }
        else if(action != "get")
            return failure(response_bad_request, "bad_request", "Unknown imaging action.");
        cmd.profile_token = req.value("profile_token", string());
    }
    catch(const std::exception&)
    {
        return failure(response_bad_request, "bad_request", "An imaging field has the wrong type.");
    }

    try
    {
        auto flip = _agent.imaging_control(
            camera.ipv4.value(), camera.xaddrs.value(),
            camera.rtsp_username, camera.rtsp_password, cmd,
            camera.onvif_port, camera.onvif_protocol
        );
        json j;
        j["status"] = "ok";
        j["flip"] = {{"supported", flip.supported}, {"on", flip.on}, {"reboot", flip.reboot}};
        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    catch(const r_disco::r_ptz_error& ex)
    {
        R_LOG_ERROR("Imaging %s on camera %s failed (%s): %s", req.value("action", string("get")).c_str(), camera_id.c_str(), ex.code().c_str(), ex.what());
        if(ex.code() == "unsupported")
            return failure(response_not_implemented, "unsupported", "This camera doesn't offer a picture flip over ONVIF.");
        if(ex.code() == "unreachable")
            return failure(response_bad_gateway, "unreachable", "The camera's ONVIF service didn't answer.");
        return failure(response_bad_gateway, "camera_error", "The camera didn't change its picture.");
    }
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
        return failure(response_internal_server_error, "camera_error", "The camera didn't change its picture.");
    }
}

r_http::r_server_response r_ws::_post_ptz(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    // Every answer is JSON. A failure is {error, code}: "bad_request", "unknown_camera", "no_ptz" (501: the
    // camera has no ONVIF PTZ service), "unreachable" or "camera_error" (502). error is a fixed sentence; the
    // camera's own words, which can name its address, go to the log only.
    auto failure = [](status_code status, const string& code, const string& error) {
        json j;
        j["error"] = error;
        j["code"] = code;
        r_server_response response(status);
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    };

    json req;
    try
    {
        req = json::parse(request.get_body_as_string());
    }
    catch(const std::exception&)
    {
        return failure(response_bad_request, "bad_request", "The request isn't JSON.");
    }

    if(!req.contains("camera_id") || !req["camera_id"].is_string())
        return failure(response_bad_request, "bad_request", "Missing camera_id.");
    auto camera_id = req["camera_id"].get<string>();

    auto maybe_camera = _devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        return failure(response_not_found, "unknown_camera", "No camera with that id.");
    auto camera = maybe_camera.value();
    // Held for a different device at its address: its login is not sent there (r_disco/r_address_check.h).
    if(!_devices.get_address_check(camera_id).is_null())
        return failure(response_conflict, "address_held", "A different device answers at this camera's address, so its login is not sent there until you confirm it is your camera.");

    // A camera added by its RTSP URL has no ONVIF address to send PTZ to.
    if(camera.ipv4.is_null() || camera.xaddrs.is_null())
        return failure(response_not_implemented, "no_ptz", "This camera wasn't found by ONVIF discovery, so it has no PTZ.");

    r_disco::r_ptz_command cmd;
    try
    {
        auto action = req.value("action", string("stop"));
        if(action == "move")
        {
            cmd.op = r_disco::r_ptz_command::op_t::move;
            cmd.pan = req.value("pan", 0.0f);
            cmd.tilt = req.value("tilt", 0.0f);
            cmd.zoom = req.value("zoom", 0.0f);
            cmd.timeout = req.value("timeout", string());
            // Sent to the camera as is, and read for Revere's own Stop: only a duration it can read.
            if(!cmd.timeout.empty() && r_disco::ptz_timeout_ms(cmd.timeout).is_null())
                return failure(response_bad_request, "bad_request", "timeout must be an ONVIF duration from PT0.001S to PT24H, such as PT1S.");
        }
        else if(action == "stop")
            cmd.op = r_disco::r_ptz_command::op_t::stop;
        else if(action == "goto_preset")
        {
            cmd.op = r_disco::r_ptz_command::op_t::goto_preset;
            cmd.preset_token = req.value("preset_token", string());
            if(cmd.preset_token.empty())
                return failure(response_bad_request, "bad_request", "goto_preset requires preset_token.");
        }
        else if(action == "list_presets")
            cmd.op = r_disco::r_ptz_command::op_t::list_presets;
        else
            return failure(response_bad_request, "bad_request", "Unknown PTZ action.");

        cmd.profile_token = req.value("profile_token", string());
    }
    catch(const std::exception&)
    {
        // A field of the wrong type (json throws on a mismatched value()).
        return failure(response_bad_request, "bad_request", "A PTZ field has the wrong type.");
    }

    try
    {
        // Creds come from the stored (decrypted) camera, like the events worker.
        auto ptz_result = _agent.ptz_control(
            camera.ipv4.value(), camera.xaddrs.value(),
            camera.rtsp_username, camera.rtsp_password, cmd,
            camera.onvif_port, camera.onvif_protocol
        );

        json j;
        j["status"] = "ok";
        j["presets"] = json::array();
        for(auto& p : ptz_result.presets)
            j["presets"].push_back({{"token", p.token}, {"name", p.name}});
        // Which axes the camera can actually drive, on list_presets only and only
        // when the camera said: a missing flag is unknown, so a client keeps the
        // control rather than read it as "can't".
        if(cmd.op == r_disco::r_ptz_command::op_t::list_presets)
        {
            if(!ptz_result.supports_pan_tilt.is_null())
                j["supports_pan_tilt"] = ptz_result.supports_pan_tilt.value();
            if(!ptz_result.supports_zoom.is_null())
                j["supports_zoom"] = ptz_result.supports_zoom.value();
        }

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    catch(const r_disco::r_ptz_error& ex)
    {
        R_LOG_ERROR("PTZ %s on camera %s failed (%s): %s", req.value("action", string("stop")).c_str(), camera_id.c_str(), ex.code().c_str(), ex.what());
        if(ex.code() == "no_ptz")
            return failure(response_not_implemented, "no_ptz", "This camera has no ONVIF PTZ service.");
        if(ex.code() == "unreachable")
            return failure(response_bad_gateway, "unreachable", "The camera's ONVIF service didn't answer.");
        return failure(response_bad_gateway, "camera_error", "The camera didn't carry out the PTZ command.");
    }
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
        return failure(response_internal_server_error, "camera_error", "The camera didn't carry out the PTZ command.");
    }
}

// PTZ view's long edge: small enough to send several a second, never a full frame.
static constexpr uint16_t PTZ_VIEW_MIN_EDGE = 160;
static constexpr uint16_t PTZ_VIEW_MAX_EDGE = 1280;
static constexpr uint16_t PTZ_VIEW_DEFAULT_EDGE = 640;

// GET /ptz_view/frame?camera_id=&long_edge=&after=: the camera's newest decoded
// picture as a JPEG, for showing a PTZ move as it happens (r_frame_taps). The
// first ask starts decoding the camera's stream; it stops a few seconds after
// the last. after (epoch ms, X-Frame-Ts of the last picture) makes it answer 204
// while there's nothing newer, so a caller polling it sends each picture once.
// 404: no such camera, or it isn't recording; 503: too many cameras are
// being watched this way already.
r_http::r_server_response r_ws::_get_ptz_view_frame(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    auto args = request.get_uri().get_get_args();
    if(args.find("camera_id") == end(args) || args["camera_id"].empty())
        R_STHROW(r_http_400_exception, ("Missing camera_id."));
    auto camera_id = args["camera_id"];

    uint16_t long_edge = PTZ_VIEW_DEFAULT_EDGE;
    int64_t after = 0;
    try
    {
        if(args.find("long_edge") != end(args))
        {
            auto le = request_number(args["long_edge"], "long_edge", r_string_utils::s_to_uint16);
            long_edge = le < PTZ_VIEW_MIN_EDGE ? PTZ_VIEW_MIN_EDGE : le > PTZ_VIEW_MAX_EDGE ? PTZ_VIEW_MAX_EDGE : le;
        }
        if(args.find("after") != end(args))
            after = request_number(args["after"], "after", r_string_utils::s_to_int64);
    }
    catch(const std::exception&)
    {
        R_STHROW(r_http_400_exception, ("long_edge and after must be numbers."));
    }

    if(_devices.get_camera_by_id(camera_id).is_null())
        R_STHROW(r_http_404_exception, ("No camera with that id."));
    // Held for a different device at its address: no picture from it (and nothing is asked of it).
    if(!_devices.get_address_check(camera_id).is_null())
        R_STHROW(r_http_404_exception, ("That camera isn't recording."));

    auto result = _stream_keeper.ptz_view_frame(camera_id, long_edge, after);
    if(result.is_null())
        R_STHROW(r_http_404_exception, ("That camera isn't recording."));

    auto& r = result.value();
    if(r.status == r_frame_tap_status::too_many)
    {
        r_server_response response(response_service_unavailable);
        response.add_additional_header("Retry-After", "5");
        return response;
    }
    if(r.status == r_frame_tap_status::nothing_newer)
        return r_server_response(response_no_content);

    r_server_response response;
    response.set_content_type("image/jpeg");
    response.set_body(r.jpeg.size(), r.jpeg.data());
    response.add_additional_header("X-Frame-Ts", std::to_string(r.ts));
    return response;
}

r_http::r_server_response r_ws::_get_measure_camera(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    try
    {
        auto args = request.get_uri().get_get_args();

        if(args.find("camera_id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));
        _camera_or_404(_devices, args["camera_id"]);
        // Held for a different device at its address: nothing is measured there (its login would be sent).
        if(!_devices.get_address_check(args["camera_id"]).is_null())
            R_STHROW(r_http_400_exception, ("A different device answers at this camera's address; confirm it is your camera first."));

        measure_job job;
        job.camera_id = args["camera_id"];
        if(args.find("username") != args.end()) job.username.set_value(args["username"]);
        if(args.find("password") != args.end()) job.password.set_value(args["password"]);
        if(args.find("profile_token") != args.end()) job.profile_token = args["profile_token"];

        auto id = r_uuid::generate();

        {
            lock_guard<mutex> lock(_measure_mutex);
            _measure_jobs[id] = job;
            _measure_results[id] = measure_result{};   // percent_complete = 0
        }

        _measure_q.post(id);

        json j;
        j["id"] = id;

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to start camera measurement."));
}

void r_ws::_measure_entry_point()
{
    while(true)
    {
        auto item = _measure_q.poll(milliseconds(500));
        if(item.is_null())
        {
            if(!_measure_running)
                break;
            continue;
        }

        auto job_id = item.value();

        // One camera at a time: a job for a camera that is being measured goes back in the queue and waits its turn.
        string camera_id;
        bool busy = false;
        {
            lock_guard<mutex> lock(_measure_mutex);
            auto job = _measure_jobs.find(job_id);
            if(job != _measure_jobs.end())
            {
                camera_id = job->second.camera_id;
                busy = !_measuring_cameras.claim(camera_id);
            }
        }
        if(busy)
        {
            _measure_q.post(job_id);
            this_thread::sleep_for(milliseconds(200));
            continue;
        }

        try
        {
            _measure(job_id);
        }
        catch(const exception& ex)
        {
            R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
            lock_guard<mutex> lock(_measure_mutex);
            auto it = _measure_results.find(job_id);
            if(it != _measure_results.end())
            {
                it->second.failed = true;
                it->second.error = ex.what();
            }
        }

        _measuring_cameras.release(camera_id);
        lock_guard<mutex> lock(_measure_mutex);
        auto it = _measure_results.find(job_id);
        if(it != _measure_results.end())
        {
            it->second.percent_complete = 100;
            it->second.completed_at = steady_clock::now();
        }
        _measure_jobs.erase(job_id);

        // Drop results that were completed and never collected within 5 minutes.
        auto cutoff = steady_clock::now() - minutes(5);
        for(auto it2 = _measure_results.begin(); it2 != _measure_results.end(); )
        {
            if(it2->second.percent_complete == 100 && it2->second.completed_at < cutoff)
                it2 = _measure_results.erase(it2);
            else
                ++it2;
        }
    }
}

void r_ws::_measure(const std::string& job_id)
{
    measure_job job;
    {
        lock_guard<mutex> lock(_measure_mutex);
        auto it = _measure_jobs.find(job_id);
        if(it == _measure_jobs.end())
            R_THROW(("Measure job vanished: %s", job_id.c_str()));
        job = it->second;
    }

    auto maybe_camera = _devices.get_camera_by_id(job.camera_id);
    if(maybe_camera.is_null())
        R_THROW(("Unknown camera id: %s", job.camera_id.c_str()));
    auto camera = maybe_camera.value();

    // Prefer the job's credentials; fall back to the camera's stored ones (a
    // manually-added camera carries the creds entered in the Add dialog).
    // get_camera_by_id returns them decrypted.
    r_nullable<string> username = job.username;
    r_nullable<string> password = job.password;
    if(username.is_null() && !camera.rtsp_username.is_null()) username = camera.rtsp_username;
    if(password.is_null() && !camera.rtsp_password.is_null()) password = camera.rtsp_password;

    if(!camera.xaddrs.is_null())
    {
        // ONVIF camera: interrogate the chosen profile — resolves the RTSP URL
        // and persists codec params into the devices DB (needed for measuring
        // and recording).
        if(camera.camera_name.is_null() || camera.ipv4.is_null() || camera.address.is_null())
            R_THROW(("Camera is missing discovery fields needed for interrogation."));

        _agent.interrogate_camera(
            camera.camera_name.value(),
            camera.ipv4.value(),
            camera.xaddrs.value(),
            camera.address.value(),
            username,
            password,
            job.profile_token,
            camera.onvif_port,
            camera.onvif_protocol
        );
    }
    else if(camera.rtsp_url.is_null())
    {
        R_THROW(("Camera has neither an ONVIF address nor an RTSP URL."));
    }
    // else: manually-added RTSP camera — query_measure_camera derives the codec
    // params from the stream's SDP, so no ONVIF interrogation is needed.

    // Stream ~15s to measure bitrate + grab a snapshot.
    auto m = query_measure_camera(_top_dir, _devices, job.camera_id, username, password, 320, 240);

    lock_guard<mutex> lock(_measure_mutex);
    auto it = _measure_results.find(job_id);
    if(it != _measure_results.end())
    {
        it->second.byte_rate   = m.byte_rate;
        it->second.video_codec = m.video_codec;
        it->second.jpeg        = std::move(m.jpeg);
    }
}

r_http::r_server_response r_ws::_get_measure_progress(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    try
    {
        auto args = request.get_uri().get_get_args();
        if(args.find("id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing id."));

        lock_guard<mutex> lock(_measure_mutex);
        auto it = _measure_results.find(args["id"]);
        if(it == _measure_results.end())
            R_STHROW(r_http_404_exception, ("Measure job not found: %s", args["id"].c_str()));

        json j;
        j["id"] = args["id"];
        j["percent_complete"] = it->second.percent_complete;
        j["failed"] = it->second.failed;
        if(it->second.failed)
            j["error"] = it->second.error;

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to get measure progress."));
}

r_http::r_server_response r_ws::_get_measure_result(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    try
    {
        auto args = request.get_uri().get_get_args();
        if(args.find("id") == args.end())
            R_STHROW(r_http_400_exception, ("Missing id."));
        auto id = args["id"];

        json j;
        {
            lock_guard<mutex> lock(_measure_mutex);
            auto it = _measure_results.find(id);
            if(it == _measure_results.end())
                R_STHROW(r_http_404_exception, ("Measure job not found: %s", id.c_str()));
            if(it->second.percent_complete < 100)
                R_STHROW(r_http_500_exception, ("Measurement not yet complete: %s", id.c_str()));
            if(it->second.failed)
                R_THROW(("Measurement failed: %s", it->second.error.c_str()));

            j["byte_rate"]   = it->second.byte_rate;
            j["video_codec"] = it->second.video_codec;
            j["jpeg_b64"]    = it->second.jpeg.empty()
                ? string()
                : r_string_utils::to_base64(it->second.jpeg.data(), it->second.jpeg.size());

            // One-shot: free the result (and its snapshot) once collected.
            _measure_results.erase(it);
        }

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to get measure result."));
}

r_http::r_server_response r_ws::_post_configure_camera(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    try
    {
        auto req = request_json(request.get_body_as_string());

        if(!req.contains("camera_id"))
            R_STHROW(r_http_400_exception, ("Missing camera_id."));
        if(!req.contains("byte_rate"))
            R_STHROW(r_http_400_exception, ("Missing byte_rate."));
        if(!req.contains("retention_days"))
            R_STHROW(r_http_400_exception, ("Missing retention_days."));

        auto camera_id      = req["camera_id"].get<string>();
        auto friendly_name  = req.value("friendly_name", string());
        bool do_motion      = req.value("do_motion_detection", true);
        double retention    = req["retention_days"].get<double>();
        int64_t byte_rate   = req["byte_rate"].get<int64_t>();

        r_nullable<string> username, password;
        if(req.contains("username") && !req["username"].is_null()) username.set_value(req["username"].get<string>());
        if(req.contains("password") && !req["password"].is_null()) password.set_value(req["password"].get<string>());

        query_configure_camera(_top_dir, _devices, camera_id, username, password, friendly_name, do_motion, retention, byte_rate);

        json j;
        j["camera_id"] = camera_id;
        j["status"] = "assigned";

        // use_substream: also set up the camera's smaller stream (as POST /camera_substream with sub_mode "on" does),
        // behind this reply. Off unless asked. "substream" says it was started ("pending"), or why it wasn't.
        // The camera is added by now: anything but true leaves it be, and a setup that couldn't be started is said
        // here, not as this request's failure.
        if(req.contains("use_substream") && req["use_substream"].is_boolean() && req["use_substream"].get<bool>())
        {
            try
            {
                substream_change change;
                change.sub_mode.set_value("on");
                auto plan = _substream_setups.request(camera_id, change);
                j["substream"] = !plan.ok ? plan.code : (plan.set_up ? "pending" : "ok");
            }
            catch(const std::exception& ex)
            {
                R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
                j["substream"] = "failed";
            }
        }

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to configure camera."));
}

static r_server_response _json_error(status_code code, const string& message);

// The web password typed again with a request that deletes recordings: its "password", if it has one.
static r_nullable<string> _typed_password(const json& req)
{
    r_nullable<string> typed;
    if(req.contains("password") && req["password"].is_string())
        typed.set_value(req["password"].get<string>());
    return typed;
}

r_http::r_server_response r_ws::_post_remove_camera(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    _require_auth(request);
    // The local token is a system plugin's: a plugin must not be able to stop a camera recording, move its files or
    // turn another plugin off, so these routes take a signed-in person's token only (r_erase_check.h). A POST never
    // reads the session cookie (r_web_password::request_token), so a page on another site can't post here either.
    // An appliance's own agent stands for its owner here (from_the_appliance_agent).
    const bool agent = _from_the_agent(conn, request, "/remove_camera");
    if(!agent && !from_a_person(_auth, _request_token(request)))
        return _json_error(response_forbidden, "Only a signed-in person removes a camera.");

    try
    {
        auto req = request_json(request.get_body_as_string());

        if(!req.contains("camera_id"))
            R_STHROW(r_http_400_exception, ("Missing camera_id."));

        auto camera_id    = req["camera_id"].get<string>();
        bool delete_files = req.value("delete_files", false);
        if(delete_files && !agent)
        {
            auto refused = _refuse_erase(conn, request, _typed_password(req));
            if(!refused.is_null())
                return refused.value();
        }

        // Kept when another camera entry uses them; the note says which (delete_camera_files).
        const auto kept_note = query_remove_camera(_top_dir, _devices, camera_id, delete_files);

        json j;
        j["camera_id"] = camera_id;
        j["status"] = "discovered";
        j["files_deleted"] = delete_files && kept_note.empty();
        j["files_kept_note"] = kept_note;

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to remove camera."));
}

r_http::r_server_response r_ws::_post_stop_camera(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    return _set_camera_stopped(conn, request, true);
}

r_http::r_server_response r_ws::_post_start_camera(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    return _set_camera_stopped(conn, request, false);
}

// POST {"camera_id"}: stops or starts an added camera's recording, across restarts. Nothing it recorded is deleted.
// Answers {"camera_id", "stopped"}; 404 when there is no added camera with that id. Unlike the other routes that stop
// a camera recording, the local token may call it too, so the cloud plugin can carry a stop asked for in the app
// (r_erase_check.h says why); who asked is logged, and kept with the stop for /cameras to show.
r_http::r_server_response r_ws::_set_camera_stopped(r_utils::r_socket_base& conn, const r_http::r_server_request& request, bool stopped)
{
    _require_auth(request);

    try
    {
        auto req = request_json(request.get_body_as_string());
        if(!req.contains("camera_id") || !req["camera_id"].is_string() || req["camera_id"].get<string>().empty())
            R_STHROW(r_http_400_exception, ("Missing camera_id."));
        auto camera_id = req["camera_id"].get<string>();

        const auto token = _request_token(request);
        const auto by = caller_kind(_auth, token, _from_the_agent(conn, request, stopped ? "/stop_camera" : "/start_camera"));
        if(!_devices.set_camera_stopped(camera_id, stopped, by))
            R_STHROW(r_http::r_http_404_exception, ("Unknown camera id: %s", request_value_shown(camera_id).c_str()));

        R_LOG_INFO("Camera %s %s by %s", camera_id.c_str(), stopped ? "stopped" : "started", caller_kind_words(by).c_str());

        json j;
        j["camera_id"] = camera_id;
        j["stopped"] = stopped;

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to %s camera.", stopped ? "stop" : "start"));
}

r_http::r_server_response r_ws::_post_update_camera_properties(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    try
    {
        auto req = request_json(request.get_body_as_string());

        if(!req.contains("camera_id"))
            R_STHROW(r_http_400_exception, ("Missing camera_id."));

        auto camera_id     = req["camera_id"].get<string>();
        bool do_motion     = req.value("do_motion_detection", false);
        bool do_prune      = req.value("do_motion_pruning", false);
        int  min_hours     = req.value("min_continuous_recording_hours", 24);
        r_nullable<string> motion_tier;
        if(req.contains("motion_tier"))
            motion_tier.set_value(req["motion_tier"].get<string>());
        // "camera" or "doorbell"; left as it is when absent.
        r_nullable<string> kind;
        if(req.contains("kind"))
        {
            if(!req["kind"].is_string())
                R_STHROW(r_http_400_exception, ("kind must be camera or doorbell."));
            kind.set_value(req["kind"].get<string>());
        }
        // "onvif" or "reolink_email"; left as it is when absent.
        r_nullable<string> press_source;
        if(req.contains("press_source"))
        {
            if(!req["press_source"].is_string())
                R_STHROW(r_http_400_exception, ("press_source must be onvif or reolink_email."));
            press_source.set_value(req["press_source"].get<string>());
        }

        // "main" or "sub": which stream it records from; left as it is when absent.
        r_nullable<string> record_from;
        if(req.contains("record_from"))
        {
            if(!req["record_from"].is_string())
                R_STHROW(r_http_400_exception, ("record_from must be main or sub."));
            record_from.set_value(req["record_from"].get<string>());
            // The substream has to be usable now (query_update_camera_properties checks the camera).
            auto maybe_camera = _devices.get_camera_by_id(camera_id);
            if(!maybe_camera.is_null() && record_from.value() == "sub" && !r_disco::record_from_sub(maybe_camera.value()) &&
               !substream_usable(maybe_camera.value()))
                R_STHROW(r_http_400_exception, ("The camera's smaller stream isn't available, so it can't record from it."));
        }

        query_update_camera_properties(_top_dir, _devices, camera_id, do_motion, do_prune, min_hours, motion_tier, kind, press_source, record_from);

        // Restart the recording context so the new settings take effect live —
        // the poll loop only re-applies stream-config changes, not these.
        _stream_keeper.bounce(camera_id);

        json j;
        j["camera_id"] = camera_id;
        j["status"] = "ok";

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to update camera properties."));
}

// A camera's smaller stream, from elsewhere than this computer's own window (the cloud plugin, for the app and the
// portal): body {camera_id, sub_mode?: "on" | "off", record_from?: "main" | "sub", sub_analysis?: true | false}, at
// least one of the three. sub_analysis (find motion in the smaller stream) is for a smaller stream that is on. Turning
// it on, or choosing to record from it while it isn't working, sets it up (r_substream_setup.h) behind this reply:
// the camera then reads sub_status "pending" here and in /cameras, and "ok" or "none: <reason>" once that is done.
// Turning it off puts a camera that records from it back on its main stream. Nothing else about the camera changes.
// The reply is {"ok": true, "state": {sub_mode, sub_status, sub_profile, record_from, record_from_effective,
// sub_analysis, analysis_effective, analysis_reason}} or
// {"ok": false, "code": "no_camera" | "busy" | "no_substream"}; a body that asks for nothing it can do is a 400.
r_http::r_server_response r_ws::_post_camera_substream(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    string camera_id;
    substream_change change;
    bool bad_analysis = false;
    try
    {
        auto req = request_json(request.get_body_as_string());
        if(req.contains("camera_id") && req["camera_id"].is_string())
            camera_id = req["camera_id"].get<string>();
        if(req.contains("sub_analysis"))
        {
            if(req["sub_analysis"].is_boolean())
                change.sub_analysis.set_value(req["sub_analysis"].get<bool>());
            else bad_analysis = true;
        }
        if(req.contains("sub_mode"))
            change.sub_mode.set_value(req["sub_mode"].is_string() ? req["sub_mode"].get<string>() : string());
        if(req.contains("record_from"))
            change.record_from.set_value(req["record_from"].is_string() ? req["record_from"].get<string>() : string());
    }
    catch(const std::exception&)
    {
    }
    if(camera_id.empty())
        R_STHROW(r_http_400_exception, ("Missing camera_id."));
    const char* const ASK = "Give sub_mode (on or off), record_from (main or sub), sub_analysis (true or false), or several; not off with sub or with sub_analysis true.";
    if(bad_analysis)
        R_STHROW(r_http_400_exception, ("%s", ASK));

    json j;
    try
    {
        auto plan = _substream_setups.request(camera_id, change);
        if(!plan.ok && plan.code == "invalid")
            R_STHROW(r_http_400_exception, ("%s", ASK));
        j["ok"] = plan.ok;
        if(!plan.ok)
            j["code"] = plan.code;
        else
        {
            auto camera = _devices.get_camera_by_id(camera_id);
            if(!camera.is_null())
            {
                // As /cameras has it: a smaller stream that is away records from main meanwhile.
                bool sub_away = false;
                motion_source_view motion_view;
                for(auto& status : _stream_keeper.fetch_stream_status())
                {
                    if(status.camera.id == camera_id)
                    {
                        sub_away = status.sub_away;
                        motion_view = status.motion_view;
                    }
                }
                // The change just made started its recording again, or left it as it was: either way it isn't
                // "not_recording" on that account.
                j["state"] = _substream_state_json(_substream_setups.view(camera.value()), sub_away, motion_view, true);
            }
        }
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
        j = json{{"ok", false}, {"code", "failed"}};
    }

    r_server_response response;
    response.set_content_type("text/json");
    response.set_body(j.dump());
    return response;
}

r_http::r_server_response r_ws::_post_forget_camera(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    _require_auth(request);
    // Forgetting drops any camera's row, an assigned one's too, which stops it recording: the same gate as removing
    // one (a person, or an appliance's own agent).
    if(!_from_the_agent(conn, request, "/forget_camera") && !from_a_person(_auth, _request_token(request)))
        return _json_error(response_forbidden, "Only a signed-in person forgets a camera.");

    try
    {
        auto req = request_json(request.get_body_as_string());

        if(!req.contains("camera_id"))
            R_STHROW(r_http_400_exception, ("Missing camera_id."));

        auto camera_id = req["camera_id"].get<string>();

        auto maybe_camera = _devices.get_camera_by_id(camera_id);
        if(maybe_camera.is_null())
            R_STHROW(r_http_404_exception, ("Unknown camera id: %s", camera_id.c_str()));

        // Drop the camera's row and clear the discovery agent's memory of it.
        // If the camera is still broadcasting ONVIF it will be re-discovered on
        // the next poll; this mirrors the desktop "Forget" button.
        auto camera = maybe_camera.value();
        _devices.remove_camera(camera);
        _agent.forget(camera_id);

        json j;
        j["camera_id"] = camera_id;
        j["status"] = "forgotten";

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to forget camera."));
}

// A person's answer to a camera's address change, from elsewhere than the
// desktop (the cloud plugin, for the app and portal): body {camera_id,
// new_ipv4}, new_ipv4 being the address the person was shown. The reply is
// always {"ok": true} or {"ok": false, "code": "no_move" | "moved_again" |
// "failed"}. A confirm answers once the new address is saved; the camera is
// re-checked there in the background, and that shows in /cameras after.
r_http::r_server_response r_ws::_answer_camera_move(const r_http::r_server_request& request, bool confirm)
{
    _require_auth(request);

    string camera_id, new_ipv4;
    try
    {
        auto req = request_json(request.get_body_as_string());
        if(req.contains("camera_id") && req["camera_id"].is_string())
            camera_id = req["camera_id"].get<string>();
        if(req.contains("new_ipv4") && req["new_ipv4"].is_string())
            new_ipv4 = req["new_ipv4"].get<string>();
    }
    catch(const std::exception&)
    {
    }
    if(camera_id.empty() || new_ipv4.empty())
        R_STHROW(r_http_400_exception, ("Missing camera_id or new_ipv4."));

    json j;
    try
    {
        auto answer = _agent.answer_camera_move(camera_id, new_ipv4, confirm);
        j["ok"] = answer == r_disco::move_answer::ok;
        if(answer == r_disco::move_answer::no_move)
            j["code"] = "no_move";
        else if(answer == r_disco::move_answer::moved_again)
            j["code"] = "moved_again";
    }
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
        j = {{"ok", false}, {"code", "failed"}};
    }

    r_server_response response;
    response.set_content_type("text/json");
    response.set_body(j.dump());
    return response;
}

// A person's answer to a camera held because a different device answers at its address (r_disco/r_address_check.h):
// that it is theirs. Body {camera_id, since_ms}, since_ms being the one the hold was shown with. The reply is
// {"ok": true} or {"ok": false, "code": "no_hold" | "changed" | "failed"}.
r_http::r_server_response r_ws::_post_camera_address_confirm(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    string camera_id;
    int64_t since_ms = 0;
    bool have_since = false;
    try
    {
        auto req = request_json(request.get_body_as_string());
        if(req.contains("camera_id") && req["camera_id"].is_string())
            camera_id = req["camera_id"].get<string>();
        if(req.contains("since_ms") && req["since_ms"].is_number_integer())
        {
            since_ms = req["since_ms"].get<int64_t>();
            have_since = true;
        }
    }
    catch(const std::exception&)
    {
    }
    if(camera_id.empty() || !have_since)
        R_STHROW(r_http_400_exception, ("Missing camera_id or since_ms."));

    json j;
    try
    {
        auto answer = _agent.confirm_address_check(camera_id, since_ms);
        j["ok"] = answer == r_disco::address_answer::ok;
        if(answer == r_disco::address_answer::no_hold)
            j["code"] = "no_hold";
        else if(answer == r_disco::address_answer::changed)
            j["code"] = "changed";
    }
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
        j = {{"ok", false}, {"code", "failed"}};
    }

    r_server_response response;
    response.set_content_type("text/json");
    response.set_body(j.dump());
    return response;
}

r_http::r_server_response r_ws::_post_camera_move_confirm(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    return _answer_camera_move(request, true);
}

r_http::r_server_response r_ws::_post_camera_move_dismiss(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    return _answer_camera_move(request, false);
}

static r_server_response _json_error(status_code code, const string& message);

r_http::r_server_response r_ws::_post_add_rtsp_camera(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    try
    {
        auto req = request_json(request.get_body_as_string());

        if(!req.contains("rtsp_url") || !req["rtsp_url"].is_string())
            R_STHROW(r_http_400_exception, ("Missing rtsp_url."));

        // The recorder connects to whatever this says, so it has to be a camera's address (r_rtsp_address.h).
        auto rtsp_url = rtsp_address_as_saved(req["rtsp_url"].get<string>());
        auto problem = rtsp_address_problem(rtsp_url);
        if(!problem.empty())
            return _json_error(response_bad_request, problem);

        // Manually-added RTSP camera. Mirrors the desktop "Add RTSP Source
        // Camera" dialog: a bare camera row in the discovered state, identified
        // only by its RTSP URL (no ONVIF xaddrs).
        r_camera c;
        c.id = r_uuid::generate();
        c.state = "discovered";
        c.camera_name.set_value(req.value("camera_name", string()));
        if(req.contains("ipv4") && !req["ipv4"].get<string>().empty())
            c.ipv4.set_value(req["ipv4"].get<string>());
        c.rtsp_url.set_value(rtsp_url);

        auto username = req.value("rtsp_username", string());
        if(!username.empty())
        {
            c.rtsp_username.set_value(username);
            c.rtsp_password.set_value(req.value("rtsp_password", string()));
        }

        _devices.save_camera(c);

        json j;
        j["camera_id"] = c.id;
        j["status"] = "discovered";

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        return response;
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to add RTSP camera."));
}

// A thrown r_http exception reaches the client as a bare status code; the
// storage endpoints answer their user errors with {"error": message} instead,
// which the web UI shows.
static r_server_response _json_reply(const json& j, status_code code = response_ok)
{
    r_server_response response;
    if(code != response_ok)
        response.set_status_code(code);
    response.set_content_type("text/json");
    response.set_body(j.dump());
    return response;
}

static r_server_response _json_error(status_code code, const string& message)
{
    return _json_reply(json{{"error", message}}, code);
}

// The camera's recording bitrate, 0 when it isn't receiving video.
static int64_t _camera_byte_rate(r_stream_keeper& stream_keeper, const string& camera_id)
{
    for(auto& st : stream_keeper.fetch_stream_status())
        if(st.camera.id == camera_id)
            return st.bytes_per_second;
    return 0;
}

// Deleting recordings asks for the web password again, in the request's "password" (r_erase_check.h). Null when the
// request may go ahead, else the refusal to send.
r_nullable<r_server_response> r_ws::_refuse_erase(r_utils::r_socket_base& conn, const r_http::r_server_request& request, const r_nullable<string>& typed)
{
    auto address = _peer_ip(conn);
    auto verdict = check_erase(_auth, _request_token(request), address, typed, _load_system_password(), appliance());
    r_nullable<r_server_response> refusal;
    if(verdict == erase_check::allowed)
        return refusal;
    if(verdict == erase_check::password_wrong)
        R_LOG_WARNING("r_ws: wrong password with a request to delete recordings, from %s", address.empty() ? "?" : address.c_str());
    refusal.set_value(_json_error((status_code)erase_check_status(verdict), erase_check_message(verdict)));
    return refusal;
}

bool r_ws::_start_storage_op(const string& kind, const r_camera& camera, function<void(r_storage_op&)> work)
{
    lock_guard<mutex> g(_storage_mutex);
    if(_storage_op.running)
        return false;
    if(_storage_th.joinable())
        _storage_th.join();

    _storage_op.progress = 0.f;
    _storage_op.done = false;
    _storage_op.error = false;
    _storage_op.cancel_requested = false;
    _storage_op.set_status("");
    _storage_op.running = true;
    _storage_op_camera_id = camera.id;
    _storage_op_kind = kind;

    _storage_th = thread([this, work](){ work(_storage_op); });
    return true;
}

r_http::r_server_response r_ws::_get_storage_info(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    try
    {
        auto args = request.get_uri().get_get_args();
        if(args.find("camera_id") == args.end())
            return _json_error(response_bad_request, "Missing camera_id.");

        auto maybe_camera = _devices.get_camera_by_id(args["camera_id"]);
        if(maybe_camera.is_null())
            return _json_error(response_not_found, "Unknown camera.");
        auto camera = maybe_camera.value();

        int64_t bps = _camera_byte_rate(_stream_keeper, camera.id);
        int64_t nb = camera.n_record_file_blocks.is_null() ? 0 : camera.n_record_file_blocks.value();
        int64_t bs = camera.record_file_block_size.is_null() ? 0 : camera.record_file_block_size.value();

        // What the camera takes of the disk: its recording file and its picture files (its thumbnail strip and its event
        // pictures), one size (as the dialogs show).
        const string record_path = camera.record_file_path.is_null() ? string() : storage_path(_top_dir, camera.record_file_path.value());
        const int64_t strip_bytes = record_path.empty() ? 0 : (int64_t)r_storage::camera_pictures_bytes_on_disk(record_path);

        json j;
        j["camera_id"] = camera.id;
        j["record_file_path"] = record_path;
        j["byte_rate"] = bps;
        j["file_size"] = nb * bs + strip_bytes;
        j["file_size_text"] = human_readable_file_size((double)(nb * bs + strip_bytes));
        // The days the file holds at the current bitrate (as the desktop shows).
        j["retention_days"] = (bps > 0 && nb > 0 && bs > 0) ? ((double)(nb * bs) / (double)bps / 86400.0) : 0.0;

        // Another camera entry on the same files: what removing this camera, and what starting fresh or a new
        // retention, says about it ("" when there is none).
        const auto shared = files_shared_with(_top_dir, _devices.get_all_cameras(), camera);
        j["files_kept_note"] = files_kept_note(shared);
        j["files_deleted_note"] = files_deleted_note(shared);

        // Who else can open the recordings where they are, when that isn't nobody ("" otherwise).
        j["folder_note"] = _stream_keeper.recording_folder_note(camera);

        // With days: the file size Change retention would make, for the dialog.
        if(args.find("days") != args.end())
        {
            double days = request_number(args["days"], "days", r_string_utils::s_to_double);
            if(bps > 0 && days > 0.0)
            {
                auto sz = required_file_size_for_retention_hours((int64_t)(days * 24.0), bps);
                // With the picture files that are made again for the same days.
                const bool motion = !camera.do_motion_detection.is_null() && camera.do_motion_detection.value();
                const int64_t new_size = sz.first * sz.second + (int64_t)r_storage::camera_pictures_bytes_for_days(days, motion);
                j["new_file_size"] = new_size;
                j["new_file_size_text"] = human_readable_file_size((double)new_size);
            }
        }

        return _json_reply(j);
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to get storage info."));
}

r_http::r_server_response r_ws::_get_storage_summary(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    try
    {
        vector<r_storage_camera> cams;
        for(auto& camera : _devices.get_all_cameras())
        {
            if(camera.record_file_path.is_null())
                continue;
            int64_t nb = camera.n_record_file_blocks.is_null() ? 0 : camera.n_record_file_blocks.value();
            int64_t bs = camera.record_file_block_size.is_null() ? 0 : camera.record_file_block_size.value();
            auto path = storage_path(_top_dir, camera.record_file_path.value());
            cams.push_back({std::filesystem::u8path(path).parent_path().u8string(), nb * bs, _camera_byte_rate(_stream_keeper, camera.id),
                            (int64_t)r_storage::camera_pictures_bytes_on_disk(path)});
        }
        auto summary = summarize_storage(cams);

        // The drive the files are on, or the default video folder without cameras. A drive that can't be read gives
        // nulls: the rest of the summary still stands.
        auto dir = summary.main_dir.empty() ? _top_dir + PATH_SLASH + "video" : summary.main_dir;
        json j;
        j["path"] = dir;
        j["total_bytes"] = nullptr;
        j["free_bytes"] = nullptr;
        try
        {
            uint64_t size = 0, free = 0;
            r_utils::r_fs::get_fs_usage(dir, size, free);
            j["total_bytes"] = size;
            j["free_bytes"] = free;
        }
        catch(const std::exception&)
        {
        }
        j["recordings_bytes"] = summary.recordings_bytes;
        j["cameras"] = summary.cameras;
        j["retention_days_min"] = summary.retention_days_min;
        j["retention_days_max"] = summary.retention_days_max;
        return _json_reply(j);
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to get the storage summary."));
}

r_http::r_server_response r_ws::_post_storage_move(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    _require_auth(request);
    if(!from_a_person(_auth, _request_token(request)))
        return _json_error(response_forbidden, "Only a signed-in person moves a camera's recordings.");

    try
    {
        auto req = request_json(request.get_body_as_string());

        auto maybe_camera = _devices.get_camera_by_id(req.value("camera_id", string()));
        if(maybe_camera.is_null())
            return _json_error(response_not_found, "Unknown camera.");
        auto camera = maybe_camera.value();
        if(camera.record_file_path.is_null())
            return _json_error(response_bad_request, "This camera has no recording file.");

        auto new_dir = r_string_utils::strip(req.value("new_dir", string()));
        bool start_fresh = req.value("start_fresh", false);
        bool delete_confirmed = req.value("delete_confirmed", false);

        // A folder on the machine Revere runs on, which the web UI can't browse, and that Revere can write in (one
        // answer for every folder it can't use, so the answer doesn't say which exist).
        auto folder_problem = storage_folder_problem(new_dir, how_revere_sees_homes());
        if(!folder_problem.empty())
            return _json_error(response_bad_request, folder_problem);
        std::error_code ec;
        if(start_fresh && !delete_confirmed)
            return _json_error(response_bad_request, "Starting fresh deletes this camera's recordings; confirm that first.");

        auto current_dir = std::filesystem::path(storage_path(_top_dir, camera.record_file_path.value())).parent_path();
        if(!start_fresh && std::filesystem::equivalent(current_dir, new_dir, ec))
            return _json_error(response_bad_request, "The recording files are already in that folder.");
        const auto shared = files_shared_with(_top_dir, _devices.get_all_cameras(), camera);
        if(!shared.live.is_null())
            return _json_error(response_conflict, files_deleted_note(shared));
        // Last, so the password is asked for (and a wrong one counted) only for a request that would go ahead.
        if(start_fresh)
        {
            auto refused = _refuse_erase(conn, request, _typed_password(req));
            if(!refused.is_null())
                return refused.value();
        }

        auto top_dir = _top_dir;
        auto& stream_keeper = _stream_keeper;
        auto& devices = _devices;
        bool started = _start_storage_op(start_fresh ? "reset" : "move", camera, [top_dir, &stream_keeper, &devices, camera, new_dir, start_fresh](r_storage_op& op){
            if(start_fresh)
                storage_reset(top_dir, stream_keeper, devices, camera, new_dir, op);
            else
                storage_move(top_dir, stream_keeper, devices, camera, new_dir, op);
        });
        if(!started)
            return _json_error(response_bad_request, "Another storage operation is still running.");

        return _json_reply(json{{"status", "started"}});
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to start moving storage."));
}

r_http::r_server_response r_ws::_post_storage_change_retention(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    _require_auth(request);
    const bool agent = _from_the_agent(conn, request, "/storage_change_retention");
    if(!agent && !from_a_person(_auth, _request_token(request)))
        return _json_error(response_forbidden, "Only a signed-in person resizes a camera's recordings.");

    try
    {
        auto req = request_json(request.get_body_as_string());

        auto maybe_camera = _devices.get_camera_by_id(req.value("camera_id", string()));
        if(maybe_camera.is_null())
            return _json_error(response_not_found, "Unknown camera.");
        auto camera = maybe_camera.value();
        if(camera.record_file_path.is_null())
            return _json_error(response_bad_request, "This camera has no recording file.");

        double days = req.value("days", 0.0);
        if(!req.value("delete_confirmed", false))
            return _json_error(response_bad_request, "Resizing deletes this camera's recordings; confirm that first.");
        if(!(days > 0.0))
            return _json_error(response_bad_request, "Enter a number of days greater than 0.");

        int64_t bps = _camera_byte_rate(_stream_keeper, camera.id);
        if(bps <= 0)
            return _json_error(response_bad_request, "This camera isn't receiving video, so there's no bitrate to size the file from.");

        const auto shared = files_shared_with(_top_dir, _devices.get_all_cameras(), camera);
        if(!shared.live.is_null())
            return _json_error(response_conflict, files_deleted_note(shared));

        auto sz = required_file_size_for_retention_hours((int64_t)(days * 24.0), bps);

        if(!agent)
        {
            auto refused = _refuse_erase(conn, request, _typed_password(req));
            if(!refused.is_null())
                return refused.value();
        }

        auto top_dir = _top_dir;
        auto& stream_keeper = _stream_keeper;
        auto& devices = _devices;
        bool started = _start_storage_op("retention", camera, [top_dir, &stream_keeper, &devices, camera, sz, days](r_storage_op& op){
            storage_change_retention(top_dir, stream_keeper, devices, camera, sz.first, sz.second, days, op);
        });
        if(!started)
            return _json_error(response_bad_request, "Another storage operation is still running.");

        return _json_reply(json{{"status", "started"}});
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to start changing retention."));
}

r_http::r_server_response r_ws::_get_storage_op(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    // running until the operation ends; then error, or done (a move cancelled
    // part way is done, with the status saying so).
    json j;
    {
        lock_guard<mutex> g(_storage_mutex);
        j["kind"] = _storage_op_kind;
        j["camera_id"] = _storage_op_camera_id;
    }
    j["running"] = _storage_op.running.load();
    // For the camera's recording to finish: a cancel still ends it, whatever it is.
    j["waiting"] = _storage_op.waiting.load();
    j["done"] = _storage_op.done.load();
    j["error"] = _storage_op.error.load();
    j["progress"] = _storage_op.progress.load();
    j["status"] = _storage_op.get_status();
    return _json_reply(j);
}

// A plugin status colour as one of the status tones the UIs draw ("ok",
// "warning", "error", "neutral"), as the desktop's plugin_status_color does: a
// name, "#rrggbb" or [r, g, b]; a colour by hue, and anything grey, dark or
// outside green/amber/red is neutral.
static string _plugin_status_tone(const json& c)
{
    double r = 0, g = 0, b = 0;
    if(c.is_string())
    {
        auto n = r_string_utils::to_lower(c.get<string>());
        if(n == "green" || n == "ok" || n == "success") return "ok";
        if(n == "yellow" || n == "amber" || n == "orange" || n == "warn" || n == "warning") return "warning";
        if(n == "red" || n == "error" || n == "danger") return "error";
        if(n.size() != 7 || n[0] != '#' || !all_of(n.begin() + 1, n.end(), [](unsigned char ch) { return isxdigit(ch); }))
            return "neutral";
        auto v = stoul(n.substr(1), nullptr, 16);
        r = ((v >> 16) & 0xff) / 255.0; g = ((v >> 8) & 0xff) / 255.0; b = (v & 0xff) / 255.0;
    }
    else if(c.is_array() && c.size() >= 3 && c[0].is_number() && c[1].is_number() && c[2].is_number())
    {
        auto ch = [&](size_t i) { return clamp(c[i].get<int>(), 0, 255) / 255.0; };
        r = ch(0); g = ch(1); b = ch(2);
    }
    else
        return "neutral";

    double mx = max({r, g, b}), mn = min({r, g, b}), d = mx - mn;
    double sat = mx > 0 ? d / mx : 0, val = mx;
    if(sat < 0.25 || val < 0.2)
        return "neutral";
    double deg = (mx == r) ? 60.0 * fmod((g - b) / d, 6.0) : (mx == g) ? 60.0 * ((b - r) / d + 2.0) : 60.0 * ((r - g) / d + 4.0);
    if(deg < 0) deg += 360.0;
    if(deg >= 75.0 && deg < 170.0) return "ok";
    if(deg >= 20.0 && deg < 75.0) return "warning";
    if(deg < 20.0 || deg >= 330.0) return "error";
    return "neutral";
}

// A QR code as SVG, with the 4-module quiet zone; empty if the text doesn't fit.
static string _qr_svg(const string& text)
{
    auto qr = r_qr_code::encode(text);
    if(qr.size == 0)
        return string();
    const int quiet = 4, span = qr.size + quiet * 2;
    string path;
    for(int y = 0; y < qr.size; ++y)
        for(int x = 0; x < qr.size; ++x)
            if(qr.dark(x, y))
                path += r_string_utils::format("M%d %dh1v1h-1z", x + quiet, y + quiet);
    return r_string_utils::format("<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %d %d\" shape-rendering=\"crispEdges\">"
                                  "<rect width=\"%d\" height=\"%d\" fill=\"#fff\"/><path d=\"%s\" fill=\"#000\"/></svg>",
                                  span, span, span, span, path.c_str());
}

// A qr line carries its code drawn as "qr_svg"; so does one in a list row's detail, however deep the lists go.
static void _add_qr_svg(json& line)
{
    if(!line.is_object())
        return;
    if(line.contains("qr") && line["qr"].is_string())
        line["qr_svg"] = _qr_svg(line["qr"].get<string>());
    if(!line.contains("list") || !line["list"].is_object() || !line["list"].contains("rows") || !line["list"]["rows"].is_array())
        return;
    for(auto& row : line["list"]["rows"])
        if(row.is_object() && row.contains("detail") && row["detail"].is_array())
            for(auto& d : row["detail"])
                _add_qr_svg(d);
}

// The system plugins, as the desktop's Plugins section shows them:
//   {"plugins": [{"name", "display_name", "version", "enabled",
//                 "status": {"label", "tone"} or null, "lines": [...]}]}
// lines are the plugin's status message lines as it gives them (text, with url
// or copy; tiles; qr), a qr line also carrying its code drawn as "qr_svg".
// Authenticated, unlike /version: a plugin's lines can hold a pairing code.
r_http::r_server_response r_ws::_get_system_plugins(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    try
    {
        json plugins = json::array();
        for(const auto& name : _stream_keeper.get_loaded_system_plugins())
        {
            json p;
            p["name"] = name;
            p["display_name"] = "";
            p["version"] = _stream_keeper.get_system_plugin_version(name);
            p["enabled"] = _stream_keeper.is_system_plugin_enabled(name);
            // Whether it declares settings (GET /system_plugin_setup has them): the page offers its Settings.
            p["has_setup"] = !_stream_keeper.get_system_plugin_setup(name).empty();
            p["status"] = nullptr;
            p["lines"] = json::array();

            // A plugin's JSON that doesn't parse is left out, as on the desktop.
            auto status = _stream_keeper.get_system_plugin_status(name);
            if(!status.empty())
            {
                auto sj = json::parse(status, nullptr, false);
                if(sj.is_object())
                {
                    if(sj.contains("name") && sj["name"].is_string())
                        p["display_name"] = sj["name"];
                    p["status"] = {{"label", sj.value("label", string("Unknown"))},
                                   {"tone", sj.contains("color") ? _plugin_status_tone(sj["color"]) : string("neutral")}};
                }
            }

            auto message = _stream_keeper.get_system_plugin_status_message(name);
            if(!message.empty())
            {
                auto mj = json::parse(message, nullptr, false);
                if(mj.is_object() && mj.contains("lines") && mj["lines"].is_array())
                {
                    for(auto line : mj["lines"])
                    {
                        if(!line.is_object())
                            continue;
                        _add_qr_svg(line);
                        p["lines"].push_back(line);
                    }
                }
            }

            plugins.push_back(p);
        }
        return _json_reply(json{{"plugins", plugins}});
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to get system plugins."));
}

r_http::r_server_response r_ws::_post_system_plugin_enabled(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    if(!from_a_person(_auth, _request_token(request)))
        return _json_error(response_forbidden, "Only a signed-in person turns a plugin on or off.");

    try
    {
        auto req = json::parse(request.get_body_as_string(), nullptr, false);
        if(!req.is_object() || !req.contains("name") || !req["name"].is_string() || !req.contains("enabled") || !req["enabled"].is_boolean())
            return _json_error(response_bad_request, "Expected {\"name\": ..., \"enabled\": true|false}.");

        auto name = req["name"].get<string>();
        auto loaded = _stream_keeper.get_loaded_system_plugins();
        if(find(loaded.begin(), loaded.end(), name) == loaded.end())
            return _json_error(response_not_found, "No plugin named " + name + ".");

        _stream_keeper.set_system_plugin_enabled(name, req["enabled"].get<bool>());
        return _json_reply(json{{"name", name}, {"enabled", _stream_keeper.is_system_plugin_enabled(name)}});
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to set the plugin's enabled state."));
}

// A plugin's setup and state, for its settings screen (r_plugin_setup_request.h).
r_http::r_server_response r_ws::_get_system_plugin_setup(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        plugin_setup_host host;
        host.setup = [&](const string& name) { return _stream_keeper.get_system_plugin_setup(name); };
        return get_system_plugin_setup(request, _auth, host);
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to read the plugin's setup."));
}

// A change to a plugin's setup from this recorder's web UI: one of its own screens (r_plugin_setup_request.h).
r_http::r_server_response r_ws::_post_system_plugin_setup(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        plugin_setup_host host;
        host.change = [&](const string& name, const string& change) { return _stream_keeper.change_system_plugin_setup(name, change); };
        return post_system_plugin_setup(request, _auth, host);
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to change the plugin's setup."));
}

// A plugin's action, as pressing its button or radio row in the desktop's panel does (r_plugin_action_request.h).
r_http::r_server_response r_ws::_post_system_plugin_action(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    try
    {
        plugin_action_host host;
        host.loaded = [&] { return _stream_keeper.get_loaded_system_plugins(); };
        host.status_message = [&](const string& name) { return _stream_keeper.get_system_plugin_status_message(name); };
        // Not run here: system_plugin_action is called on the UI thread only, which picks this up.
        host.run = [&](const string& name, const string& action) { return _stream_keeper.queue_system_plugin_action(name, action); };
        return post_system_plugin_action(request, _auth, host);
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to run the plugin's action."));
}

// {"state": "not_installed"|"installing"|"installed"|"needs_update"|"failed_check",
//  "detail", "can_install", "terms_accepted", "terms_url", "terms_version",
//  "error_kind" ("" or plugin_install_name(), or "load_failed"), "error_detail",
//  "dev_warning": a dev build's warning that the plugin is from a release, for testing,
//  "download_url": the release page, for builds that can't install it themselves,
//  "update_check": "not_checked"|"checking"|"available"|"unavailable", for a plugin
//  that needs updating: "available" means the UI asks the user, and POST updates it,
//  "update_version": the release the update comes from, "update_detail": why there's none,
//  "auto_updating": revere may still update it by itself, or is doing so now: the UI doesn't ask yet}
// The Plugins page, as both UIs read it. A plugin entry's own settings and status are not here: they stay in
// /system_plugins and the plugin's own actions.
static json _plugin_store_json(r_stream_keeper& keeper)
{
    auto s = keeper.plugin_store().status();
    json entries = json::array();
    for(const auto& e : s.entries)
    {
        auto stem = filesystem::u8path(e.entry.file).stem().u8string();
        string name(stem.begin(), stem.end());
        json j = {
            {"id", e.entry.id},
            {"type", e.entry.type == r_catalog_entry_type::link ? "link" : "plugin"},
            {"name", e.entry.name},
            {"description", e.entry.description},
            {"source", e.entry.source == r_catalog_source::closed ? "closed" : "open"},
            {"beta", e.entry.beta},
            {"terms_url", e.entry.terms_url},
            {"terms_version", e.entry.terms_version},
            {"needs_terms", e.needs_terms},
            {"url", e.entry.url},
            {"plugin_name", name},
            {"state", e.entry.type == r_catalog_entry_type::link ? "link" : plugin_state_name(e.state)},
            {"state_detail", e.state_detail},
            {"installed_version", e.installed_version},
            {"installing", e.installing},
            {"error_kind", e.error_kind},
            {"error_text", e.error_kind.empty() ? string() : store_error_text(e.error_kind)},
            {"error_detail", e.error_detail},
            {"can_install", e.can_install},
            {"can_update", e.can_update},
            {"can_remove", e.can_remove},
            {"can_undo", e.can_undo},
            {"update_blocked", e.update_blocked},
            {"removes_settings", !e.entry.data.empty()}
        };
        entries.push_back(j);
    }
    auto not_running = keeper.plugin_store().not_running();
    return json{
        {"load", store_load_name(s.load)},
        {"unavailable_kind", s.unavailable_kind},
        {"unavailable_text", s.load == r_store_load::unavailable ? store_unavailable_text(s.unavailable_kind) : string()},
        {"unavailable_detail", s.unavailable_detail},
        {"release_version", s.release_version},
        {"dev_warning", s.dev_warning},
        {"can_install_build", s.can_install_build},
        {"restart_needed", s.restart_needed},
        {"can_restart", keeper.can_restart()},
        {"auto_updated", s.auto_updated},
        {"not_running", not_running},
        {"entries", entries}
    };
}


r_http::r_server_response r_ws::_get_plugin_store(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    return _json_reply(_plugin_store_json(_stream_keeper));
}

r_http::r_server_response r_ws::_post_plugin_store_open(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    // The page was opened (or Try again): the only thing that fetches the catalog.
    _stream_keeper.plugin_store().open();
    return _json_reply(_plugin_store_json(_stream_keeper), response_accepted);
}

// {"id": "...", "accept_terms_version": 2} for an install; {"id": "..."} for the rest.
static bool _store_request(const r_http::r_server_request& request, string& id, uint32_t& terms)
{
    auto body = request.get_body_as_string();
    auto req = body.empty() ? json::object() : json::parse(body, nullptr, false);
    if(!req.is_object() || !req.contains("id") || !req["id"].is_string())
        return false;
    if(req.contains("accept_terms_version") && !req["accept_terms_version"].is_number_unsigned())
        return false;
    id = req["id"].get<string>();
    terms = req.contains("accept_terms_version") ? (uint32_t)req["accept_terms_version"].get<uint64_t>() : 0;
    return true;
}

r_http::r_server_response r_ws::_post_plugin_store_install(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    if(!from_a_person(_auth, _request_token(request)))
        return _json_error(response_forbidden, "Only a signed-in person installs plugins.");
    string id, why;
    uint32_t terms = 0;
    if(!_store_request(request, id, terms))
        return _json_error(response_bad_request, "Expected {\"id\": \"...\", \"accept_terms_version\": 2}.");
    auto status = _stream_keeper.plugin_store().status();
    bool known = false;
    for(const auto& e : status.entries)
        known = known || e.entry.id == id;
    if(!known)
        return _json_error(response_not_found, "No plugin '" + id + "' is offered.");
    if(!_stream_keeper.plugin_store().install(id, terms, why))
        return _json_error(response_bad_request, why);
    return _json_reply(_plugin_store_json(_stream_keeper), response_accepted);
}

r_http::r_server_response r_ws::_post_plugin_store_remove(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    if(!from_a_person(_auth, _request_token(request)))
        return _json_error(response_forbidden, "Only a signed-in person removes plugins.");
    string id, why;
    uint32_t terms = 0;
    if(!_store_request(request, id, terms))
        return _json_error(response_bad_request, "Expected {\"id\": \"...\"}.");
    auto status = _stream_keeper.plugin_store().status();
    bool known = false;
    for(const auto& e : status.entries)
        known = known || e.entry.id == id;
    if(!known)
        return _json_error(response_not_found, "No plugin '" + id + "' is offered.");
    if(!_stream_keeper.plugin_store().remove(id, why))
        return _json_error(response_bad_request, why);
    return _json_reply(_plugin_store_json(_stream_keeper));
}

r_http::r_server_response r_ws::_post_plugin_store_undo(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    if(!from_a_person(_auth, _request_token(request)))
        return _json_error(response_forbidden, "Only a signed-in person changes plugins.");
    string id, why;
    uint32_t terms = 0;
    if(!_store_request(request, id, terms))
        return _json_error(response_bad_request, "Expected {\"id\": \"...\"}.");
    auto status = _stream_keeper.plugin_store().status();
    bool known = false;
    for(const auto& e : status.entries)
        known = known || e.entry.id == id;
    if(!known)
        return _json_error(response_not_found, "No plugin '" + id + "' is offered.");
    if(!_stream_keeper.plugin_store().undo_remove(id, why))
        return _json_error(response_bad_request, why);
    return _json_reply(_plugin_store_json(_stream_keeper));
}

// "Restart now" on a pending removal: asks the program's main loop to restart revere (the desktop app, as for an
// uninstall; headless under systemd, which starts it again).
r_http::r_server_response r_ws::_post_plugin_store_restart(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    if(!from_a_person(_auth, _request_token(request)))
        return _json_error(response_forbidden, "Only a signed-in person restarts Revere.");
    if(!_stream_keeper.can_restart())
        return _json_error(response_bad_request, "This Revere can't restart itself: restart it from its service.");
    if(!_stream_keeper.plugin_store().status().restart_needed)
        return _json_error(response_bad_request, "Nothing is waiting for a restart.");
    R_LOG_INFO("Plugins: a restart was asked for from the web UI");
    _stream_keeper.request_restart();
    return _json_reply(json{{"restarting", true}}, response_accepted);
}

static json _cloud_install_json(const r_cloud_install_status& s)
{
    auto version = revere_version();
    return json{
        {"state", cloud_state_name(s.state)},
        {"detail", s.detail},
        {"can_install", s.can_install},
        {"terms_accepted", s.terms_accepted},
        {"terms_url", REVERE_CLOUD_TERMS_URL},
        {"terms_version", REVERE_CLOUD_TERMS_VERSION},
        {"error_kind", s.error_kind},
        {"error_detail", s.error_detail},
        {"dev_warning", s.dev_warning},
        {"update_check", cloud_update_check_name(s.update_check)},
        {"update_version", s.update_version},
        {"update_detail", s.update_detail},
        {"auto_updating", s.auto_updating},
        {"download_url", is_release_version(version) ? "https://github.com/dicroce/revere/releases/tag/v" + version
                                                     : string("https://github.com/dicroce/revere/releases/latest")}
    };
}

r_http::r_server_response r_ws::_get_revere_cloud_install(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    return _json_reply(_cloud_install_json(_stream_keeper.get_cloud_install_status()));
}

// {"accept_terms_version": "2026-11-07"} (may be left out once that version was
// accepted): starts the install. 202 with the state; 400 if it can't start.
r_http::r_server_response r_ws::_post_revere_cloud_install(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    if(!from_a_person(_auth, _request_token(request)))
        return _json_error(response_forbidden, "Only a signed-in person installs Revere Cloud.");

    auto body = request.get_body_as_string();
    auto req = body.empty() ? json::object() : json::parse(body, nullptr, false);
    if(!req.is_object() || (req.contains("accept_terms_version") && !req["accept_terms_version"].is_string()))
        return _json_error(response_bad_request, "Expected {\"accept_terms_version\": \"...\"}.");

    string why;
    if(!_stream_keeper.start_cloud_install(req.value("accept_terms_version", string()), why))
        return _json_error(response_bad_request, why);

    return _json_reply(_cloud_install_json(_stream_keeper.get_cloud_install_status()), response_accepted);
}

static json _keep_awake_json(const r_keep_awake_status& s)
{
    json events = json::array();
    for(const auto& e : s.events)
        events.push_back({{"what", e.what}, {"start_ms", e.start_ms}, {"end_ms", e.end_ms}});
    return json{
        {"enabled", s.settings.enabled},
        {"on_battery", s.settings.on_battery},
        {"power", power_source_name(s.power)},
        {"wanted", s.wanted},
        {"held", s.held},
        {"problem", s.problem},
        {"unavailable", s.unavailable},
        {"events", events}
    };
}

static json _camera_move_policy_reply(bool follow_unverified_moves)
{
    auto j = json::parse(r_disco::camera_move_policy_json(follow_unverified_moves));
    j["pause_on_address_change"] = !follow_unverified_moves;   // the older name, for a client that still reads it
    return j;
}

// Whether this computer follows, with no pause, a camera's move to an address that can't be checked (no MAC on file,
// none readable there), rather than holding it until a person confirms (r_disco::load_camera_move_policy):
// {"follow_unverified_moves": bool}, off by default. A move to a different MAC is held whatever it says. Set by the
// cloud plugin from the organization's setting, and kept in config/camera_moves.json for when the cloud is out of reach.
// The older {"pause_on_address_change": bool} is still answered, as the opposite of this (true unless the above is on),
// and ignored when posted: it was off by default, and must not turn following on.
r_http::r_server_response r_ws::_get_camera_move_policy(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    return _json_reply(_camera_move_policy_reply(_agent.follow_unverified_moves()));
}

// Whether each camera's audio is recorded (r_audio_policy.h): {"default_audio": bool, "cameras": {"<id>": bool}}. Set
// by the cloud plugin from the organization's, the site's and each camera's settings, as a whole each time, and kept
// in config/audio.json for when the cloud is out of reach. A camera whose audio turns off or on starts its stream
// again, so its next segment follows. Anyone signed in may read it. Once the cloud plugin (the local token) has set
// it, the computer is cloud-managed and a person signed in can't change it (audio_policy_set_allowed): an
// organization may turn audio off for legal reasons. The plugin also reads it back and sets it again if it ever
// differs from the cloud's. With no cloud, a person signed in sets it.
r_http::r_server_response r_ws::_get_audio_policy(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    return _json_reply(json::parse(audio_policy_json(_stream_keeper.audio_policy())));
}

// How many of each event's best frames are kept at full size (r_best_frames.h): {"per_event": N}, 0 for none. With
// camera_id, start_time and end_time (an event's span) also the frames kept of that camera then, oldest first:
// "frames": [{"ts_ms": N, "classes": "person,car", "event_start_ms": N}]. A picture of one is /jpg at its time.
r_http::r_server_response r_ws::_get_best_frames(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    json reply = {{"per_event", _stream_keeper.best_frames()}, {"max", r_stream_keeper::BEST_FRAMES_MAX}};
    auto args = request.get_uri().get_get_args();
    if(args.find("camera_id") == args.end())
        return _json_reply(reply);
    if(args.find("start_time") == args.end() || args.find("end_time") == args.end())
        return _json_error(response_bad_request, "A camera's best frames are asked for with start_time and end_time.");
    try
    {
        auto frames = json::array();
        for(const auto& f : query_get_best_frames(_top_dir, _devices, args["camera_id"], request_time(args["start_time"], "start_time"), request_time(args["end_time"], "end_time")))
            frames.push_back(json({{"ts_ms", f.ts_ms}, {"classes", f.classes}, {"event_start_ms", f.event_start_ms}}));
        reply["frames"] = std::move(frames);
        return _json_reply(reply);
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to read the camera's best frames."));
}

// Sets it: {"per_event": N}, 0 to r_stream_keeper::BEST_FRAMES_MAX. Only the local token (a system plugin that has the
// events described by a model, and reads the frames with /jpg afterwards); anyone else gets 403. It is not remembered
// over a restart: whoever wants them kept says so again.
r_http::r_server_response r_ws::_post_best_frames(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    auto token = _request_token(request);
    size_t per_event = 0;
    switch(best_frames_post(!token.is_null() && _auth.is_local_token(token.value()), request.get_body_as_string(), r_stream_keeper::BEST_FRAMES_MAX, per_event))
    {
    case 403:
        return _json_error(response_forbidden, "Only a system plugin sets how many best frames are kept.");
    case 400:
        return _json_error(response_bad_request, "Expected {\"per_event\": 0 to " + std::to_string(r_stream_keeper::BEST_FRAMES_MAX) + "}.");
    default:
        break;
    }
    _stream_keeper.set_best_frames(per_event);
    return _json_reply(json({{"per_event", _stream_keeper.best_frames()}, {"max", r_stream_keeper::BEST_FRAMES_MAX}}));
}

r_http::r_server_response r_ws::_post_audio_policy(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    auto token = _request_token(request);
    bool local = !token.is_null() && _auth.is_local_token(token.value());
    if(!audio_policy_set_allowed(_stream_keeper.audio_policy(), local))
    {
        R_LOG_WARNING("Audio: refused a change to the audio policy from a signed-in session; Revere Cloud manages it");
        return _json_error(response_forbidden, "Audio is set by Revere Cloud, in the organization's settings.");
    }
    auto policy = parse_audio_policy(request.get_body_as_string());
    if(policy.is_null())
        return _json_error(response_bad_request, "Expected {\"default_audio\": true|false, \"cameras\": {\"<camera id>\": true|false}}.");
    auto kept = audio_policy_as_set(policy.value(), local);
    _stream_keeper.set_audio_policy(kept);
    return _json_reply(json::parse(audio_policy_json(kept)));
}

// The cloud plugin, signing out or unpaired, lets go of the audio policy: the same values, which a person signed in
// may change again. Only the local token; anyone else gets 403.
r_http::r_server_response r_ws::_post_audio_policy_release(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    auto token = _request_token(request);
    if(token.is_null() || !_auth.is_local_token(token.value()))
        return _json_error(response_forbidden, "Only Revere Cloud can release its audio policy.");
    if(_stream_keeper.audio_policy().cloud_managed)
        R_LOG_INFO("Audio: Revere Cloud released the audio policy; this computer manages it again");
    _stream_keeper.release_audio_policy();
    return _json_reply(json::parse(audio_policy_json(_stream_keeper.audio_policy())));
}

// {"replies_blocked": bool, "warning": "..."}: whether discovery's replies look blocked (r_discovery_health), and what
// to tell the user. The web UI shows the warning over its discovered list.
r_http::r_server_response r_ws::_get_discovery_status(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    auto warning = _agent.discovery_warning();
    json j;
    j["replies_blocked"] = !warning.empty();
    j["warning"] = warning;
    return _json_reply(j);
}

// Turns revere's pressure on or off (r_pressure.h): {"enabled": true|false}, answered with {"enabled": ...}. Kept in
// config/pressure.json. The desktop's Settings menu sets the same. A toggle in the app later would reach it through
// the cloud plugin calling this route, as the audio policy is set.
r_http::r_server_response r_ws::_post_system_load_enabled(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    auto req = json::parse(request.get_body_as_string(), nullptr, false);
    if(!req.is_object() || !req.contains("enabled") || !req["enabled"].is_boolean())
        return _json_error(response_bad_request, "Expected {\"enabled\": true|false}.");
    _stream_keeper.set_pressure_enabled(req["enabled"].get<bool>());
    return _json_reply(json{{"enabled", _stream_keeper.pressure_enabled()}});
}

r_http::r_server_response r_ws::_post_camera_move_policy(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);
    auto req = json::parse(request.get_body_as_string(), nullptr, false);
    if(req.is_object() && req.contains("follow_unverified_moves") && req["follow_unverified_moves"].is_boolean())
    {
        auto follow = req["follow_unverified_moves"].get<bool>();
        if(follow != _agent.follow_unverified_moves())
        {
            _agent.set_follow_unverified_moves(follow);
            r_disco::save_camera_move_policy(_top_dir, follow);
            R_LOG_INFO("Camera moves: %s", follow ? "a camera that moves to an address that can't be checked keeps recording there"
                                                  : "a camera that moves to an address that can't be checked is held until its move is confirmed");
        }
        return _json_reply(_camera_move_policy_reply(follow));
    }
    // The older setting: accepted, and no longer acted on.
    if(req.is_object() && req.contains("pause_on_address_change") && req["pause_on_address_change"].is_boolean())
        return _json_reply(_camera_move_policy_reply(_agent.follow_unverified_moves()));
    return _json_error(response_bad_request, "Expected {\"follow_unverified_moves\": true|false}.");
}

// {"enabled", "on_battery", "power": "ac"|"battery"|"unknown", "wanted",
// "held", "problem", "unavailable", "events": [{"what", "start_ms", "end_ms"}]
// newest first}.
r_http::r_server_response r_ws::_get_keep_awake(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    try
    {
        return _json_reply(_keep_awake_json(_stream_keeper.keep_awake().get_status()));
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to read the keep awake setting."));
}

// Either or both of {"enabled": bool, "on_battery": bool}; replies as GET.
r_http::r_server_response r_ws::_post_keep_awake(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    try
    {
        auto req = json::parse(request.get_body_as_string(), nullptr, false);
        auto is_bool = [&](const char* k) { return req.contains(k) && req[k].is_boolean(); };
        if(!req.is_object() || (!is_bool("enabled") && !is_bool("on_battery")) ||
           (req.contains("enabled") && !is_bool("enabled")) || (req.contains("on_battery") && !is_bool("on_battery")))
            return _json_error(response_bad_request, "Expected {\"enabled\": true|false, \"on_battery\": true|false}.");

        auto& ka = _stream_keeper.keep_awake();
        auto settings = ka.get_settings();
        if(is_bool("enabled"))
            settings.enabled = req["enabled"].get<bool>();
        if(is_bool("on_battery"))
            settings.on_battery = req["on_battery"].get<bool>();
        ka.set_settings(settings);
        return _json_reply(_keep_awake_json(ka.get_status()));
    }
    R_WS_PASS_CLIENT_ERRORS
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Failed to change the keep awake setting."));
}

r_http::r_server_response r_ws::_post_storage_op_cancel(r_utils::r_socket_base&, const r_http::r_server_request& request)
{
    _require_auth(request);

    // Only the wait for the camera's recording to finish and a move's copy between filesystems can stop part way. Any other
    // runs on, and who asked is told, rather than left to think that nothing was deleted.
    lock_guard<mutex> g(_storage_mutex);
    const bool running = _storage_op.running;
    // First asked, then looked at: an operation that stops waiting in between still sees it.
    if(running)
        _storage_op.cancel_requested = true;
    const bool can_stop = running && (_storage_op.waiting || _storage_op_kind == "move");
    return _json_reply(json{{"status", can_stop ? "ok" : "too late"}});
}

bool r_ws::_system_password_set() const
{
    return _password.password_set();
}

r_utils::r_nullable<std::string> r_ws::_load_system_password()
{
    return _password.load();
}

void r_ws::_store_system_password(const std::string& password)
{
    _password.store(password);
}

void r_ws::set_system_password(const std::string& password)
{
    if(password.empty())
        R_THROW(("The local web password must not be empty."));
    _store_system_password(password);
    // Existing web sessions must re-authenticate against the new password.
    _auth.revoke_all_sessions();
}

bool r_ws::system_password_set() const
{
    return _system_password_set();
}

void r_ws::clear_system_password()
{
    _password.clear();
    // Invalidate any outstanding web sessions.
    _auth.revoke_all_sessions();
}

void r_ws::_check_request_origin(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    switch(r_request_origin::check(request.get_method(), _is_tls(conn), request.get_header("host"), request.get_header("origin"), _own_names, _allowed_origins))
    {
        case r_request_origin::verdict::allow:
            return;
        case r_request_origin::verdict::unknown_host:
            R_STHROW(r_http_403_exception, ("This Revere isn't known by that host name. Open it as localhost, or list the name in REVERE_ALLOWED_HOSTS."));
        case r_request_origin::verdict::other_origin:
            R_STHROW(r_http_403_exception, ("Requests from another site's page are refused."));
    }
}

bool r_ws::_token_valid(const r_http::r_server_request& request)
{
    auto token = _request_token(request);
    return !token.is_null() && _auth.valid(token.value());
}

void r_ws::_require_auth(const r_http::r_server_request& request)
{
    if(!_token_valid(request))
        R_STHROW(r_http_401_exception, ("Unauthorized."));
}

r_http::r_server_response r_ws::_get_auth_status(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    return _password.get_auth_status(conn, request);
}

r_http::r_server_response r_ws::_post_login(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    auto address = _peer_ip(conn);
    try
    {
        auto req = json::parse(request.get_body_as_string());
        if(!req.contains("password") || !req["password"].is_string())
            R_STHROW(r_http_400_exception, ("Missing password."));

        // Refuse while this address is locked out, whatever it sends: bounds
        // guessing to a few attempts per cooldown.
        if(_auth.locked_out(address))
            R_STHROW(r_http_401_exception, ("Too many failed attempts; try again later."));

        auto stored = _load_system_password();
        if(stored.is_null())
            R_STHROW(r_http_401_exception, ("No local web password is set."));

        // An appliance's password (set by the Revere app) is accepted ignoring
        // case, hyphens and spaces; any other install's, exactly as set.
        if(!r_appliance::login_password_matches(appliance(), req["password"].get<string>(), stored.value()))
        {
            _auth.record_failure(address);
            R_LOG_WARNING("r_ws: failed login from %s", address.empty() ? "?" : address.c_str());
            R_STHROW(r_http_401_exception, ("Invalid password."));
        }

        _auth.record_success(address);
        auto token = _auth.issue_session();

        json j;
        j["token"] = token;

        r_server_response response;
        response.set_content_type("text/json");
        response.set_body(j.dump());
        // Browsers also get it as a cookie, which their <img>/<video> loads and
        // downloads send automatically (they can't set a bearer header).
        response.add_additional_header("Set-Cookie", r_ws_auth::session_cookie(token, _is_tls(conn)));
        return response;
    }
    catch(const r_http_400_exception&) { throw; }
    catch(const r_http_401_exception&) { throw; }
    catch(const json::exception&)
    {
        R_STHROW(r_http_400_exception, ("Malformed login request."));
    }
    catch(const std::exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
    }
    R_STHROW(r_http_500_exception, ("Login failed."));
}

r_http::r_server_response r_ws::_post_session(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    // Reached only with a valid token (the route requires one). Only a bearer
    // token is accepted here (POST never honours the cookie), and only a
    // session token is turned into a cookie: the local token stays out of
    // browsers.
    auto token = _request_token(request);
    if(token.is_null() || r_ws_auth::constant_time_equal(token.value(), _auth.local_token()))
        R_STHROW(r_http_400_exception, ("A session token is required."));

    r_server_response response(response_no_content);
    response.add_additional_header("Set-Cookie", r_ws_auth::session_cookie(token.value(), _is_tls(conn)));
    return response;
}

r_http::r_server_response r_ws::_get_rtsp_credentials(r_utils::r_socket_base&, const r_http::r_server_request&)
{
    json j;
    j["username"] = r_rtsp_auth::RTSP_USER;
    j["password"] = _stream_keeper.rtsp_password();
    j["port"] = 8554;

    r_server_response response;
    response.set_content_type("text/json");
    response.set_body(j.dump());
    response.add_additional_header("Cache-Control", "no-store");
    return response;
}

r_http::r_server_response r_ws::_post_logout(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    // Open route: logging out with an expired or missing token still clears
    // the cookie. The cookie is read here even though this is a POST: ending a
    // session is harmless to forge.
    auto token = r_ws_auth::extract_token(request.get_header("authorization"), request.get_header("cookie"), true);
    if(!token.is_null())
        _auth.revoke(token.value());

    r_server_response response(response_no_content);
    response.add_additional_header("Set-Cookie", r_ws_auth::clear_session_cookie(_is_tls(conn)));
    return response;
}

r_http::r_server_response r_ws::_post_set_password(r_utils::r_socket_base& conn, const r_http::r_server_request& request)
{
    return _password.post_set_password(conn, request);
}

r_server_response r_ws::_post_mcp(r_socket_base&, const r_server_request& request)
{
    json id = nullptr;
    try
    {
        auto req = json::parse(request.get_body_as_string());

        // Notifications have no id - acknowledge without a body
        if(!req.contains("id"))
        {
            r_server_response resp;
            resp.set_content_type("application/json");
            resp.set_body("{}");
            return resp;
        }

        id = req["id"];
        string method = req.value("method", "");

        if(method == "initialize")
        {
            return mcp_ok(id, {
                {"protocolVersion", "2024-11-05"},
                {"capabilities", {{"tools", json::object()}}},
                {"serverInfo", {{"name", "revere"}, {"version", revere_version()}}}
            });
        }

        if(method == "tools/list")
        {
            auto tools = json::array();

            tools.push_back({
                {"name", "list_cameras"},
                {"description", "Returns all configured cameras with their IDs, friendly names, IP addresses, and recording state. Always call this first in a session to discover available camera IDs before querying any other tools."},
                {"inputSchema", {
                    {"type", "object"},
                    {"properties", json::object()},
                    {"required", json::array()}
                }}
            });

            tools.push_back({
                {"name", "get_recording_segments"},
                {"description", "Returns contiguous recording segments for a camera in a time range. Gaps between segments indicate missing footage. Use this to verify that recording exists before querying frames or analytics for a specific time window."},
                {"inputSchema", {
                    {"type", "object"},
                    {"properties", {
                        {"camera_id", {{"type","string"},{"description","Camera ID from list_cameras"}}},
                        {"start_time", {{"type","string"},{"description","ISO-8601 start timestamp e.g. 2024-01-15T12:00:00Z"}}},
                        {"end_time",   {{"type","string"},{"description","ISO-8601 end timestamp"}}}
                    }},
                    {"required", json::array({"camera_id","start_time","end_time"})}
                }}
            });

            tools.push_back({
                {"name", "get_motion_events"},
                {"description", "Returns motion detection events (pixel-level) for a camera in a time range. "
                                "PREFERRED FIRST PASS: Use this as a cheap index before calling get_frame_image or get_analytics. "
                                "Query a large time window here to quickly find WHEN activity occurred, then zoom in with other tools. "
                                "For 'did X get left behind?' questions (e.g. package on porch, car parked): call this first, then call "
                                "get_frame_image at motion_end_time -- that frame shows the scene after the person/vehicle left, revealing anything deposited. "
                                "For cross-camera flow detection: query all cameras over the same window, sort events by start_time, "
                                "then use get_frame_image to visually confirm whether nearby events on different cameras show the same object moving through the scene."},
                {"inputSchema", {
                    {"type", "object"},
                    {"properties", {
                        {"camera_id",        {{"type","string"},  {"description","Camera ID from list_cameras"}}},
                        {"start_time",       {{"type","string"},  {"description","ISO-8601 start timestamp"}}},
                        {"end_time",         {{"type","string"},  {"description","ISO-8601 end timestamp"}}},
                    }},
                    {"required", json::array({"camera_id","start_time","end_time"})}
                }}
            });

            tools.push_back({
                {"name", "get_analytics"},
                {"description", "Returns AI object detection events (persons, vehicles, etc.) for a camera in a time range, "
                                "including one that began up to an hour before the range and is still going at its start. "
                                "Each event has a timestamp (when the object was first identified by the neural net), "
                                "motion_start_time (when pixel motion began, may be earlier), motion_end_time, "
                                "and a detections array with per-frame class, confidence, and timestamp. "
                                "Use get_motion_events first to find the right time window, then call this to get object-level detail. "
                                "For 'who/what was there?' questions use this; for 'when did anything move?' use get_motion_events. "
                                "For highlight reel or flow detection across cameras: query all cameras, merge and sort by timestamp, "
                                "then group nearby events that may represent the same object moving across camera views."},
                {"inputSchema", {
                    {"type", "object"},
                    {"properties", {
                        {"camera_id",  {{"type","string"}, {"description","Camera ID from list_cameras"}}},
                        {"start_time", {{"type","string"}, {"description","ISO-8601 start timestamp"}}},
                        {"end_time",   {{"type","string"}, {"description","ISO-8601 end timestamp"}}},
                        {"stream_tag", {{"type","string"}, {"description","Optional: filter by analytics stream tag e.g. person_metadata"}}}
                    }},
                    {"required", json::array({"camera_id","start_time","end_time"})}
                }}
            });

            tools.push_back({
                {"name", "get_frame_image"},
                {"description", "Returns a JPEG image from a camera at a specific timestamp for visual inspection. "
                                "Always use millisecond-precision timestamps from analytics or motion events -- rounding to the second can return the wrong keyframe. "
                                "For 'what was left behind?' questions: use motion_end_time from get_motion_events (shows the scene after activity ended). "
                                "For 'what triggered this event?': use the detection timestamp from get_analytics detections array. "
                                "For cross-camera flow confirmation: fetch frames from each camera at their respective event timestamps and visually compare to determine if the same object (vehicle color/type, person appearance) appears across views."},
                {"inputSchema", {
                    {"type", "object"},
                    {"properties", {
                        {"camera_id",  {{"type","string"},  {"description","Camera ID from list_cameras"}}},
                        {"start_time", {{"type","string"},  {"description","ISO-8601 timestamp of the frame to retrieve — use full millisecond precision from event data"}}},
                        {"width",      {{"type","integer"}, {"description","Output width in pixels (default 640)"}}},
                        {"height",     {{"type","integer"}, {"description","Output height in pixels (default 480)"}}}
                    }},
                    {"required", json::array({"camera_id","start_time"})}
                }}
            });

            return mcp_ok(id, {{"tools", tools}});
        }

        if(method == "tools/call")
        {
            string name = req["params"]["name"].get<string>();
            json args = req["params"].value("arguments", json::object());

            if(name == "list_cameras")
            {
                auto cameras = query_get_cameras(_devices);
                json j;
                j["cameras"] = json::array();
                for(auto& c : cameras)
                {
                    j["cameras"].push_back({
                        {"id",                 c.id},
                        {"camera_name",        c.camera_name.is_null()   ? "" : c.camera_name.value()},
                        {"friendly_name",      c.friendly_name.is_null() ? "" : c.friendly_name.value()},
                        {"ipv4",               c.ipv4.is_null()          ? "" : c.ipv4.value()},
                        {"state",              c.state},
                        {"do_motion_detection", !c.do_motion_detection.is_null() && c.do_motion_detection.value()}
                    });
                }
                return mcp_ok(id, {{"content", json::array({{{"type","text"},{"text",j.dump(2)}}})}});
            }

            if(name == "get_recording_segments")
            {
                auto start_tp = r_time_utils::iso_8601_to_tp(args["start_time"].get<string>());
                auto end_tp   = r_time_utils::iso_8601_to_tp(args["end_time"].get<string>());
                auto result   = query_get_contents(_top_dir, _devices, args["camera_id"].get<string>(), start_tp, end_tp);
                json j;
                j["segments"] = json::array();
                for(auto& s : result.segments)
                {
                    j["segments"].push_back({
                        {"start_time", r_time_utils::tp_to_iso_8601(s.start, true)},
                        {"end_time",   r_time_utils::tp_to_iso_8601(s.end,   true)}
                    });
                }
                return mcp_ok(id, {{"content", json::array({{{"type","text"},{"text",j.dump(2)}}})}});
            }

            if(name == "get_motion_events")
            {
                auto start_tp = r_time_utils::iso_8601_to_tp(args["start_time"].get<string>());
                auto end_tp   = r_time_utils::iso_8601_to_tp(args["end_time"].get<string>());
                auto events   = query_get_motion_events(_top_dir, _devices, args["camera_id"].get<string>(), start_tp, end_tp);
                json j;
                j["motion_events"] = json::array();
                for(auto& e : events)
                {
                    j["motion_events"].push_back({
                        {"start_time", r_time_utils::tp_to_iso_8601(e.start, true)},
                        {"end_time",   r_time_utils::tp_to_iso_8601(e.end,   true)},
                        {"motion",     e.motion},
                        {"avg_motion", e.avg_motion},
                        {"stddev",     e.stddev}
                    });
                }
                return mcp_ok(id, {{"content", json::array({{{"type","text"},{"text",j.dump(2)}}})}});
            }

            if(name == "get_analytics")
            {
                auto start_tp = r_time_utils::iso_8601_to_tp(args["start_time"].get<string>());
                auto end_tp   = r_time_utils::iso_8601_to_tp(args["end_time"].get<string>());
                r_nullable<string> stream_tag;
                if(args.contains("stream_tag") && !args["stream_tag"].is_null())
                    stream_tag.set_value(args["stream_tag"].get<string>());
                auto entries = query_get_analytics_reaching(_top_dir, _devices, args["camera_id"].get<string>(), start_tp, end_tp, stream_tag);
                json j;
                j["analytics"] = json::array();
                for(const auto& entry : entries)
                {
                    try
                    {
                        auto ts  = system_clock::time_point(milliseconds(entry.timestamp_ms));
                        auto parsed = json::parse(entry.json_data);
                        json item = {{"timestamp", r_time_utils::tp_to_iso_8601(ts, true)}};
                        item["data"] = parsed.contains("analytics") ? parsed["analytics"] : parsed;
                        j["analytics"].push_back(item);
                    }
                    catch(...) {}
                }
                return mcp_ok(id, {{"content", json::array({{{"type","text"},{"text",j.dump(2)}}})}});
            }

            if(name == "get_frame_image")
            {
                auto start_tp = r_time_utils::iso_8601_to_tp(args["start_time"].get<string>());
                uint16_t w = (uint16_t)args.value("width",  640);
                uint16_t h = (uint16_t)args.value("height", 480);
                auto camera_id  = args["camera_id"].get<string>();
                auto start_time = args["start_time"].get<string>();
                auto jpeg = query_get_jpg(_top_dir, _devices, camera_id, start_tp, w, h);
                auto b64  = r_string_utils::to_base64(jpeg.data(), jpeg.size());
                auto url  = string("http://localhost:8088/jpg?camera_id=") + camera_id
                          + "&start_time=" + start_time
                          + "&width=" + to_string(w)
                          + "&height=" + to_string(h);
                return mcp_ok(id, {{"content", json::array({
                    {{"type","image"},{"data",b64},{"mimeType","image/jpeg"}},
                    {{"type","text"},{"text","Frame URL: " + url}}
                })}});
            }

            return mcp_err(id, -32602, "Unknown tool: " + name);
        }

        return mcp_err(id, -32601, "Method not found: " + method);
    }
    catch(const exception& ex)
    {
        R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
        return mcp_err(id, -32603, string("Internal error: ") + ex.what());
    }
}
