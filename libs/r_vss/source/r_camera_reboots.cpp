#include "r_vss/r_camera_reboots.h"
#include "r_utils/r_file.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_sha256.h"
#include <algorithm>

using namespace r_vss;
using namespace r_utils;
using namespace std;
using json = nlohmann::json;

r_camera_reboots::r_camera_reboots(const string& path) :
    _path(path)
{
    _load();
}

string r_camera_reboots::login_key(const r_nullable<string>& username, const r_nullable<string>& password)
{
    // Lengths first, so no two different logins run together into the same bytes.
    string both;
    for(auto& part : {username, password})
    {
        auto s = part.is_null() ? string("\x01") : "\x02" + part.value();
        both += to_string(s.size()) + ":" + s;
    }
    r_sha256 h;
    h.update((const uint8_t*)both.data(), both.size());
    h.finalize();
    return h.get_as_string();
}

void r_camera_reboots::set_auto(const string& camera_id, r_nullable<bool> setting)
{
    lock_guard<mutex> g(_m);
    auto& c = _cameras[camera_id];
    c.setting = setting;
    if(setting.is_null() || !setting.value())
    {
        // A pause ends, and the reboots so far no longer count toward the next one.
        c.paused = false;
        if(!c.history.empty())
            c.streak_from_ms = c.history.back().at_ms + 1;
    }
    _save();
}

r_nullable<bool> r_camera_reboots::auto_setting(const string& camera_id) const
{
    lock_guard<mutex> g(_m);
    auto found = _cameras.find(camera_id);
    return found == _cameras.end() ? r_nullable<bool>() : found->second.setting;
}

bool r_camera_reboots::auto_on(const string& camera_id) const
{
    auto s = auto_setting(camera_id);
    return !s.is_null() && s.value();
}

bool r_camera_reboots::set_after_min(const string& camera_id, r_nullable<int> after_min)
{
    if(!after_min.is_null() && (after_min.value() < AUTO_REBOOT_MIN_AFTER_MIN || after_min.value() > AUTO_REBOOT_MAX_AFTER_MIN))
        return false;
    lock_guard<mutex> g(_m);
    _cameras[camera_id].after_min = after_min;
    _save();
    return true;
}

int r_camera_reboots::after_min(const string& camera_id) const
{
    lock_guard<mutex> g(_m);
    auto found = _cameras.find(camera_id);
    return (found == _cameras.end() || found->second.after_min.is_null()) ? AUTO_REBOOT_AFTER_MIN : found->second.after_min.value();
}

void r_camera_reboots::pause(const string& camera_id)
{
    lock_guard<mutex> g(_m);
    _cameras[camera_id].paused = true;
    _save();
}

bool r_camera_reboots::paused(const string& camera_id) const
{
    lock_guard<mutex> g(_m);
    auto found = _cameras.find(camera_id);
    return found != _cameras.end() && found->second.paused;
}

int r_camera_reboots::_without_video(const camera& c) const
{
    int n = 0;
    for(auto r = c.history.rbegin(); r != c.history.rend() && r->video_back_ms.is_null(); ++r)
        ++n;
    return n;
}

int r_camera_reboots::auto_without_video_in_a_row(const string& camera_id) const
{
    lock_guard<mutex> g(_m);
    auto found = _cameras.find(camera_id);
    if(found == _cameras.end())
        return 0;
    auto& c = found->second;
    int n = 0;
    for(auto r = c.history.rbegin(); r != c.history.rend() && r->video_back_ms.is_null() && r->at_ms >= c.streak_from_ms; ++r)
        if(r->trigger == "auto")
            ++n;
    return n;
}

int64_t r_camera_reboots::_wait_ms(const camera& c, int64_t now_ms) const
{
    if(c.history.empty())
        return 0;
    // 30 minutes after a reboot video came back after (or may yet: the last one hasn't had the chance), doubling for
    // each one before it that it didn't come back after.
    int64_t wait = REBOOT_WAIT_MS;
    for(int i = 1; i < _without_video(c) && wait < REBOOT_MAX_WAIT_MS; ++i)
        wait *= 2;
    wait = min(wait, REBOOT_MAX_WAIT_MS);
    return max<int64_t>(0, c.history.back().at_ms + wait - now_ms);
}

