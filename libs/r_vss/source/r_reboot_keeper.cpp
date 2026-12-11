#include "r_vss/r_reboot_keeper.h"
#include "r_utils/r_logger.h"
#include <algorithm>
#include <set>

using namespace r_vss;
using namespace r_utils;
using namespace std;
using json = nlohmann::json;

namespace
{
string _name(const r_disco::r_camera& camera)
{
    if(!camera.friendly_name.is_null() && !camera.friendly_name.value().empty())
        return camera.friendly_name.value();
    if(!camera.camera_name.is_null() && !camera.camera_name.value().empty())
        return camera.camera_name.value();
    return camera.id;
}

bool _has_login(const r_disco::r_camera& camera)
{
    // As r_onvif's reboot needs it: a user name (a password may be empty, as some cameras ship).
    return !camera.rtsp_username.is_null() && !camera.rtsp_username.value().empty() && !camera.rtsp_password.is_null();
}

string _minutes(int64_t wait_s)
{
    auto m = (wait_s + 59) / 60;
    return m == 1 ? string("1 minute") : to_string(m) + " minutes";
}
}

r_reboot_keeper::r_reboot_keeper(r_camera_reboots& store, r_reboot_keeper_deps deps) :
    _store(store),
    _deps(std::move(deps))
{
}

r_reboot_keeper::~r_reboot_keeper() noexcept
{
    stop();
}

void r_reboot_keeper::start()
{
    lock_guard<mutex> g(_run_m);
    if(_running)
        return;
    _running = true;
    _thread = thread(&r_reboot_keeper::_run, this);
}

void r_reboot_keeper::stop()
{
    {
        lock_guard<mutex> g(_run_m);
        if(!_running)
            return;
        _running = false;
    }
    _run_cv.notify_all();
    if(_thread.joinable())
        _thread.join();
}

void r_reboot_keeper::_run()
{
    unique_lock<mutex> g(_run_m);
    while(_running)
    {
        _run_cv.wait_for(g, chrono::milliseconds(REBOOT_KEEPER_PASS_MS), [this](){ return !_running; });
        if(!_running)
            break;
        g.unlock();
        try
        {
            pass();
        }
        catch(const exception& ex)
        {
            R_LOG_ERROR("Camera reboots: background pass failed: %s", ex.what());
        }
        g.lock();
    }
}

reboot_reply r_reboot_keeper::_failure(int status, const string& code, const string& error)
{
    reboot_reply r;
    r.status = status;
    r.body = {{"error", error}, {"code", code}};
    return r;
}

camera_reboot_support r_reboot_keeper::support_now(const r_disco::r_camera& camera)
{
    if(camera.ipv4.is_null() || camera.xaddrs.is_null())
    {
        camera_reboot_support s{"not_supported", "no_onvif"};
        _store.set_support(camera.id, s, string(), _deps.now_ms());
        return s;
    }
    if(!_has_login(camera))
    {
        camera_reboot_support s{"not_supported", "no_credentials"};
        _store.set_support(camera.id, s, string(), _deps.now_ms());
        return s;
    }
    auto key = r_camera_reboots::login_key(camera.rtsp_username, camera.rtsp_password);
    auto known = _store.support(camera.id, key, _deps.now_ms());
    if(!known.is_null())
        return known.value();
    auto check = _deps.check(camera);
    camera_reboot_support s{r_onvif::reboot_support_name(check.support), check.reason};
    _store.set_support(camera.id, s, key, _deps.now_ms());
    R_LOG_INFO("Camera %s: may Revere reboot it? %s (%s)", _name(camera).c_str(), s.support.c_str(), s.reason.c_str());
    return s;
}

json r_reboot_keeper::state(const string& camera_id) const
{
    return _store.state(camera_id, _deps.now_ms());
}

