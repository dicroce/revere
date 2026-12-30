
#include <thread>
#include <regex>
#include <algorithm>
#include "r_disco/providers/r_onvif_provider.h"
#include "r_disco/r_agent.h"
#include "r_pipeline/r_gst_source.h"
#include "r_pipeline/r_stream_info.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_md5.h"
#include "r_utils/r_uuid.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_logger.h"
#include <string>
#include <set>
#include <memory>
#include <mutex>

using namespace r_disco;
using namespace r_utils;
using namespace r_utils::r_string_utils;
using namespace r_pipeline;
using namespace std;
using namespace std::chrono;

r_onvif_provider::r_onvif_provider(const string& top_dir, r_agent* agent) :
    _top_dir(top_dir),
    _agent(agent),
    _cache()
{
}

r_onvif_provider::~r_onvif_provider()
{
    // Pending Stops are dropped: one already running finishes first.
    {
        lock_guard<mutex> g(_ptz_deadlines_lock);
        _ptz_stopper_done = true;
    }
    _ptz_deadlines_cv.notify_all();
    if(_ptz_stopper.joinable())
        _ptz_stopper.join();
}

// The steady clock in ms, never 0 (0 means "never" in _ptz_session::none_since_ms).
static int64_t _steady_ms()
{
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count() + 1;
}

r_nullable<int64_t> r_disco::ptz_timeout_ms(const string& timeout)
{
    r_nullable<int64_t> ms;
    // The text comes from the request as is: bound it before the pattern runs, so stod can't overflow
    // and the deadline below stays in range.
    if(timeout.size() <= 2 || timeout.size() > PTZ_TIMEOUT_MAX_CHARS)
        return ms;
    static const regex duration(R"(^PT(?:(\d+)H)?(?:(\d+)M)?(?:(\d+(?:\.\d+)?)S)?$)");
    smatch m;
    if(!regex_match(timeout, m, duration))
        return ms;
    double total = (m[1].matched ? stod(m[1].str()) * 3600.0 : 0.0) + (m[2].matched ? stod(m[2].str()) * 60.0 : 0.0)
                 + (m[3].matched ? stod(m[3].str()) : 0.0);
    auto total_ms = total * 1000.0 + 0.5;
    if(total_ms >= 1.0 && total_ms <= (double)PTZ_TIMEOUT_MAX_MS + 0.5)
        ms.set_value((int64_t)total_ms);
    return ms;
}

void r_onvif_provider::_drop_ptz_stops(const shared_ptr<_ptz_session>& session)
{
    // A camera's new command makes its pending Stops void: drop them (and any for a session that's gone), so a held
    // control's keep-alives leave one waiting, not one per keep-alive.
    lock_guard<mutex> g(_ptz_deadlines_lock);
    _ptz_deadlines.erase(remove_if(_ptz_deadlines.begin(), _ptz_deadlines.end(), [&](const _ptz_deadline& d) {
        auto s = d.session.lock();
        return !s || s == session;
    }), _ptz_deadlines.end());
}

size_t r_onvif_provider::pending_ptz_stops()
{
    lock_guard<mutex> g(_ptz_deadlines_lock);
    return _ptz_deadlines.size();
}

void r_onvif_provider::_schedule_ptz_stop(const shared_ptr<_ptz_session>& session, uint64_t command, const r_ptz_command& cmd)
{
    auto ms = ptz_timeout_ms(cmd.timeout);
    if(ms.is_null())
        return;
    lock_guard<mutex> g(_ptz_deadlines_lock);
    if(_ptz_stopper_done)
        return;
    _ptz_deadlines.push_back({session, command, cmd.profile_token, steady_clock::now() + milliseconds(ms.value())});
    if(!_ptz_stopper.joinable())
        _ptz_stopper = thread(&r_onvif_provider::_ptz_stopper_loop, this);
    _ptz_deadlines_cv.notify_all();
}

void r_onvif_provider::_ptz_stopper_loop()
{
    unique_lock<mutex> lk(_ptz_deadlines_lock);
    while(!_ptz_stopper_done)
    {
        if(_ptz_deadlines.empty())
        {
            _ptz_deadlines_cv.wait(lk);
            continue;
        }
        auto next = min_element(_ptz_deadlines.begin(), _ptz_deadlines.end(),
                                [](const _ptz_deadline& a, const _ptz_deadline& b) { return a.at < b.at; });
        if(steady_clock::now() < next->at)
        {
            _ptz_deadlines_cv.wait_until(lk, next->at);
            continue;
        }
        auto due = *next;
        _ptz_deadlines.erase(next);
        lk.unlock();

        auto session = due.session.lock();
        if(session)
        {
            lock_guard<mutex> camera_lock(session->lock);
            // Anything since the move (a keep-alive, a Stop, a preset) has taken over from it.
            if(session->commands == due.command && session->cam)
            {
                r_ptz_command stop;
                stop.op = r_ptz_command::op_t::stop;
                stop.profile_token = due.profile_token;
                try
                {
                    _run_ptz(*session, stop);
                }
                catch(const std::exception& ex)
                {
                    session->cam.reset();
                    R_LOG_WARNING("onvif: Stop at the end of a move's timeout failed: %s", ex.what());
                }
            }
        }
        lk.lock();
    }
}