int64_t r_camera_reboots::wait_ms(const string& camera_id, int64_t now_ms) const
{
    lock_guard<mutex> g(_m);
    auto found = _cameras.find(camera_id);
    return found == _cameras.end() ? 0 : _wait_ms(found->second, now_ms);
}

void r_camera_reboots::record(const string& camera_id, const camera_reboot_record& r)
{
    lock_guard<mutex> g(_m);
    auto& h = _cameras[camera_id].history;
    h.push_back(r);
    if(h.size() > REBOOT_HISTORY)
        h.erase(h.begin(), h.begin() + (h.size() - REBOOT_HISTORY));
    _save();
}

bool r_camera_reboots::video_back(const string& camera_id, int64_t now_ms)
{
    lock_guard<mutex> g(_m);
    auto found = _cameras.find(camera_id);
    if(found == _cameras.end() || found->second.history.empty() || !found->second.history.back().video_back_ms.is_null())
        return false;
    auto& last = found->second.history.back();
    last.video_back_ms = max<int64_t>(0, now_ms - last.at_ms);
    found->second.paused = false;
    _save();
    return true;
}

r_nullable<camera_reboot_record> r_camera_reboots::last(const string& camera_id) const
{
    lock_guard<mutex> g(_m);
    r_nullable<camera_reboot_record> out;
    auto found = _cameras.find(camera_id);
    if(found != _cameras.end() && !found->second.history.empty())
        out.set_value(found->second.history.back());
    return out;
}

int r_camera_reboots::without_video_in_a_row(const string& camera_id) const
{
    lock_guard<mutex> g(_m);
    auto found = _cameras.find(camera_id);
    return found == _cameras.end() ? 0 : _without_video(found->second);
}

void r_camera_reboots::set_support(const string& camera_id, const camera_reboot_support& s, const string& login_key, int64_t now_ms)
{
    lock_guard<mutex> g(_m);
    _support[camera_id] = {s, login_key, now_ms};
}

r_nullable<camera_reboot_support> r_camera_reboots::support(const string& camera_id, const string& login_key, int64_t now_ms) const
{
    lock_guard<mutex> g(_m);
    r_nullable<camera_reboot_support> out;
    auto found = _support.find(camera_id);
    if(found == _support.end() || found->second.login_key != login_key)
        return out;
    if(found->second.support.support == "unknown" && now_ms - found->second.at_ms >= REBOOT_UNKNOWN_RECHECK_MS)
        return out;
    out.set_value(found->second.support);
    return out;
}

camera_reboot_support r_camera_reboots::known_support(const string& camera_id) const
{
    lock_guard<mutex> g(_m);
    auto found = _support.find(camera_id);
    return found == _support.end() ? camera_reboot_support() : found->second.support;
}

json r_camera_reboots::state(const string& camera_id, int64_t now_ms) const
{
    auto s = known_support(camera_id);
    lock_guard<mutex> g(_m);
    camera none;
    auto found = _cameras.find(camera_id);
    const auto& c = found == _cameras.end() ? none : found->second;

    json j;
    j["support"] = s.support;
    j["reason"] = s.reason;
    json a;
    a["setting"] = c.setting.is_null() ? json(nullptr) : json(c.setting.value());
    a["on"] = !c.setting.is_null() && c.setting.value();
    a["after_min"] = c.after_min.is_null() ? AUTO_REBOOT_AFTER_MIN : c.after_min.value();
    a["paused"] = c.paused;
    j["auto"] = a;
    if(c.history.empty())
        j["last"] = nullptr;
    else
    {
        const auto& r = c.history.back();
        j["last"] = {{"at_ms", r.at_ms}, {"trigger", r.trigger}, {"result", r.result},
                     {"video_back_ms", r.video_back_ms.is_null() ? json(nullptr) : json(r.video_back_ms.value())}};
    }
    // Whole seconds, rounded up, so a wait never reads 0 while it is still on.
    j["wait_s"] = (_wait_ms(c, now_ms) + 999) / 1000;
    return j;
}