reboot_reply r_reboot_keeper::reboot(const r_disco::r_camera& camera, const string& trigger)
{
    lock_guard<mutex> g(_reboot_m);

    auto wait_ms = _store.wait_ms(camera.id, _deps.now_ms());
    if(wait_ms > 0)
    {
        auto wait_s = (wait_ms + 999) / 1000;
        auto r = _failure(429, "rate_limited", "This camera was rebooted a short while ago. It can be rebooted again in " + _minutes(wait_s) + ".");
        r.body["wait_s"] = wait_s;
        return r;
    }

    auto s = support_now(camera);
    if(s.support == "not_supported" || (trigger == "auto" && s.support != "supported"))
    {
        auto r = _failure(409, "not_supported", s.reason == "no_onvif" ? "This camera wasn't found by ONVIF discovery, so Revere can't reboot it."
                                              : s.reason == "no_credentials" ? "Revere has no login for this camera, so it can't reboot it."
                                              : "The camera doesn't let Revere's login reboot it.");
        r.body["reason"] = s.reason;
        return r;
    }

    auto key = r_camera_reboots::login_key(camera.rtsp_username, camera.rtsp_password);
    auto result = _deps.reboot(camera);
    if(result.check.support == r_onvif::reboot_support::not_supported)
    {
        _store.set_support(camera.id, {"not_supported", result.check.reason}, key, _deps.now_ms());
        R_LOG_WARNING("Camera %s: %s reboot refused by the camera (%s)", _name(camera).c_str(), trigger.c_str(), result.check.reason.c_str());
        auto r = _failure(409, "not_supported", "The camera doesn't let Revere's login reboot it.");
        r.body["reason"] = result.check.reason;
        return r;
    }

    // Sent and taken, or sent and no answer (it may be restarting): either way it counts.
    bool counts = result.sent && (result.check.reason == "rebooted" || result.check.reason == "no_answer");
    if(!counts)
    {
        R_LOG_ERROR("Camera %s: %s reboot not done (%s%s)", _name(camera).c_str(), trigger.c_str(), result.check.reason.c_str(),
                    result.sent ? ", sent" : ", nothing sent");
        auto r = _failure(502, "camera_error", result.sent ? "The camera didn't take the reboot." : "Revere couldn't reach the camera's ONVIF service.");
        r.body["reason"] = result.check.reason;
        return r;
    }

    if(result.check.reason == "rebooted")
        _store.set_support(camera.id, {"supported", "rebooted"}, key, _deps.now_ms());
    camera_reboot_record rec;
    rec.at_ms = _deps.now_ms();
    rec.trigger = trigger;
    rec.result = result.check.reason;
    rec.message = result.message;
    _store.record(camera.id, rec);
    {
        lock_guard<mutex> sg(_seen_m);
        _seen_down[camera.id] = false;
    }
    R_LOG_INFO("Camera %s: %s reboot sent (%s)%s%s", _name(camera).c_str(), trigger.c_str(), result.check.reason.c_str(),
               result.message.empty() ? "" : ": ", result.message.c_str());

    reboot_reply r;
    r.body = _store.state(camera.id, _deps.now_ms());
    r.body["sent"] = true;
    r.body["result"] = result.check.reason;
    r.body["message"] = result.message;
    return r;
}