vector<r_stream_config> r_onvif_provider::poll(const std::function<bool()>& should_continue)
{
    return _fetch_configs(_top_dir, should_continue);
}

void r_onvif_provider::invalidate_cache(const std::string& id)
{
    lock_guard<mutex> g(_known_lock);
    _cache.erase(id);
}

vector<r_onvif::onvif_profile_info> r_onvif_provider::get_camera_profiles(
    const string& ipv4,
    const string& xaddrs,
    r_nullable<string> username,
    r_nullable<string> password,
    r_nullable<int> onvif_port,
    r_nullable<string> onvif_protocol
)
{
    auto ep = r_onvif::find_device_service(ipv4, xaddrs, onvif_port, onvif_protocol);
    if(ep.is_null())
        R_THROW(("No ONVIF device service answers at %s. Check that ONVIF is enabled on the camera.", ipv4.c_str()));
    r_onvif::r_onvif_cam cam(ep.value().host, ep.value().port, ep.value().protocol, ep.value().uri, username, password);
    auto caps = cam.get_camera_capabilities();
    auto oms = cam.get_media_service(caps);
    return cam.get_profile_tokens(oms);
}

r_onvif::onvif_video_flip r_onvif_provider::imaging_control(
    const string& ipv4,
    const string& xaddrs,
    r_nullable<string> username,
    r_nullable<string> password,
    const r_imaging_command& cmd,
    r_nullable<int> onvif_port,
    r_nullable<string> onvif_protocol
)
{
    try
    {
        auto ep = r_onvif::find_device_service(ipv4, xaddrs, onvif_port, onvif_protocol);
        if(ep.is_null())
            throw r_ptz_error("unreachable", "No ONVIF device service answers at " + ipv4 + ". Check that ONVIF is enabled on the camera.");
        r_onvif::r_onvif_cam cam(ep.value().host, ep.value().port, ep.value().protocol, ep.value().uri, username, password);
        auto media = cam.get_media_service(cam.get_camera_capabilities());
        auto profiles = cam.get_profile_tokens(media);
        if(profiles.empty())
            throw r_ptz_error("camera_error", "Camera at " + ipv4 + " exposes no media profiles.");
        const auto& profile = cmd.profile_token.empty() ? profiles.front().token : cmd.profile_token;
        if(cmd.op == r_imaging_command::op_t::set_flip)
        {
            auto now = cam.get_video_flip(media, profile);
            if(!now.supported)
                throw r_ptz_error("unsupported", "Camera at " + ipv4 + " offers no picture flip over ONVIF.");
            if(now.on != cmd.flip)
            {
                cam.set_video_flip(media, profile, cmd.flip);
                // A camera that restarts to apply it can't be asked again yet: it took the change.
                if(now.reboot)
                    return {true, cmd.flip, true};
            }
        }
        // As the camera now has it.
        return cam.get_video_flip(media, profile);
    }
    catch(const r_ptz_error&)
    {
        throw;
    }
    catch(const std::exception& ex)
    {
        throw r_ptz_error("camera_error", ex.what());
    }
}

r_onvif::reboot_check r_onvif_provider::check_reboot_support(
    const string& ipv4,
    const string& xaddrs,
    r_nullable<string> username,
    r_nullable<string> password,
    r_nullable<int> onvif_port,
    r_nullable<string> onvif_protocol
)
{
    r_onvif::reboot_check unknown;
    try
    {
        auto ep = r_onvif::find_device_service(ipv4, xaddrs, onvif_port, onvif_protocol);
        if(ep.is_null())
        {
            unknown.reason = "no_answer";
            return unknown;
        }
        r_onvif::r_onvif_cam cam(ep.value().host, ep.value().port, ep.value().protocol, ep.value().uri, username, password);
        return cam.check_reboot_support();
    }
    catch(const std::exception& ex)
    {
        R_LOG_INFO("Camera at %s: whether it can be rebooted wasn't found out: %s", ipv4.c_str(), ex.what());
        unknown.reason = "error";
        return unknown;
    }
}

r_onvif::reboot_result r_onvif_provider::reboot_camera(
    const string& ipv4,
    const string& xaddrs,
    r_nullable<string> username,
    r_nullable<string> password,
    r_nullable<int> onvif_port,
    r_nullable<string> onvif_protocol
)
{
    r_onvif::reboot_result not_sent;
    try
    {
        auto ep = r_onvif::find_device_service(ipv4, xaddrs, onvif_port, onvif_protocol);
        if(ep.is_null())
        {
            not_sent.check.reason = "no_answer";
            return not_sent;
        }
        r_onvif::r_onvif_cam cam(ep.value().host, ep.value().port, ep.value().protocol, ep.value().uri, username, password);
        return cam.system_reboot();
    }
    catch(const std::exception& ex)
    {
        R_LOG_ERROR("Camera at %s: not rebooted: %s", ipv4.c_str(), ex.what());
        not_sent.check.reason = "error";
        return not_sent;
    }
}