void r_camera_reboots::keep_only(const set<string>& ids)
{
    lock_guard<mutex> g(_m);
    bool changed = false;
    for(auto it = _cameras.begin(); it != _cameras.end();)
    {
        if(ids.count(it->first) == 0)
        {
            it = _cameras.erase(it);
            changed = true;
        }
        else ++it;
    }
    for(auto it = _support.begin(); it != _support.end();)
        it = ids.count(it->first) == 0 ? _support.erase(it) : next(it);
    if(changed)
        _save();
}

void r_camera_reboots::_load()
{
    try
    {
        if(!r_fs::file_exists(_path))
            return;
        auto buf = r_fs::read_file(_path);
        auto j = json::parse(string((const char*)buf.data(), buf.size()), nullptr, false);
        if(!j.is_object() || !j.contains("cameras") || !j["cameras"].is_object())
            return;
        for(auto& [id, jc] : j["cameras"].items())
        {
            if(!jc.is_object())
                continue;
            camera c;
            if(jc.contains("auto") && jc["auto"].is_boolean())
                c.setting.set_value(jc["auto"].get<bool>());
            if(jc.contains("after_min") && jc["after_min"].is_number_integer())
            {
                auto m = jc["after_min"].get<int>();
                if(m >= AUTO_REBOOT_MIN_AFTER_MIN && m <= AUTO_REBOOT_MAX_AFTER_MIN)
                    c.after_min.set_value(m);
            }
            c.paused = jc.contains("paused") && jc["paused"].is_boolean() && jc["paused"].get<bool>();
            if(jc.contains("streak_from_ms") && jc["streak_from_ms"].is_number_integer())
                c.streak_from_ms = jc["streak_from_ms"].get<int64_t>();
            if(jc.contains("history") && jc["history"].is_array())
            {
                for(auto& jr : jc["history"])
                {
                    if(!jr.is_object() || !jr.contains("at_ms") || !jr["at_ms"].is_number_integer())
                        continue;
                    camera_reboot_record r;
                    r.at_ms = jr["at_ms"].get<int64_t>();
                    r.trigger = jr.value("trigger", string());
                    r.result = jr.value("result", string());
                    r.message = jr.value("message", string());
                    if(jr.contains("video_back_ms") && jr["video_back_ms"].is_number_integer())
                        r.video_back_ms.set_value(jr["video_back_ms"].get<int64_t>());
                    c.history.push_back(r);
                }
                if(c.history.size() > REBOOT_HISTORY)
                    c.history.erase(c.history.begin(), c.history.begin() + (c.history.size() - REBOOT_HISTORY));
            }
            _cameras[id] = c;
        }
    }
    catch(const exception& ex)
    {
        R_LOG_WARNING("Couldn't read %s, starting with no camera reboots kept: %s", _path.c_str(), ex.what());
        _cameras.clear();
    }
}

void r_camera_reboots::_save() const
{
    json cameras = json::object();
    for(auto& [id, c] : _cameras)
    {
        json jc;
        jc["auto"] = c.setting.is_null() ? json(nullptr) : json(c.setting.value());
        jc["after_min"] = c.after_min.is_null() ? json(nullptr) : json(c.after_min.value());
        jc["paused"] = c.paused;
        jc["streak_from_ms"] = c.streak_from_ms;
        json h = json::array();
        for(auto& r : c.history)
            h.push_back({{"at_ms", r.at_ms}, {"trigger", r.trigger}, {"result", r.result}, {"message", r.message},
                         {"video_back_ms", r.video_back_ms.is_null() ? json(nullptr) : json(r.video_back_ms.value())}});
        jc["history"] = h;
        cameras[id] = jc;
    }
    json j;
    j["cameras"] = cameras;
    auto text = j.dump();
    try
    {
        r_fs::atomic_write_file((const uint8_t*)text.data(), text.size(), _path);
    }
    catch(const exception& ex)
    {
        R_LOG_ERROR("Couldn't save camera reboots to %s: %s", _path.c_str(), ex.what());
    }
}
