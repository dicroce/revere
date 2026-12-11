#include "r_vss/r_self_updater.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_file.h"
#include "r_utils/r_logger.h"
#include "r_utils/3rdparty/json/json.h"
#include <chrono>
#include <cstdlib>
#include <cstring>
#ifndef IS_WINDOWS
#include <unistd.h>
#endif

using namespace r_vss;
using namespace r_utils;
using namespace std;
using json = nlohmann::json;

static const int64_t CHECK_EVERY_MS = 24LL * 60 * 60 * 1000;

bool r_vss::self_update_enabled()
{
    static const bool enabled = [] {
        auto v = getenv("REVERE_SELF_UPDATE");
        return v && strcmp(v, "1") == 0;
    }();
    return enabled;
}

static string _parent(const string& path)
{
    auto slash = path.find_last_of('/');
    return slash == string::npos ? string(".") : (slash == 0 ? string("/") : path.substr(0, slash));
}

static bool _folder_writable(const string& appimage)
{
    if(appimage.empty())
        return false;
#ifdef IS_WINDOWS
    return true;
#else
    return access(_parent(appimage).c_str(), W_OK) == 0;
#endif
}

static string _skip_path(const string& state_dir)
{
    return state_dir.empty() ? string() : state_dir + "/self_update_skipped";
}