r_onvif::onvif_time_sync r_onvif_provider::sync_camera_time(
    const string& ipv4,
    const string& xaddrs,
    r_nullable<string> username,
    r_nullable<string> password,
    r_nullable<int> onvif_port,
    r_nullable<string> onvif_protocol
)
{
    auto ep = r_onvif::find_device_service(ipv4, xaddrs, onvif_port, onvif_protocol);
    if(ep.is_null())
        throw r_ptz_error("unreachable", "No ONVIF device service answers at " + ipv4 + ". Check that ONVIF is enabled on the camera.");
    try
    {
        r_onvif::r_onvif_cam cam(ep.value().host, ep.value().port, ep.value().protocol, ep.value().uri, username, password);
        auto r = cam.sync_system_date_and_time();
        R_LOG_INFO("Camera at %s: clock set (was %lld s %s, now %lld s off)%s", ipv4.c_str(),
                   (long long)llabs(r.offset_before), r.offset_before > 0 ? "ahead" : "behind",
                   (long long)llabs(r.offset_after), r.was_ntp ? "; it was on NTP and is now Manual" : "");
        return r;
    }
    catch(const r_utils::r_unauthorized_exception& ex)
    {
        throw r_ptz_error("not_authorized", ex.what());
    }
    catch(const std::exception& ex)
    {
        // A refusal for the account comes back as HTTP 401, or a SOAP fault ter:NotAuthorized.
        string what = ex.what();
        if(what.find("HTTP 401") != string::npos || what.find("NotAuthorized") != string::npos)
            throw r_ptz_error("not_authorized", what);
        throw r_ptz_error("camera_error", what);
    }
}

r_ptz_result r_onvif_provider::ptz_control(
    const string& ipv4,
    const string& xaddrs,
    r_nullable<string> username,
    r_nullable<string> password,
    const r_ptz_command& cmd,
    r_nullable<int> onvif_port,
    r_nullable<string> onvif_protocol
)
{
    shared_ptr<_ptz_session> session;
    {
        lock_guard<mutex> g(_ptz_sessions_lock);
        // Keyed by where the camera answers: two cameras can share an address on different ports.
        auto& slot = _ptz_sessions[ipv4 + "|" + (onvif_port.is_null() ? string() : to_string(onvif_port.value())) + "|" + xaddrs];
        if(!slot)
            slot = make_shared<_ptz_session>();
        session = slot;
    }

    // One command at a time per camera; other cameras and interrogation don't wait.
    lock_guard<mutex> camera_lock(session->lock);
    auto command = ++session->commands;
    _drop_ptz_stops(session);
    // A move that reached the camera stops when its timeout runs out, whatever the camera does with it.
    auto run = [&]() {
        auto result = _run_ptz(*session, cmd);
        if(cmd.op == r_ptz_command::op_t::move)
            _schedule_ptz_stop(session, command, cmd);
        return result;
    };

    // New credentials mean a new session: the old one negotiated with the old ones.
    auto credentials = (username.is_null() ? string() : username.value()) + "\n" + (password.is_null() ? string() : password.value());
    if(session->credentials != credentials)
    {
        session->cam.reset();
        session->credentials = credentials;
        session->none_since_ms = 0;
    }

    // Found to have no PTZ: every command answers so without asking the camera again (it would answer ActionNotSupported
    // to each), until PTZ_NONE_TTL_MS has passed.
    if(ptz_none_valid(session->none_since_ms, _steady_ms()))
        throw r_ptz_error("no_ptz", "Camera at " + ipv4 + " has a PTZ service but no pan, tilt or zoom axis.");

    bool reused = session->cam != nullptr;
    try
    {
        if(!session->cam)
            _open_ptz_session(*session, ipv4, xaddrs, username, password, onvif_port, onvif_protocol);
        return run();
    }
    catch(const r_ptz_error& ex)
    {
        session->cam.reset();
        // No PTZ is no reason to open a session again.
        if(ex.code() == "no_ptz")
            throw;
        // A kept session may have gone stale (the camera rebooted or moved); a new one is worth one more try.
        if(!reused)
            throw;
        R_LOG_INFO("onvif: PTZ session for %s failed (%s); opening a new one", ipv4.c_str(), ex.what());
    }

    _open_ptz_session(*session, ipv4, xaddrs, username, password, onvif_port, onvif_protocol);
    try
    {
        return run();
    }
    catch(...)
    {
        session->cam.reset();
        throw;
    }
}

