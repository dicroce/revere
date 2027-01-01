#include "r_vss/r_export_jobs.h"
#include "r_utils/r_file.h"
#include "r_utils/r_logger.h"
#include <algorithm>
#include <filesystem>
#include <system_error>
#include <utility>
#include <vector>

using namespace r_vss;
using namespace r_utils;
using namespace std;
namespace fs = std::filesystem;

// Whether r_uuid::generate() makes such names: in capitals on macOS.
static bool _is_id(const string& name)
{
    if(name.size() != 36)
        return false;
    for(size_t i = 0; i < name.size(); ++i)
    {
        const char c = name[i];
        const bool dash = i == 8 || i == 13 || i == 18 || i == 23;
        if(dash ? c != '-' : !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')))
            return false;
    }
    return true;
}

r_export_jobs::r_export_jobs(const string& exports_path, function<uint64_t()> free_bytes) :
    _exports_path(exports_path),
    _downloaded_path(exports_path + PATH_SLASH + ".revere-downloaded"),
    _free_bytes(std::move(free_bytes))
{
    // Left there when Revere was killed, or the computer went off.
    forget_all_downloaded();
}

bool r_export_jobs::admit(const string& id, const string& file_name, size_t max_running)
{
    lock_guard<mutex> lock(_mutex);
    const auto running = count_if(_jobs.begin(), _jobs.end(), [](const auto& j) { return j.second.percent_complete < 100; });
    if((size_t)running >= max_running)
        return false;
    auto& j = _jobs[id];
    j.file_name = file_name;
    j.path = _exports_path + PATH_SLASH + file_name;
    return true;
}

void r_export_jobs::set_percent(const string& id, int percent, time_point now)
{
    lock_guard<mutex> lock(_mutex);
    auto it = _jobs.find(id);
    if(it != _jobs.end())
        it->second.percent_complete = min(percent, 99);
    _forget_old(now);
}

void r_export_jobs::finished(const string& id, bool failed, time_point now)
{
    lock_guard<mutex> lock(_mutex);
    auto it = _jobs.find(id);
    if(it != _jobs.end())
    {
        it->second.percent_complete = 100;
        it->second.completed_at = now;
        it->second.failed = failed;
    }
    for(it = _jobs.begin(); it != _jobs.end(); )
    {
        const auto& j = it->second;
        if(j.percent_complete == 100 && j.downloads == 0 && !j.keep_until && j.completed_at < now - chrono::minutes(5))
            it = _jobs.erase(it);
        else
            ++it;
    }
}

optional<r_export_jobs::state> r_export_jobs::find(const string& id) const
{
    lock_guard<mutex> lock(_mutex);
    auto it = _jobs.find(id);
    if(it == _jobs.end())
        return nullopt;
    return it->second;
}

optional<string> r_export_jobs::download_began(const string& id)
{
    lock_guard<mutex> lock(_mutex);
    auto it = _jobs.find(id);
    // One that failed left no file: what has its name is an earlier export's.
    if(it == _jobs.end() || it->second.failed)
        return nullopt;
    auto& j = it->second;

    error_code ec;
    if(j.path == _exports_path + PATH_SLASH + j.file_name)
    {
        // The id is one this recorder made (r_uuid), never the client's words.
        const auto kept = _downloaded_path + PATH_SLASH + id;
        fs::create_directories(fs::u8path(_downloaded_path), ec);
        fs::rename(fs::u8path(j.path), fs::u8path(kept), ec);
        if(!ec)
            j.path = kept;
        else if(r_fs::file_exists(j.path))
            R_LOG_WARNING("Couldn't move an export to be downloaded, %s: %s", j.path.c_str(), ec.message().c_str());
    }
    if(!r_fs::file_exists(j.path))
        return nullopt;
    ++j.downloads;
    return j.path;
}

void r_export_jobs::download_ended(const string& id, bool whole, time_point now)
{
    lock_guard<mutex> lock(_mutex);
    auto it = _jobs.find(id);
    if(it == _jobs.end())
        return;
    --it->second.downloads;
    it->second.keep_until = now + (whole ? KEPT_AFTER_DOWNLOAD : KEPT_TO_RETRY);
}

void r_export_jobs::forget_old(time_point now)
{
    lock_guard<mutex> lock(_mutex);
    _forget_old(now);
}

void r_export_jobs::forget_all_downloaded()
{
    lock_guard<mutex> lock(_mutex);
    for(auto it = _jobs.begin(); it != _jobs.end(); )
    {
        auto j = it++;
        if(j->second.keep_until)
            _forget(j);
    }
    _remove_left_behind();
}

// Called with _mutex held. Only what download_began() put there, and then the folder if that leaves it empty.
void r_export_jobs::_remove_left_behind()
{
    const auto folder = fs::u8path(_downloaded_path);
    error_code ec;
    if(!fs::is_directory(fs::symlink_status(folder, ec)))
        return;
    vector<fs::path> left;
    for(fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
    {
        error_code unknown;
        if(fs::is_regular_file(it->symlink_status(unknown)) && _is_id(it->path().filename().u8string()))
            left.push_back(it->path());
    }
    for(auto& path : left)
        if(!fs::remove(path, ec) && ec)
            R_LOG_WARNING("Couldn't remove a downloaded export, %s: %s", path.u8string().c_str(), ec.message().c_str());
    fs::remove(folder, ec);   // refused when something else is in it
}

// Called with _mutex held.
void r_export_jobs::_forget_old(time_point now)
{
    const auto kept = [](const auto& j) { return j.second.downloads == 0 && j.second.keep_until; };
    for(auto it = _jobs.begin(); it != _jobs.end(); )
    {
        auto j = it++;
        if(kept(*j) && *j->second.keep_until <= now)
            _forget(j);
    }
    if(none_of(_jobs.begin(), _jobs.end(), kept))
        return;

    // Too little room: the one that would go first goes now, and so on. Counted here, since a disk may take a while to
    // show what was freed.
    for(auto free = _free_bytes(); free < MIN_FREE_BYTES; )
    {
        auto first = _jobs.end();
        for(auto it = _jobs.begin(); it != _jobs.end(); ++it)
            if(kept(*it) && (first == _jobs.end() || *it->second.keep_until < *first->second.keep_until))
                first = it;
        if(first == _jobs.end())
            break;
        free += _forget(first);
    }
}

// Called with _mutex held. How many bytes that frees.
uint64_t r_export_jobs::_forget(jobs::iterator it)
{
    const auto name = it->second.path;
    const auto path = fs::u8path(name);
    _jobs.erase(it);
    // One that couldn't be moved to be downloaded: another export may have that name by now.
    if(path.parent_path() != fs::u8path(_downloaded_path))
        return 0;
    error_code ec;
    const auto size = fs::file_size(path, ec);
    const uint64_t freed = ec ? 0 : (uint64_t)size;
    fs::remove(path, ec);
    if(ec)
        R_LOG_WARNING("Couldn't remove a downloaded export, %s: %s", name.c_str(), ec.message().c_str());
    return ec ? 0 : freed;
}