reboot_reply r_reboot_keeper::request(const string& body)
{
    json req;
    try
    {
        req = json::parse(body);
    }
    catch(const exception&)
    {
        return _failure(400, "bad_request", "The request isn't JSON.");
    }
    if(!req.is_object() || !req.contains("camera_id") || !req["camera_id"].is_string())
        return _failure(400, "bad_request", "Missing camera_id.");
    auto camera_id = req["camera_id"].get<string>();
    if(req.contains("action") && !req["action"].is_string())
        return _failure(400, "bad_request", "action must be get, reboot or set_auto.");
    auto action = req.value("action", string("get"));
    if(action != "get" && action != "reboot" && action != "set_auto")
        return _failure(400, "bad_request", "action must be get, reboot or set_auto.");

    auto maybe_camera = _deps.camera_by_id(camera_id);
    if(maybe_camera.is_null())
        return _failure(404, "unknown_camera", "No camera with that id.");
    auto camera = maybe_camera.value();
    // Held for a different device at its address: its login is not sent there (r_disco/r_address_check.h).
    if(_deps.address_held(camera_id))
        return _failure(409, "address_held", "A different device answers at this camera's address, so its login is not sent there until you confirm it is your camera.");

    if(action == "reboot")
        return reboot(camera, "manual");

    if(action == "set_auto")
    {
        if(!req.contains("auto") || !(req["auto"].is_boolean() || req["auto"].is_null()))
            return _failure(400, "bad_request", "set_auto requires auto: true, false or null.");
        r_nullable<int> after;
        bool has_after = req.contains("after_min");
        if(has_after)
        {
            if(req["after_min"].is_number_integer())
                after.set_value(req["after_min"].get<int>());
            else if(!req["after_min"].is_null())
                return _failure(400, "bad_request", "after_min must be a whole number of minutes, or null.");
            if(!after.is_null() && (after.value() < AUTO_REBOOT_MIN_AFTER_MIN || after.value() > AUTO_REBOOT_MAX_AFTER_MIN))
                return _failure(400, "bad_request", "after_min must be from 5 to 60.");
        }
        r_nullable<bool> setting;
        if(req["auto"].is_boolean())
            setting.set_value(req["auto"].get<bool>());
        _store.set_auto(camera_id, setting);
        if(has_after)
            _store.set_after_min(camera_id, after);
        R_LOG_INFO("Camera %s: auto-reboot set to %s", _name(camera).c_str(), setting.is_null() ? "the default (off)" : setting.value() ? "on" : "off");
    }
    else
        support_now(camera);

    reboot_reply r;
    r.body = _store.state(camera_id, _deps.now_ms());
    return r;
}

void r_reboot_keeper::_auto_reboots(const vector<r_disco::r_camera>& cameras, map<string, bool>& receiving, bool fetched, int64_t now)
{
    // A stopped camera has no video because someone stopped it: it isn't stuck, and its time without video starts over
    // when it's started again.
    vector<const r_disco::r_camera*> on;
    for(auto& c : cameras)
        if(!c.stopped && _store.auto_on(c.id) && !_store.paused(c.id))
            on.push_back(&c);
    for(auto it = _stuck.begin(); it != _stuck.end();)
        it = find_if(on.begin(), on.end(), [&](auto* c) { return c->id == it->first; }) == on.end() ? _stuck.erase(it) : next(it);
    if(on.empty())
        return;
    if(!fetched)
        receiving = _deps.receiving_video();
    auto failed = _deps.failed_streams ? _deps.failed_streams() : set<string>();

    bool rebooted = false;
    for(auto* cp : on)
    {
        auto& c = *cp;
        auto found = receiving.find(c.id);
        // Not in the list: between the stream keeper's tries, so no video either.
        if((found != receiving.end() && found->second) || failed.count(c.id))
        {
            _stuck.erase(c.id);
            continue;
        }
        auto& s = _stuck[c.id];
        if(s.since == 0 || s.config != c.stream_config_hash)
        {
            s = stuck();
            s.since = now;
            s.config = c.stream_config_hash;
            continue;
        }
        auto after_ms = (int64_t)_store.after_min(c.id) * 60 * 1000;
        if(rebooted || now - s.since < after_ms || now < s.next_try)
            continue;
        if(c.ipv4.is_null() || c.xaddrs.is_null() || !_has_login(c) || _deps.address_held(c.id) || _store.wait_ms(c.id, now) > 0)
            continue;
        if(_store.auto_without_video_in_a_row(c.id) >= AUTO_REBOOT_PAUSE_AFTER)
        {
            _store.pause(c.id);
            R_LOG_WARNING("Camera %s: auto-reboot paused: its last %d reboots didn't bring its video back. Check the camera, then turn "
                          "auto-reboot off and on again to have Revere try again.", _name(c).c_str(), AUTO_REBOOT_PAUSE_AFTER);
            continue;
        }
        // Its ONVIF service has to answer an authenticated call now. A camera that doesn't is off or out of reach, not stuck.
        auto key = r_camera_reboots::login_key(c.rtsp_username, c.rtsp_password);
        auto check = _deps.check(c);
        _store.set_support(c.id, {r_onvif::reboot_support_name(check.support), check.reason}, key, now);
        auto minutes = (long long)((now - s.since) / 60000);
        if(check.support != r_onvif::reboot_support::supported)
        {
            s.next_try = now + REBOOT_UNKNOWN_RECHECK_MS;
            R_LOG_INFO("Camera %s: no video for %lld minutes, but it can't be rebooted now (%s, %s)", _name(c).c_str(), minutes,
                       r_onvif::reboot_support_name(check.support), check.reason.c_str());
            continue;
        }
        R_LOG_WARNING("Camera %s: no video for %lld minutes, so Revere is rebooting it (auto-reboot is on)", _name(c).c_str(), minutes);
        rebooted = true;
        auto r = reboot(c, "auto");
        s.since = now;
        if(r.status != 200)
            s.next_try = now + REBOOT_UNKNOWN_RECHECK_MS;
    }
}