void r_onvif_provider::_open_ptz_session(
    _ptz_session& session,
    const string& ipv4,
    const string& xaddrs,
    r_nullable<string> username,
    r_nullable<string> password,
    r_nullable<int> onvif_port,
    r_nullable<string> onvif_protocol
)
{
    session.cam.reset();
    try
    {
        auto ep = r_onvif::find_device_service(ipv4, xaddrs, onvif_port, onvif_protocol);
        if(ep.is_null())
            throw r_ptz_error("unreachable", "No ONVIF device service answers at " + ipv4 + ". Check that ONVIF is enabled on the camera.");
        auto cam = make_unique<r_onvif::r_onvif_cam>(ep.value().host, ep.value().port, ep.value().protocol, ep.value().uri, username, password);
        auto caps = cam->get_camera_capabilities();

        auto ptz = cam->get_ptz_service(caps);
        if(ptz.is_null())
            throw r_ptz_error("no_ptz", "Camera at " + ipv4 + " has no ONVIF PTZ service.");

        // ContinuousMove/GotoPreset take a *media* profile token (the one that
        // references the camera's PTZ configuration): the camera's first profile
        // unless a command names one (single-sensor PTZ cams have just one).
        auto profiles = cam->get_profile_tokens(cam->get_media_service(caps));
        if(profiles.empty())
            throw r_ptz_error("camera_error", "Camera at " + ipv4 + " exposes no media profiles for PTZ.");

        // A camera advertises a PTZ service without having PTZ (a fixed camera of a PTZ family). It is PTZ only if a node
        // (GetNodes) or a configuration (GetConfigurations) lists a pan, tilt or zoom space; one that says the action
        // isn't supported, or lists none, is not, and is not asked again for a while (ptz_control).
        auto probe = [&](const function<r_onvif::onvif_ptz_caps()>& ask) {
            r_onvif::ptz_probe_result r;
            try
            {
                r.caps = ask();
                r.how = r_onvif::ptz_probe_how::answered;
            }
            catch(const std::exception& ex)
            {
                r.how = r_onvif::is_unsupported_action(ex.what()) ? r_onvif::ptz_probe_how::unsupported : r_onvif::ptz_probe_how::failed;
                R_LOG_INFO("onvif: PTZ probe for %s: %s", ipv4.c_str(), ex.what());
            }
            return r;
        };
        auto nodes = probe([&]() { return cam->get_ptz_caps(ptz.value()); });
        r_onvif::ptz_probe_result configurations;
        // GetConfigurations only when the nodes didn't settle it.
        if(!r_onvif::ptz_caps_usable(nodes.caps) || nodes.how != r_onvif::ptz_probe_how::answered)
            configurations = probe([&]() { return cam->get_ptz_configuration_caps(ptz.value()); });
        auto verdict = r_onvif::ptz_verdict_of(nodes, configurations);
        if(verdict == r_onvif::ptz_verdict::none)
        {
            session.none_since_ms = _steady_ms();
            R_LOG_INFO("onvif: %s advertises a PTZ service but has no pan, tilt or zoom axis; PTZ is not offered for it", ipv4.c_str());
            throw r_ptz_error("no_ptz", "Camera at " + ipv4 + " has a PTZ service but no pan, tilt or zoom axis.");
        }
        // unknown: a probe failed in a way that says nothing about PTZ; the camera is treated as before (axes unknown).
        session.caps = r_onvif::ptz_caps_usable(nodes.caps) ? nodes.caps : (r_onvif::ptz_caps_usable(configurations.caps) ? configurations.caps : r_onvif::onvif_ptz_caps());
        session.none_since_ms = 0;
        session.ptz_service = ptz.value();
        session.profile_token = profiles.front().token;
        session.cam = std::move(cam);
    }
    catch(const r_ptz_error&)
    {
        throw;
    }
    catch(const std::exception& ex)
    {
        throw r_ptz_error("camera_error", ex.what());
    }
}

r_ptz_result r_onvif_provider::_run_ptz(_ptz_session& session, const r_ptz_command& cmd)
{
    const auto& profile_token = cmd.profile_token.empty() ? session.profile_token : cmd.profile_token;
    r_ptz_result result;
    try
    {
        switch(cmd.op)
        {
            case r_ptz_command::op_t::move:
                session.cam->ptz_continuous_move(session.ptz_service, profile_token, cmd.pan, cmd.tilt, cmd.zoom, cmd.timeout);
                break;
            case r_ptz_command::op_t::stop:
                session.cam->ptz_stop(session.ptz_service, profile_token);
                break;
            case r_ptz_command::op_t::goto_preset:
                session.cam->ptz_goto_preset(session.ptz_service, profile_token, cmd.preset_token);
                break;
            case r_ptz_command::op_t::list_presets:
                // A camera with PTZ and no presets feature answers GetPresets with ActionNotSupported: no presets, still PTZ.
                try
                {
                    result.presets = session.cam->get_ptz_presets(session.ptz_service, profile_token);
                }
                catch(const std::exception& ex)
                {
                    if(!r_onvif::is_unsupported_action(ex.what()))
                        throw;
                    R_LOG_INFO("onvif: this camera has no presets (%s)", ex.what());
                }
                // Report which axes the camera can actually drive, as the session's probe found them. Unknown (the flags
                // stay null) when it couldn't say, not "can't".
                if(session.caps.known)
                {
                    result.supports_pan_tilt.set_value(session.caps.pan_tilt);
                    result.supports_zoom.set_value(session.caps.zoom);
                }
                break;
        }
    }
    catch(const r_ptz_error&)
    {
        throw;
    }
    catch(const std::exception& ex)
    {
        // The camera says it can't move (ContinuousMove) or stop (Stop): it has no PTZ to speak of, and isn't asked again
        // for a while. Another command it doesn't do (GotoPreset) says nothing about moving.
        if((cmd.op == r_ptz_command::op_t::move || cmd.op == r_ptz_command::op_t::stop) && r_onvif::is_unsupported_action(ex.what()))
        {
            session.none_since_ms = _steady_ms();
            throw r_ptz_error("no_ptz", string("The camera doesn't support PTZ: ") + ex.what());
        }
        throw r_ptz_error("camera_error", ex.what());
    }
    return result;
}