static string _read_text(const string& path)
{
    try
    {
        if(path.empty() || !r_fs::file_exists(path))
            return string();
        auto bytes = r_fs::read_file(path);
        string s(bytes.begin(), bytes.end());
        while(!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
            s.pop_back();
        return s;
    }
    catch(const std::exception&)
    {
        return string();
    }
}

static void _write_text(const string& path, const string& text)
{
    r_fs::atomic_write_file((const uint8_t*)text.data(), text.size(), path);
}

r_self_updater::r_self_updater(const deps& d) :
    _d(d)
{
    _status.kind = d.kind;
    _status.running = d.running;
    _status.skipped = _read_text(_skip_path(d.state_dir));
    if(!d.appimage.empty())
    {
        auto j = json::parse(_read_text(d.appimage + ".rolled_back"), nullptr, false);
        if(j.is_object() && j.contains("version") && j["version"].is_string())
        {
            _status.rolled_back = j["version"].get<string>();
            auto back_to = (j.contains("back_to") && j["back_to"].is_string()) ? j["back_to"].get<string>() : string("the previous version");
            _status.rolled_back_detail = "Revere " + _status.rolled_back + " didn't start properly, so " + back_to + " is back.";
        }
    }
}

r_self_updater::~r_self_updater()
{
    if(_thread.joinable())
        _thread.join();
}

int64_t r_self_updater::_now() const
{
    if(_d.now_ms)
        return _d.now_ms();
    return chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
}

// One piece of work at a time, on its own thread; the caller holds _lock and has checked !_busy.
void r_self_updater::_start(function<void()> work)
{
    if(_thread.joinable())
        _thread.join();   // finished: _busy is false
    _busy = true;
    _thread = thread([this, work]() {
        work();
        lock_guard<mutex> g(_lock);
        _busy = false;
        _idle.notify_all();
    });
}

void r_self_updater::check()
{
    lock_guard<mutex> g(_lock);
    if(_busy || !checks_for_updates(_d.kind))
        return;
    _status.checking = true;
    _start([this]() { _run_check(); });
}

void r_self_updater::check_if_due()
{
    int64_t last;
    {
        lock_guard<mutex> g(_lock);
        last = _status.checked_at_ms;
    }
    if(last == 0 || _now() - last >= CHECK_EVERY_MS)
        check();
}

void r_self_updater::_run_check()
{
    string skipped;
    {
        lock_guard<mutex> g(_lock);
        // A version that rolled back isn't offered again; a newer one is.
        skipped = _status.rolled_back.empty() ? _status.skipped : _status.rolled_back;
    }
    r_update_check c;
    try
    {
        c = check_for_update(_d.fetch, _d.feed, _d.keys, _d.running, _d.kind, _d.platform, _d.arch, skipped);
    }
    catch(const std::exception& e)
    {
        c.state = r_update_state::failed;
        c.detail = e.what();
    }
    // Installing replaces the AppImage, beside which the download is written: its folder must be writable.
    if(c.can_install && !_folder_writable(_d.appimage))
    {
        c.can_install = false;
        c.manual = "Revere can't replace its AppImage" + (_d.appimage.empty() ? string() : " in " + _parent(_d.appimage)) +
                   ": download the new one from the release page.";
    }
    if(c.state == r_update_state::failed)
        R_LOG_INFO("Self-update: couldn't check for a new version: %s", c.detail.c_str());
    else if(c.state == r_update_state::available)
        R_LOG_INFO("Self-update: version %s is out (%s)", c.version.c_str(), c.can_install ? "can install" : "by hand");

    lock_guard<mutex> g(_lock);
    _status.check = c;
    _status.checking = false;
    _status.checked_at_ms = _now();
}

r_self_update_status r_self_updater::status() const
{
    lock_guard<mutex> g(_lock);
    return _status;
}

bool r_self_updater::install(const string& version, string& why)
{
    lock_guard<mutex> g(_lock);
    if(_status.restart_needed)
    {
        why = "A new version is already in place: restart Revere to start it.";
        return false;
    }
    if(_busy)
    {
        why = _status.installing ? "It's already installing." : "It's still checking for a new version: try again in a moment.";
        return false;
    }
    const auto& c = _status.check;
    if(c.state != r_update_state::available || c.version != version)
    {
        why = "Version " + version + " isn't the one on offer: check again.";
        return false;
    }
    if(!c.can_install || _d.appimage.empty())
    {
        why = "This Revere can't install its own updates: " + (c.manual.empty() ? string("see the release page.") : c.manual);
        return false;
    }
    _status.installing = true;
    _status.install_error.clear();
    auto offer = c;
    _start([this, offer]() { _run_install(offer); });
    return true;
}

void r_self_updater::_run_install(r_update_check offer)
{
    // Downloaded beside the AppImage, so the swap is a rename on one filesystem.
    auto fresh = _d.appimage + ".download";
    string err = download_update_asset(_d.fetch, _d.feed, offer.version, offer.asset, fresh);
    if(err.empty())
        err = swap_appimage(_d.appimage, fresh);
    if(err.empty())
        err = begin_update_trial(_d.appimage, _d.running, offer.version);
    if(!err.empty())
    {
        try
        {
            if(r_fs::file_exists(fresh))
                r_fs::remove_file(fresh);
        }
        catch(const std::exception&) {}
        R_LOG_ERROR("Self-update: couldn't install version %s: %s", offer.version.c_str(), err.c_str());
    }
    else
        R_LOG_INFO("Self-update: version %s is in place; a restart starts it", offer.version.c_str());

    lock_guard<mutex> g(_lock);
    _status.installing = false;
    _status.install_error = err;
    _status.restart_needed = err.empty();
}

bool r_self_updater::skip(const string& version, string& why)
{
    auto path = _skip_path(_d.state_dir);
    if(path.empty())
    {
        why = "There's nowhere to keep that.";
        return false;
    }
    try
    {
        if(version.empty())
        {
            if(r_fs::file_exists(path))
                r_fs::remove_file(path);
        }
        else
            _write_text(path, version + "\n");
    }
    catch(const std::exception& e)
    {
        why = string("Couldn't keep that: ") + e.what();
        return false;
    }
    lock_guard<mutex> g(_lock);
    _status.skipped = version;
    // What's on offer now: the skipped version isn't.
    if(!version.empty() && _status.check.state == r_update_state::available && _status.check.version == version)
    {
        _status.check = r_update_check();
        _status.check.state = r_update_state::up_to_date;
    }
    return true;
}

void r_self_updater::wait_idle()
{
    unique_lock<mutex> g(_lock);
    _idle.wait(g, [this]() { return !_busy; });
}

static string _trial_path(const string& appimage)
{
    return appimage + ".trial";
}

string r_vss::begin_update_trial(const string& appimage, const string& from_version, const string& to_version)
{
    try
    {
        _write_text(_trial_path(appimage), json{{"from", from_version}, {"to", to_version}, {"starts", 0}}.dump());
        if(r_fs::file_exists(appimage + ".rolled_back"))
            r_fs::remove_file(appimage + ".rolled_back");   // a new attempt
        return string();
    }
    catch(const std::exception& e)
    {
        return string("couldn't start the trial: ") + e.what();
    }
}

bool r_vss::update_trial_on_start(const string& appimage, string& detail)
{
    auto path = _trial_path(appimage);
    auto text = _read_text(path);
    if(text.empty())
        return false;
    auto t = json::parse(text, nullptr, false);
    int starts = (t.is_object() && t.contains("starts") && t["starts"].is_number_integer()) ? t["starts"].get<int>() : 1;
    auto to = (t.is_object() && t.contains("to") && t["to"].is_string()) ? t["to"].get<string>() : string("the new version");
    auto from = (t.is_object() && t.contains("from") && t["from"].is_string()) ? t["from"].get<string>() : string("the previous version");
    if(starts < 1)
    {
        // The new version's first start: it has until update_trial_ok() to show it runs.
        t["starts"] = starts + 1;
        try
        {
            _write_text(path, t.dump());
        }
        catch(const std::exception&) {}
        detail = "Trying version " + to + ".";
        return false;
    }
    // It started before and never confirmed: go back.
    auto err = restore_appimage(appimage);
    try
    {
        r_fs::remove_file(path);
    }
    catch(const std::exception&) {}
    if(!err.empty())
    {
        detail = "Version " + to + " didn't start properly, and " + from + " couldn't be put back: " + err;
        return false;
    }
    try
    {
        _write_text(appimage + ".rolled_back", json{{"version", to}, {"back_to", from}}.dump());
    }
    catch(const std::exception&) {}
    detail = "Version " + to + " didn't start properly, so " + from + " is back.";
    return true;
}

void r_vss::update_trial_ok(const string& appimage, const string& running_version)
{
    auto path = _trial_path(appimage);
    auto t = json::parse(_read_text(path), nullptr, false);
    if(!t.is_object() || !t.contains("to") || !t["to"].is_string())
        return;
    auto to = t["to"].get<string>();
    // Only this version's trial: one for the next version was written by an install while this one ran.
    if(to != running_version && to != release_base_version(running_version))
        return;
    try
    {
        r_fs::remove_file(path);
        R_LOG_INFO("Self-update: version %s runs; its trial is over", to.c_str());
    }
    catch(const std::exception&) {}
}
