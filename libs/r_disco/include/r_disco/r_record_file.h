#ifndef r_disco_r_record_file_h
#define r_disco_r_record_file_h

#include "r_disco/r_camera.h"
#include "r_utils/r_recording_file.h"
#include <algorithm>
#include <cctype>
#include <functional>
#include <string>
#include <vector>

// Two cameras must never write one recording file. A camera's record_file_path is either a bare file name (kept in
// the video directory) or a full path, so two spellings can name one file.

namespace r_disco
{

namespace record_file_detail
{

inline std::string normalized(std::string p)
{
    std::replace(p.begin(), p.end(), '\\', '/');
#if defined(IS_WINDOWS) || defined(IS_MACOS)
    std::transform(p.begin(), p.end(), p.begin(), [](unsigned char c) { return (char)std::tolower(c); });
#endif
    return p;
}

inline bool has_dir(const std::string& p) { return p.find('/') != std::string::npos; }

inline std::string leaf(const std::string& p) { return p.substr(p.find_last_of('/') + 1); }

// The directory a full path sits in, by its last name ("" when there is none).
inline std::string parent_name(const std::string& p)
{
    auto end = p.find_last_of('/');
    if(end == std::string::npos || end == 0)
        return std::string();
    auto begin = p.find_last_of('/', end - 1);
    return p.substr(begin == std::string::npos ? 0 : begin + 1, end - (begin == std::string::npos ? 0 : begin + 1));
}

}

// True when both name one recording file. A bare name is the same as a full path to that name in a "video"
// directory (where a bare name lives).
inline bool same_record_file(const std::string& a, const std::string& b)
{
    using namespace record_file_detail;
    auto x = normalized(a), y = normalized(b);
    if(x.empty() || y.empty())
        return false;
    if(x == y)
        return true;
    if(has_dir(x) == has_dir(y))
        return false;
    const auto& bare = has_dir(x) ? y : x;
    const auto& full = has_dir(x) ? x : y;
    return leaf(full) == bare && parent_name(full) == "video";
}

// Whether recordings of these two paths would be one, or be in each other's way: kept in one file (r_utils::recording_file:
// "Garage" is kept in "Garage.nts"), or of one name, which the motion and picture files beside them are named after. For a
// camera being added; two that are there already go on as they are (record_file_blocked_by).
inline bool same_recording(const std::string& a, const std::string& b)
{
    if(a.empty() || b.empty())
        return false;
    auto name = [](const std::string& p) {
        const auto slash = p.find_last_of("/\\"), dot = p.rfind('.');
        return (dot == std::string::npos || (slash != std::string::npos && dot < slash)) ? p : p.substr(0, dot);
    };
    return same_record_file(r_utils::recording_file(a), r_utils::recording_file(b)) || same_record_file(name(a), name(b));
}

// The camera in `assigned`, other than `except_id`, that records to `path` (nullptr when none does).
inline const r_camera* record_file_owner(const std::vector<r_camera>& assigned, const std::string& path, const std::string& except_id)
{
    for(const auto& c : assigned)
    {
        if(c.id == except_id || c.state != "assigned" || c.record_file_path.is_null())
            continue;
        if(same_recording(c.record_file_path.value(), path))
            return &c;
    }
    return nullptr;
}

// The file a camera that records to `path` keeps its smaller stream in: "front_door_sub.nts" beside "front_door.nts".
inline std::string substream_file_path(const std::string& path)
{
    auto slash = path.find_last_of("/\\");
    auto dot = path.rfind('.');
    if(dot == std::string::npos || (slash != std::string::npos && dot < slash))
        return path + "_sub";
    return path.substr(0, dot) + "_sub" + path.substr(dot);
}

// The camera in `assigned`, other than `except_id`, that keeps its smaller stream in `path` (nullptr when none does).
inline const r_camera* substream_file_owner(const std::vector<r_camera>& assigned, const std::string& path, const std::string& except_id)
{
    for(const auto& c : assigned)
    {
        if(c.id == except_id || c.state != "assigned" || c.record_file_path.is_null() || !substream_on(c))
            continue;
        if(same_recording(substream_file_path(c.record_file_path.value()), path))
            return &c;
    }
    return nullptr;
}

// The camera in `assigned`, other than `except_id`, that a new recording at `path` would clash with (nullptr when none):
// it records there, or one of the two would keep its smaller stream in the other's recording, now or once that is
// turned on. "Front door" and "Front door sub" are such a pair.
inline const r_camera* new_record_file_clash(const std::vector<r_camera>& assigned, const std::string& path, const std::string& except_id)
{
    if(auto owner = record_file_owner(assigned, path, except_id))
        return owner;
    for(const auto& c : assigned)
    {
        if(c.id == except_id || c.state != "assigned" || c.record_file_path.is_null())
            continue;
        if(same_recording(substream_file_path(c.record_file_path.value()), path) ||
           same_recording(c.record_file_path.value(), substream_file_path(path)))
            return &c;
    }
    return nullptr;
}

// The running camera that keeps `camera` from starting: another assigned camera on the same file that is_running
// (nullptr when none; two cameras on one file block the second only while the first runs).
inline const r_camera* record_file_blocked_by(const std::vector<r_camera>& assigned, const r_camera& camera, const std::function<bool(const std::string&)>& is_running)
{
    if(camera.record_file_path.is_null())
        return nullptr;
    for(const auto& c : assigned)
    {
        if(c.id == camera.id || c.state != "assigned" || c.record_file_path.is_null() || !is_running(c.id))
            continue;
        if(same_record_file(c.record_file_path.value(), camera.record_file_path.value()))
            return &c;
    }
    return nullptr;
}

}

#endif