void r_onvif_provider::interrogate_camera(
    r_stream_config& sc,
    r_utils::r_nullable<std::string> username,
    r_utils::r_nullable<std::string> password,
    const std::string& preferred_profile_token,
    bool force,
    std::shared_ptr<r_onvif::r_onvif_interrupt> interrupt
)
{
    auto go_on = [&interrupt]() { return !interrupt || !interrupt->interrupted(); };
    r_stream_config known;
    if(!_cached(sc.id, preferred_profile_token, known))
    {
        // Normal polling avoids interrupting a recording stream, but background
        // re-interrogation (force=true) explicitly wants to re-query — that's
        // the whole point of the call (e.g. the stream is failing because the
        // stored rtsp_url got stale after a router IP change).
        if(!force && _agent && _agent->_is_recording(sc.id))
            return;

        const int max_attempts = 3;
        for (int attempt = 0; attempt < max_attempts; ++attempt)
        {
            try
            {
                if (attempt > 0)
                {
                    int delay_ms = 3000 * (1 << (attempt - 1)); // 3s, 6s
                    R_LOG_INFO("Camera interrogation attempt %d/%d, retrying after %dms...",
                               attempt + 1, max_attempts, delay_ms);
                    for(int waited = 0; waited < delay_ms && go_on(); waited += 100)
                        this_thread::sleep_for(chrono::milliseconds(100));
                }

                const auto hints = _hints(sc.id);
                const r_onvif::soap_version soap_hint = hints.soap_ver;
                const r_onvif::auth_mode auth_hint = hints.auth_mode;

                // Discovery and re-interrogation pass a freshly discovered port;
                // find it only when it is missing.
                if(sc.port.is_null())
                {
                    auto ep = r_onvif::find_device_service(sc.ipv4.value(), sc.xaddrs.value(), r_nullable<int>(), r_nullable<string>(), go_on);
                    if(ep.is_null())
                        R_THROW(("No ONVIF device service answers at %s.", sc.ipv4.value().c_str()));
                    sc.port = ep.value().port;
                    sc.protocol = ep.value().protocol;
                    sc.xaddrs = ep.value().uri;
                }
                int port = sc.port.value();
                string protocol = sc.protocol.is_null() ? "http" : sc.protocol.value();
                r_onvif::r_onvif_cam cam(sc.ipv4.value(), port, protocol, sc.xaddrs.value(), username, password, soap_hint, auth_hint, interrupt);

                auto caps = cam.get_camera_capabilities();

                // Best-effort make/model/firmware (shown in the UI). A camera that
                // doesn't answer GetDeviceInformation must not fail interrogation.
                try {
                    auto di = cam.get_device_information();
                    if(!di.manufacturer.empty())     sc.manufacturer = di.manufacturer;
                    if(!di.model.empty())            sc.model = di.model;
                    if(!di.firmware_version.empty()) sc.firmware_version = di.firmware_version;
                }
                catch(const std::exception& e) {
                    R_LOG_WARNING("ONVIF GetDeviceInformation failed: %s", e.what());
                }

                auto oms = cam.get_media_service(caps);
                auto profile_tokens = cam.get_profile_tokens(oms);

                if(profile_tokens.empty())
                    R_THROW(("No ONVIF profiles available for camera."));

                size_t selected_idx = 0;
                if(!preferred_profile_token.empty())
                {
                    for(size_t i = 0; i < profile_tokens.size(); ++i)
                    {
                        if(profile_tokens[i].token == preferred_profile_token)
                        {
                            selected_idx = i;
                            break;
                        }
                    }
                }
                else
                {
                    uint32_t best_resolution = 0;
                    for(size_t i = 0; i < profile_tokens.size(); ++i)
                    {
                        uint32_t resolution = (uint32_t)profile_tokens[i].width * (uint32_t)profile_tokens[i].height;
                        if(resolution > best_resolution)
                        {
                            best_resolution = resolution;
                            selected_idx = i;
                        }
                    }
                }

                R_LOG_INFO("Selected ONVIF profile %zu/%zu: %s (%dx%d)",
                           selected_idx + 1, profile_tokens.size(),
                           profile_tokens[selected_idx].encoding.c_str(),
                           profile_tokens[selected_idx].width,
                           profile_tokens[selected_idx].height);

                auto stream_uri = cam.get_stream_uri(oms, profile_tokens[selected_idx].token);
                sc.rtsp_url = stream_uri;
                sc.onvif_profile_token = profile_tokens[selected_idx].token;

                auto sdp_media = fetch_sdp_media(stream_uri, username, password, go_on);

                if(sdp_media.find("video") == sdp_media.end())
                    R_THROW(("Unable to fetch video stream information for r_onvif_provider."));

                string codec_name, codec_parameters;
                int timebase;
                tie(codec_name, codec_parameters, timebase) = sdp_media_map_to_s(VIDEO_MEDIA, sdp_media);

                sc.video_codec = codec_name;
                sc.video_timebase = timebase;
                sc.video_codec_parameters.set_value(codec_parameters);

                if(sdp_media.find("audio") != sdp_media.end())
                {
                    tie(codec_name, codec_parameters, timebase) = sdp_media_map_to_s(AUDIO_MEDIA, sdp_media);
                    sc.audio_codec = codec_name;
                    sc.audio_timebase = timebase;
                    sc.audio_codec_parameters = codec_parameters;
                }

                _remember(sc.id, preferred_profile_token, sc, {cam.get_soap_version(), cam.get_auth_mode()});

                break;
            }
            catch (const std::exception& ex)
            {
                if (!go_on())
                    throw;
                if (attempt + 1 == max_attempts)
                {
                    R_LOG_INFO("Camera interrogation failed after %d attempts: %s", max_attempts, ex.what());
                    throw;
                }
                R_LOG_INFO("Camera interrogation attempt %d/%d failed: %s",
                           attempt + 1, max_attempts, ex.what());
            }
        }
    }
    else
    {
        sc = known;
    }
}