void r_reboot_keeper::pass()
{
    auto cameras = _deps.cameras();
    auto now = _deps.now_ms();

    // Video back after a reboot. The streams' state is asked for only while a reboot is waiting on it.
    vector<pair<r_disco::r_camera, camera_reboot_record>> watching;
    for(auto& c : cameras)
    {
        auto last = _store.last(c.id);
        if(!last.is_null() && last.value().video_back_ms.is_null() && now - last.value().at_ms <= REBOOT_VIDEO_WATCH_MS)
            watching.push_back({c, last.value()});
    }
    bool fetched = !watching.empty();
    auto receiving = fetched ? _deps.receiving_video() : map<string, bool>();
    for(auto& [c, rec] : watching)
    {
        r_nullable<camera_reboot_record> last;
        last.set_value(rec);
        auto found = receiving.find(c.id);
        bool video = found != receiving.end() && found->second;
        bool back = false;
        {
            lock_guard<mutex> g(_seen_m);
            if(!video)
                _seen_down[c.id] = true;
            else if(_seen_down[c.id] || now - last.value().at_ms >= REBOOT_VIDEO_UP_AFTER_MS)
            {
                back = true;
                _seen_down.erase(c.id);
            }
        }
        if(back && _store.video_back(c.id, now))
            R_LOG_INFO("Camera %s: video back %lld s after its %s reboot", _name(c).c_str(), (long long)((now - last.value().at_ms) / 1000), last.value().trigger.c_str());
    }

    _auto_reboots(cameras, receiving, fetched, now);

    // Cameras that can't be rebooted anyway (no ONVIF address, no stored login) are settled without asking anything;
    // then one camera whose support is due is asked, going round them in turn.
    for(auto& c : cameras)
        if((c.ipv4.is_null() || c.xaddrs.is_null() || !_has_login(c)) && _store.known_support(c.id).support != "not_supported")
            support_now(c);
    for(size_t i = 0; i < cameras.size(); ++i)
    {
        auto idx = (_next_check + i) % cameras.size();
        auto& c = cameras[idx];
        if(c.ipv4.is_null() || c.xaddrs.is_null() || !_has_login(c))
            continue;
        // A different device answers at its address: its login isn't sent there (as request() refuses).
        if(_deps.address_held(c.id))
            continue;
        if(!_store.support(c.id, r_camera_reboots::login_key(c.rtsp_username, c.rtsp_password), now).is_null())
            continue;
        support_now(c);
        _next_check = (idx + 1) % cameras.size();
        break;
    }

    // Removed cameras. Not on an empty list: one that comes back empty by mistake mustn't lose every camera's history.
    if(cameras.empty())
        return;
    set<string> ids;
    for(auto& c : cameras)
        ids.insert(c.id);
    _store.keep_only(ids);
    {
        lock_guard<mutex> g(_seen_m);
        for(auto it = _seen_down.begin(); it != _seen_down.end();)
            it = ids.count(it->first) == 0 ? _seen_down.erase(it) : next(it);
    }
}