r_utils::r_nullable<r_stream_config> r_onvif_provider::interrogate_camera(
    const std::string& id,
    const std::string& camera_name,
    const std::string& ipv4,
    const std::string& xaddrs,
    const std::string& address,
    r_utils::r_nullable<std::string> username,
    r_utils::r_nullable<std::string> password,
    const std::string& preferred_profile_token,
    r_utils::r_nullable<int> onvif_port,
    r_utils::r_nullable<std::string> onvif_protocol
)
{
    r_nullable<r_stream_config> config_nullable;
    r_stream_config config;

    config.id = id;
    config.camera_name.set_value(camera_name);
    config.ipv4 = ipv4;
    config.xaddrs = xaddrs;
    config.address = address;
    config.port = onvif_port;
    config.protocol = onvif_protocol;

    r_stream_config known;
    if(!_cached(id, preferred_profile_token, known))
    {
        if(_agent && _agent->_is_recording(config.id))
            return r_nullable<r_stream_config>();

        // Once, before the retries: where the device service answers. The
        // stored port is checked and found again if stale, and the result is
        // saved with the camera through the returned config.
        auto ep = r_onvif::find_device_service(ipv4, xaddrs, config.port, config.protocol);
        if(ep.is_null())
            R_THROW(("No ONVIF device service answers at %s. Check that ONVIF is enabled on the camera.", ipv4.c_str()));
        config.port = ep.value().port;
        config.protocol = ep.value().protocol;
        config.xaddrs = ep.value().uri;

        const int max_attempts = 3;
        for (int attempt = 0; attempt < max_attempts; ++attempt)
        {
            try
            {
                if (attempt > 0)
                {
                    int delay_ms = 3000 * (1 << (attempt - 1)); // 3s, 6s
                    R_LOG_INFO("Camera interrogation attempt %d/%d, retrying after %dms...",
                               attempt + 1, max_attempts, delay_ms);
                    this_thread::sleep_for(chrono::milliseconds(delay_ms));
                }

                const auto hints = _hints(id);
                const r_onvif::soap_version soap_hint = hints.soap_ver;
                const r_onvif::auth_mode auth_hint = hints.auth_mode;

                r_onvif::r_onvif_cam cam(config.ipv4.value(), config.port.value(), config.protocol.value(), config.xaddrs.value(), username, password, soap_hint, auth_hint);

                auto caps = cam.get_camera_capabilities();

                // Best-effort make/model/firmware (shown in the UI). A camera that
                // doesn't answer GetDeviceInformation must not fail interrogation.
                try {
                    auto di = cam.get_device_information();
                    if(!di.manufacturer.empty())     config.manufacturer = di.manufacturer;
                    if(!di.model.empty())            config.model = di.model;
                    if(!di.firmware_version.empty()) config.firmware_version = di.firmware_version;
                }
                catch(const std::exception& e) {
                    R_LOG_WARNING("ONVIF GetDeviceInformation failed: %s", e.what());
                }

                auto oms = cam.get_media_service(caps);
                auto profile_tokens = cam.get_profile_tokens(oms);

                if(profile_tokens.empty())
                    R_THROW(("No ONVIF profiles available for camera."));

                size_t selected_idx = 0;
                if(!preferred_profile_token.empty())
                {
                    for(size_t i = 0; i < profile_tokens.size(); ++i)
                    {
                        if(profile_tokens[i].token == preferred_profile_token)
                        {
                            selected_idx = i;
                            break;
                        }
                    }
                }
                else
                {
                    uint32_t best_resolution = 0;
                    for(size_t i = 0; i < profile_tokens.size(); ++i)
                    {
                        uint32_t resolution = (uint32_t)profile_tokens[i].width * (uint32_t)profile_tokens[i].height;
                        if(resolution > best_resolution)
                        {
                            best_resolution = resolution;
                            selected_idx = i;
                        }
                    }
                }

                R_LOG_INFO("Selected ONVIF profile %zu/%zu: %s (%dx%d)",
                           selected_idx + 1, profile_tokens.size(),
                           profile_tokens[selected_idx].encoding.c_str(),
                           profile_tokens[selected_idx].width,
                           profile_tokens[selected_idx].height);

                auto stream_uri = cam.get_stream_uri(oms, profile_tokens[selected_idx].token);
                config.rtsp_url = stream_uri;
                config.onvif_profile_token = profile_tokens[selected_idx].token;

                auto sdp_media = fetch_sdp_media(stream_uri, username, password);

                if(sdp_media.find("video") == sdp_media.end())
                    R_THROW(("Unable to fetch video stream information for r_onvif_provider."));

                string codec_name, codec_parameters;
                int timebase;
                tie(codec_name, codec_parameters, timebase) = sdp_media_map_to_s(VIDEO_MEDIA, sdp_media);

                config.video_codec = codec_name;
                config.video_timebase = timebase;
                config.video_codec_parameters.set_value(codec_parameters);

                if(sdp_media.find("audio") != sdp_media.end())
                {
                    tie(codec_name, codec_parameters, timebase) = sdp_media_map_to_s(AUDIO_MEDIA, sdp_media);
                    config.audio_codec = codec_name;
                    config.audio_timebase = timebase;
                    config.audio_codec_parameters = codec_parameters;
                }

                _remember(id, preferred_profile_token, config, {cam.get_soap_version(), cam.get_auth_mode()});

                break;
            }
            catch (const std::exception& ex)
            {
                if (attempt + 1 == max_attempts)
                {
                    R_LOG_INFO("Camera interrogation failed after %d attempts: %s", max_attempts, ex.what());
                    throw;
                }
                R_LOG_INFO("Camera interrogation attempt %d/%d failed: %s",
                           attempt + 1, max_attempts, ex.what());
            }
        }
    }
    else
    {
        config = known;
    }

    config_nullable.set_value(config);

    return config_nullable;

}

// Build the list of unicast sweep targets: every usable host on each local
// IPv4 subnet, minus our own adapter addresses. Subnets larger than the cap are
// skipped (and logged) so we never blast an enormous range. Host-only virtual
// adapters (WSL is a /20) are skipped, and subnets shared by two adapters (wired
// + Wi-Fi on the same LAN) are swept once.
static std::vector<std::string> _subnet_sweep_targets()
{
    static const size_t MAX_SWEEP_HOSTS = 4096;  // ~/20; covers typical /24../22 LANs
    std::vector<std::string> targets;
    std::set<std::string> own;
    std::set<std::string> queued;

    auto adapters = r_utils::r_networking::r_get_adapters();
    for(auto& a : adapters)
        own.insert(a.ipv4_addr);

    for(auto& a : adapters)
    {
        if(a.ipv4_addr.empty() || a.ipv4_netmask.empty())
            continue;
        if(a.ipv4_addr.rfind("169.254.", 0) == 0)  // skip link-local
            continue;
        if(a.is_virtual)
            continue;

        auto hosts = r_utils::r_networking::r_ipv4_subnet_hosts(a.ipv4_addr, a.ipv4_netmask, MAX_SWEEP_HOSTS);
        if(hosts.empty())
        {
            R_LOG_INFO("onvif: skipping subnet sweep on %s/%s (no usable hosts, invalid mask, or larger than %zu)",
                       a.ipv4_addr.c_str(), a.ipv4_netmask.c_str(), MAX_SWEEP_HOSTS);
            continue;
        }
        for(auto& h : hosts)
            if(own.find(h) == own.end() && queued.insert(h).second)
                targets.push_back(h);
    }
    return targets;
}

vector<r_stream_config> r_onvif_provider::_fetch_configs(const string& top_dir, const std::function<bool()>& should_continue)
{
    std::vector<r_stream_config> configs;
    std::set<std::string> seen_ids;

    // Turn ProbeMatch replies into stream_configs, de-duplicated by the
    // device's stable id (MD5 of its ONVIF EndpointReference). First responder
    // for an id wins, so multicast results take precedence over unicast ones.
    // filter_discovered keeps only replies whose service address is their
    // sender's own.
    auto ingest = [&](const std::vector<r_onvif::discovery_reply>& replies) {
        for(auto& di : r_onvif::filter_discovered(replies))
        {
            try
            {
                // Onvif device id's are created by hashing the devices address.
                r_md5 hash;
                hash.update((uint8_t*)di.address.c_str(), di.address.size());
                hash.finalize();
                auto id = hash.get_as_uuid();
                if(!seen_ids.insert(id).second)
                    continue;  // already have this device from an earlier probe

                r_stream_config config;
                config.id = id;
                config.camera_name.set_value(di.camera_name);
                config.ipv4.set_value(di.host);
                config.port.set_value(di.port);          // Store discovered port
                config.protocol.set_value(di.protocol);  // Store discovered protocol
                config.xaddrs.set_value(di.uri);
                config.address.set_value(di.address);
                configs.push_back(config);
            }
            catch(const std::exception& e)
            {
                R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
            }
        }
    };

    // 1. Multicast discovery (unchanged default behavior).
    ingest(r_onvif::discover(r_uuid::generate(), should_continue));
    const auto multicast_found = configs.size();

    // 2. Unicast self-heal: relocate assigned cameras that multicast didn't
    //    surface (cheap cams routinely ignore multicast Probe). No-op when the
    //    host didn't wire up the assigned-cameras callback.
    auto assigned = _agent ? _agent->_get_assigned_cameras() : std::vector<r_camera>();

    auto assigned_still_missing = [&]() {
        std::vector<r_camera> miss;
        for(auto& c : assigned)
            if(!c.id.empty() && seen_ids.find(c.id) == seen_ids.end())
                miss.push_back(c);
        return miss;
    };

    auto missing = assigned_still_missing();
    if(!missing.empty())
    {
        // 2a. Always probe each missing camera's last-known IP directly — cheap,
        //     and catches a camera that stayed put but doesn't answer multicast.
        std::vector<std::string> known_targets;
        for(auto& c : missing)
            if(!c.ipv4.is_null() && !c.ipv4.value().empty())
                known_targets.push_back(c.ipv4.value());

        if(!known_targets.empty())
        {
            R_LOG_INFO("onvif: unicast-probing %zu assigned camera(s) missing from multicast discovery",
                       known_targets.size());
            ingest(r_onvif::discover_unicast(r_uuid::generate(), known_targets, should_continue));
        }

        // 2b. If still missing, the camera likely changed IP (new DHCP lease).
        //     Sweep the local subnet(s) so it's re-discovered by stable id at
        //     its new address; the agent's background re-interrogation then
        //     rewrites the rtsp_url and the stream rebuilds automatically.
        //     A camera that stays missing (powered off, say) is swept for less
        //     and less often (r_sweep_backoff), and each sweep is bounded:
        //     capped host count, paced probes, a ~2s receive window, and aborts
        //     on shutdown.
        auto still = assigned_still_missing();
        std::vector<std::string> still_ids;
        for(auto& c : still)
            still_ids.push_back(c.id);
        const bool sweep_due = _sweep_backoff.due(still_ids, duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
        if(sweep_due && (!should_continue || should_continue()))
        {
            auto sweep_targets = _subnet_sweep_targets();
            if(!sweep_targets.empty())
            {
                R_LOG_INFO("onvif: %zu assigned camera(s) still missing; unicast-sweeping %zu subnet host(s) to relocate",
                           still.size(), sweep_targets.size());
                ingest(r_onvif::discover_unicast(r_uuid::generate(), sweep_targets, should_continue));
            }
        }
    }

    // Cameras answering only direct probes, pass after pass, with none answering multicast: the replies to the
    // multicast probe are likely dropped on the way in (see r_discovery_health). A pass cut short says nothing.
    if(!should_continue || should_continue())
    {
        const auto unicast_only = configs.size() - multicast_found;
        if(_discovery_health.pass(multicast_found, unicast_only))
        {
            if(_discovery_health.replies_blocked())
                R_LOG_WARNING("onvif: %zu camera(s) answered direct probes but none answered multicast discovery, %d passes in a row: "
                              "discovery replies may be blocked by a firewall, and new cameras won't appear. Allow incoming UDP from port 3702.",
                              unicast_only, (int)r_discovery_health::PASSES_TO_WARN);
            else
                R_LOG_INFO("onvif: cameras answer multicast discovery again");
        }
    }

    return configs;
}

bool r_onvif_provider::_cached(const string& id, const string& preferred_profile_token, r_stream_config& config)
{
    lock_guard<mutex> g(_known_lock);
    auto it = _cache.find(id);
    if(it == _cache.end() || it->second.preferred_profile_token != preferred_profile_token)
        return false;
    if(duration_cast<minutes>(steady_clock::now() - it->second.created).count() > 60 + (rand() % 10))
    {
        _cache.erase(it);
        return false;
    }
    config = it->second.config;
    return true;
}

r_onvif_provider::_r_onvif_cam_hints r_onvif_provider::_hints(const string& id)
{
    lock_guard<mutex> g(_known_lock);
    auto it = _negotiated_params.find(id);
    if(it == _negotiated_params.end())
        return {r_onvif::soap_version::unknown, r_onvif::auth_mode::unknown};
    return it->second;
}

void r_onvif_provider::_remember(const string& id, const string& preferred_profile_token, const r_stream_config& config, const _r_onvif_cam_hints& hints)
{
    lock_guard<mutex> g(_known_lock);
    _negotiated_params[id] = hints;
    _cache[id] = {steady_clock::now(), preferred_profile_token, config};
}
