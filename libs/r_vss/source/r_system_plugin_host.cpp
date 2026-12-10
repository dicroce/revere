
#include "r_vss/r_system_plugin_host.h"
#include "r_vss/r_frame_feeds.h"
#include "r_vss/r_talk_manager.h"
#include <set>
#include <algorithm>
#include "r_utils/3rdparty/json/json.h"
#include <cstddef>
#include <cstring>
#include <mutex>
#include <map>
#include "r_vss/r_motion_event_plugin_host.h"
#include "r_utils/r_dynamic_library.h"
#include "r_utils/r_file.h"
#include "r_utils/3rdparty/json/json.h"
#include "r_utils/r_logger.h"
#include <chrono>
#include <cstdlib>
#include <filesystem>

using namespace r_vss;
using namespace r_utils;
namespace fs = std::filesystem;

namespace
{

// An id for the log: at most 64 printable ASCII characters, or "?" for anything else.
std::string _log_id(const nlohmann::json& v)
{
    if(!v.is_string())
        return "?";
    auto s = v.get<std::string>();
    if(s.empty() || s.size() > 64)
        return "?";
    for(unsigned char ch : s)
        if(ch < 0x20 || ch > 0x7e)
            return "?";
    return s;
}

const char* const SETUP_KINDS[] = {"set", "do", "add", "edit", "remove"};

bool _is_setup_change(const nlohmann::json& j)
{
    for(auto k : SETUP_KINDS)
        if(j.contains(k))
            return true;
    return false;
}

// What the log says of an action. One from a status message is its id, as the plugin offered it. A JSON one (a setup
// change, or the cloud's) is its kind and ids only: what it sets, the camera and the item, never a value.
std::string _describe_action(const std::string& action)
{
    auto j = nlohmann::json::parse(action, nullptr, false);
    if(!j.is_object())
    {
        // The first 64 characters, any that aren't printable ASCII as '?'.
        std::string s = action.substr(0, 64);
        for(auto& ch : s)
            if((unsigned char)ch < 0x20 || (unsigned char)ch > 0x7e)
                ch = '?';
        return action.size() > 64 ? s + "..." : s;
    }
    std::string s;
    for(auto k : {"set", "do", "add", "edit", "remove", "action"})
        if(j.contains(k))
            s += std::string(s.empty() ? "" : " ") + k + " " + _log_id(j[k]);
    if(s.empty())
        s = "a JSON action";
    for(auto k : {"camera", "item"})
        if(j.contains(k))
            s += std::string(" ") + k + " " + _log_id(j[k]);
    if(j.contains("from"))
        s += " from " + _log_id(j["from"]);
    return s;
}

int64_t _steady_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

}

// C API function pointer types
typedef const char* (*get_system_plugin_guid_func)();
typedef r_system_plugin_handle (*load_system_plugin_func)(const char*, void*);
typedef void (*start_system_plugin_func)(r_system_plugin_handle);
typedef void (*stop_system_plugin_func)(r_system_plugin_handle);
typedef void (*destroy_system_plugin_func)(r_system_plugin_handle);
typedef bool (*system_plugin_enabled_func)(r_system_plugin_handle);
typedef void (*system_plugin_set_enabled_func)(r_system_plugin_handle, bool);
typedef const char* (*system_plugin_get_status_func)(r_system_plugin_handle);
typedef const char* (*system_plugin_get_status_message_func)(r_system_plugin_handle);
typedef const char* (*get_system_plugin_version_func)();
typedef uint32_t (*get_system_plugin_api_version_func)();
typedef void (*system_plugin_set_api_result_cb_func)(r_system_plugin_handle, system_plugin_api_result_cb, void*);
typedef void (*system_plugin_cameras_changed_func)(r_system_plugin_handle);

void r_system_plugin_host::_api_result_bridge(const char* name, const char* json, void* user_data)
{
    auto sink = static_cast<result_sink*>(user_data);
    r_call_gate_scope call(sink->calls);
    if(call.entered())
        sink->host->_on_api_result(name, json);
}

// One live-frame feed a plugin holds: its r_frame_feeds id, and the frame its
// last next_frame returned, whose data stays valid until the next call.
struct r_frame_subscription
{
    uint64_t id {0};
    std::string camera_id;
    r_feed_frame current;
};

// A plugin's live-frame functions (r_system_plugin_host_api), and its feeds.
struct r_system_plugin_host::frame_api
{
    // A feed's bound is raised to this, so a key frame always fits; and a plugin has at
    // most MAX_FEEDS feeds, each holding up to its bound.
    static constexpr size_t MIN_FEED_BYTES = 1024 * 1024;
    static constexpr size_t MAX_FEEDS = 16;

    r_frame_feeds* feeds {nullptr};
    std::function<bool(const std::string&)> camera_recording;
    std::string guid;
    r_system_plugin_host_api table {};
    // The calls the plugin is inside. For a plugin left loaded (stuck) the gate is closed before the host goes and this
    // object is never freed: what the plugin calls afterwards is refused here, without touching the host, feeds or talk.
    r_call_gate calls;
    // The host, for the plugin-state calls; it outlives the calls the gate lets in.
    r_system_plugin_host* owner {nullptr};
    // Revere's pressure JSON, and the lock it is set under (set_pressure_source may come after the plugin has its table).
    std::mutex pressure_lock;
    std::function<std::string()> pressure;
    // The plugin's feeds by handle. next() holds its own reference while it reads, so an
    // unsubscribe from another thread meanwhile only drops the map's: the last one frees it.
    std::mutex lock;
    std::map<r_frame_subscription*, std::shared_ptr<r_frame_subscription>> subs;
    // Talking to cameras (version 5): the manager, and the plugin's open talks, closed when it stops.
    r_talk_manager* talk {nullptr};
    std::set<uint64_t> talks;

    static int talk_capable(void* host, const char* camera_id)
    {
        auto api = static_cast<frame_api*>(host);
        r_call_gate_scope call(api->calls);
        if(!call.entered())
            return 0;
        if(!api->talk || !camera_id)
            return 0;
        return api->talk->talk_capable(camera_id);
    }

    static r_talk_handle talk_open(void* host, const char* camera_id, int* error)
    {
        auto api = static_cast<frame_api*>(host);
        int why = R_TALK_UNAVAILABLE;
        uint64_t id = 0;
        r_call_gate_scope call(api->calls);
        if(call.entered() && api->talk && camera_id)
            id = api->talk->open(camera_id, why);
        if(id == 0)
        {
            if(error)
                *error = why;
            return nullptr;
        }
        {
            std::lock_guard<std::mutex> g(api->lock);
            api->talks.insert(id);
        }
        if(error)
            *error = 0;
        // The handle is the talk's id (never 0), not a pointer to anything.
        return reinterpret_cast<r_talk_handle>(static_cast<uintptr_t>(id));
    }

    static int talk_push(void* host, r_talk_handle handle, const char* codec, int rate, const uint8_t* data, size_t size)
    {
        auto api = static_cast<frame_api*>(host);
        auto id = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
        r_call_gate_scope call(api->calls);
        if(!call.entered())
            return R_TALK_ENDED_CLOSED;
        {
            std::lock_guard<std::mutex> g(api->lock);
            if(!api->talk || !codec || api->talks.count(id) == 0)
                return R_TALK_ENDED_CLOSED;
        }
        return api->talk->push(id, codec, rate, data, size);
    }

    static void talk_close(void* host, r_talk_handle handle)
    {
        auto api = static_cast<frame_api*>(host);
        auto id = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(handle));
        r_call_gate_scope call(api->calls);
        if(!call.entered())
            return;
        {
            std::lock_guard<std::mutex> g(api->lock);
            if(api->talks.erase(id) == 0)
                return;
        }
        if(api->talk)
            api->talk->close(id);
    }

    static r_frame_subscription_handle subscribe(void* host, const char* camera_id, const char* stream, uint32_t media, size_t max_queued_bytes)
    {
        return subscribe_from(host, camera_id, stream, media, max_queued_bytes, 0);
    }

    static r_frame_subscription_handle subscribe_from(void* host, const char* camera_id, const char* stream, uint32_t media, size_t max_queued_bytes, uint32_t flags)
    {
        if((flags & ~(uint32_t)R_SUBSCRIBE_FROM_NEWEST_KEY) != 0)
            return nullptr;
        bool from_newest_key = (flags & R_SUBSCRIBE_FROM_NEWEST_KEY) != 0;
        auto api = static_cast<frame_api*>(host);
        if(!api)
            return nullptr;
        r_call_gate_scope call(api->calls);
        if(!call.entered())
            return nullptr;
        if(!camera_id || !api->feeds)
            return nullptr;
        std::string camera = camera_id;
        std::string s = stream ? stream : "";
        if(api->camera_recording && !api->camera_recording(camera))
            return nullptr;
        if(max_queued_bytes != 0 && max_queued_bytes < MIN_FEED_BYTES)
            max_queued_bytes = MIN_FEED_BYTES;
        r_frame_subscription* sub = nullptr;
        {
            // Checked and added under one lock, so concurrent subscribes can't pass the cap.
            std::lock_guard<std::mutex> g(api->lock);
            if(api->subs.size() >= MAX_FEEDS)
            {
                R_LOG_WARNING("System plugin %s: no frame feed for camera %s: it has %zu already", api->guid.c_str(), camera.c_str(), api->subs.size());
                return nullptr;
            }
            auto id = api->feeds->subscribe(camera, s, media, max_queued_bytes, from_newest_key);
            if(id == 0)
                return nullptr;
            auto owned = std::make_shared<r_frame_subscription>();
            owned->id = id;
            owned->camera_id = camera;
            sub = owned.get();
            api->subs[sub] = std::move(owned);
        }
        R_LOG_INFO("System plugin %s: frame feed for camera %s (%s%s%s%s)", api->guid.c_str(), camera.c_str(),
                   s.empty() ? "main" : s.c_str(), (media & R_FRAME_VIDEO) ? ", video" : "", (media & R_FRAME_AUDIO) ? ", audio" : "",
                   from_newest_key ? ", from the newest key frame" : "");
        return sub;
    }

    static int next(void* host, r_frame_subscription_handle sub, int timeout_ms, r_frame* frame)
    {
        auto api = static_cast<frame_api*>(host);
        if(!api)
            return -1;
        r_call_gate_scope call(api->calls);
        if(!call.entered())
            return -1;
        if(!sub || !frame || !api->feeds)
            return -1;
        std::shared_ptr<r_frame_subscription> s;
        {
            std::lock_guard<std::mutex> g(api->lock);
            auto it = api->subs.find(sub);
            if(it == api->subs.end())
                return -1;   // unsubscribed
            s = it->second;
        }
        auto r = api->feeds->next(s->id, timeout_ms, s->current);
        if(r != 1)
            return r;
        // Only the fields that fit in the plugin's r_frame: an older plugin's is smaller.
        auto fits = [frame](size_t offset, size_t size) { return frame->struct_size >= offset + size; };
        auto& c = s->current;
        if(fits(offsetof(r_frame, flags), sizeof(frame->flags))) frame->flags = c.flags;
        if(fits(offsetof(r_frame, ts), sizeof(frame->ts))) frame->ts = c.ts;
        if(fits(offsetof(r_frame, data), sizeof(frame->data))) frame->data = c.data.data();
        if(fits(offsetof(r_frame, size), sizeof(frame->size))) frame->size = c.data.size();
        if(fits(offsetof(r_frame, codec_name), sizeof(frame->codec_name))) frame->codec_name = c.codec_name.c_str();
        if(fits(offsetof(r_frame, codec_params), sizeof(frame->codec_params))) frame->codec_params = c.codec_params.c_str();
        if(fits(offsetof(r_frame, stream), sizeof(frame->stream))) frame->stream = c.stream.c_str();
        return 1;
    }

    // Copies json into buf as snprintf does and returns its full length.
    static int copy_out(const std::string& json, char* buf, size_t capacity)
    {
        if(buf && capacity > 0)
        {
            const size_t n = (std::min)(json.size(), capacity - 1);
            memcpy(buf, json.data(), n);
            buf[n] = '\0';
        }
        return (int)json.size();
    }

    static int set_plugin_state(void* host, const char* state_json)
    {
        auto api = static_cast<frame_api*>(host);
        if(!api)
            return -1;
        r_call_gate_scope call(api->calls);
        if(!call.entered())
            return -1;
        if(!api->owner || !state_json || api->guid.empty())
            return -1;
        // A plugin that is disabled, or stopping, has no state to tell: what it says is not true of it now.
        if(!api->owner->_may_publish_state(api->guid))
            return -1;
        const int r = api->owner->_states.set(api->guid, state_json);
        if(r != 0)
            R_LOG_WARNING("System plugin %s: its state was refused (not a JSON object, or over %zu bytes); the last one stays", api->guid.c_str(), r_plugin_states::MAX_STATE_BYTES);
        return r;
    }

    static int get_plugin_states(void* host, char* buf, size_t capacity)
    {
        auto api = static_cast<frame_api*>(host);
        if(!api)
            return -1;
        r_call_gate_scope call(api->calls);
        if(!call.entered())
            return -1;
        if(!api->owner || api->guid != PLUGIN_STATES_READER_GUID)
            return -1;
        return copy_out(api->owner->_states.json(), buf, capacity);
    }

    static int plugin_action(void* host, const char* plugin_guid, const char* action_json, char* result, size_t capacity)
    {
        auto api = static_cast<frame_api*>(host);
        if(!api)
            return -1;
        r_call_gate_scope call(api->calls);
        if(!call.entered())
            return -1;
        if(!api->owner)
            return -1;
        if(api->guid != PLUGIN_STATES_READER_GUID)
            return copy_out("{\"error\":\"not allowed\",\"ok\":false}", result, capacity);
        return copy_out(api->owner->plugin_action(plugin_guid ? plugin_guid : "", action_json ? action_json : ""), result, capacity);
    }

    // Version 7: revere's pressure JSON (r_pressure.h), copied snprintf-style; -1 when revere has no source of it.
    static int get_pressure(void* host, char* buf, size_t capacity)
    {
        auto api = static_cast<frame_api*>(host);
        if(!api)
            return -1;
        r_call_gate_scope call(api->calls);
        if(!call.entered())
            return -1;
        std::function<std::string()> fn;
        {
            std::lock_guard<std::mutex> g(api->pressure_lock);
            fn = api->pressure;
        }
        if(!fn)
            return -1;
        std::string json;
        try
        {
            json = fn();
        }
        catch(const std::exception& e)
        {
            R_LOG_ERROR("System plugin %s: get_pressure failed: %s", api->guid.c_str(), e.what());
            return -1;
        }
        // An empty answer: revere's pressure is off (r_stream_keeper::pressure_enabled), so there is none to give.
        if(json.empty())
            return -1;
        return copy_out(json, buf, capacity);
    }

    static void unsubscribe(void* host, r_frame_subscription_handle sub)
    {
        auto api = static_cast<frame_api*>(host);
        if(!api || !sub)
            return;
        r_call_gate_scope call(api->calls);
        if(!call.entered())
            return;
        std::shared_ptr<r_frame_subscription> s;
        {
            std::lock_guard<std::mutex> g(api->lock);
            auto it = api->subs.find(sub);
            if(it == api->subs.end())
                return;
            s = std::move(it->second);
            api->subs.erase(it);
        }
        // Wakes a next() waiting on it, which still holds its own reference.
        if(api->feeds)
            api->feeds->unsubscribe(s->id);
        R_LOG_INFO("System plugin %s: frame feed for camera %s ended", api->guid.c_str(), s->camera_id.c_str());
    }
};

void r_system_plugin_host::_give_frames(plugin_info& p)
{
    // Without a frame source the table still carries get_pressure; its frame functions then find nothing.
    if((!_feeds && !_pressure) || !p.plugin_handle || !p.set_host_api_func || p.frames)
        return;
    auto api = std::make_shared<frame_api>();
    api->feeds = _feeds;
    api->camera_recording = _camera_recording;
    api->guid = p.guid;
    api->table.struct_size = sizeof(r_system_plugin_host_api);
    api->table.version = R_SYSTEM_PLUGIN_HOST_API_VERSION;
    api->table.host = api.get();
    api->table.subscribe_frames = &frame_api::subscribe;
    api->table.next_frame = &frame_api::next;
    api->table.unsubscribe = &frame_api::unsubscribe;
    api->table.subscribe_frames_from = &frame_api::subscribe_from;
    api->talk = _talk;
    api->table.talk_capable = &frame_api::talk_capable;
    api->table.talk_open = &frame_api::talk_open;
    api->table.talk_push = &frame_api::talk_push;
    api->table.talk_close = &frame_api::talk_close;
    api->table.set_plugin_state = &frame_api::set_plugin_state;
    api->table.get_plugin_states = &frame_api::get_plugin_states;
    api->table.plugin_action = &frame_api::plugin_action;
    api->owner = this;
    api->table.get_pressure = &frame_api::get_pressure;
    api->pressure = _pressure;
    p.frames = api;
    try
    {
        p.set_host_api_func(p.plugin_handle, &p.frames->table);
    }
    catch (const std::exception& e)
    {
        R_LOG_ERROR("Error giving system plugin %s its host functions: %s", p.name.c_str(), e.what());
    }
}

void r_system_plugin_host::set_talk_manager(r_talk_manager* talk)
{
    std::lock_guard<std::mutex> g(_ops_lock);
    _talk = talk;
}

void r_system_plugin_host::set_frame_source(r_frame_feeds* feeds, std::function<bool(const std::string&)> camera_recording)
{
    std::lock_guard<std::mutex> g(_ops_lock);
    _feeds = feeds;
    _camera_recording = std::move(camera_recording);
    for(auto p : _snapshot())
        _give_frames(*p);
}

void r_system_plugin_host::set_pressure_source(std::function<std::string()> pressure)
{
    std::lock_guard<std::mutex> g(_ops_lock);
    _pressure = std::move(pressure);
    for(auto p : _snapshot())
    {
        if(p->frames)
        {
            // Already has its table: give it the source.
            std::lock_guard<std::mutex> pg(p->frames->pressure_lock);
            p->frames->pressure = _pressure;
        }
        else
            _give_frames(*p);
    }
}

r_system_plugin_dirs r_vss::system_plugin_dirs(const std::string& exe_dir,
                                                const std::string& top_dir,
                                                const char* snap,
                                                const char* snap_user_common)
{
    r_system_plugin_dirs dirs;

    // Primary location: alongside the executable (inside $SNAP under the Snap).
    dirs.load.push_back(exe_dir + PATH_SLASH + "system_plugins");

    const std::string user_dir = top_dir + PATH_SLASH + "system_plugins";
    if(snap != nullptr && snap_user_common != nullptr && snap_user_common[0] != '\0')
    {
        // Under the Snap: plugins installed for this user, where the Snap may map code.
        dirs.load.push_back(std::string(snap_user_common) + PATH_SLASH + "system_plugins");
        dirs.unloadable = user_dir;
    }
    else
    {
        // User data directory for downloaded plugins
        // (Documents/revere/revere on Linux/macOS, LocalAppData/Revere on Windows)
        dirs.load.push_back(user_dir);
    }

    return dirs;
}

bool r_vss::signed_system_plugins_required()
{
#if defined(R_REQUIRE_SIGNED_PLUGINS) && R_REQUIRE_SIGNED_PLUGINS
    return true;
#else
    return false;
#endif
}

int r_vss::choose_system_plugin_copy(const std::vector<r_plugin_check_result>& checks, bool require_signed)
{
    for(int i = (int)checks.size() - 1; i >= 0; --i)
    {
        if(checks[i].ok())
            return i;
    }
    if(!require_signed && !checks.empty())
        return 0;
    return -1;
}

namespace
{

const std::string PLUGIN_EXT = r_utils::r_dynamic_library::extension();

bool _has_plugin_ext(const std::string& filename)
{
    return filename.size() > PLUGIN_EXT.size() &&
           filename.compare(filename.size() - PLUGIN_EXT.size(), PLUGIN_EXT.size(), PLUGIN_EXT) == 0;
}

std::string _plugin_name(const std::string& filename)
{
    return filename.substr(0, filename.size() - PLUGIN_EXT.size());
}

// A symbol from lib as F, or nullptr if it doesn't export one.
template<typename F>
F _symbol(r_utils::r_dynamic_library& lib, const char* name)
{
    try
    {
        return reinterpret_cast<F>(lib.resolve_symbol(name));
    }
    catch (...)
    {
        return nullptr;
    }
}

}

r_system_plugin_host::r_system_plugin_host(const std::string& top_dir)
    : r_system_plugin_host(top_dir,
                           system_plugin_dirs(r_fs::working_directory(), top_dir, getenv("SNAP"), getenv("SNAP_USER_COMMON")),
                           signed_system_plugins_required())
{
}

r_system_plugin_host::r_system_plugin_host(const std::string& top_dir, const r_system_plugin_dirs& dirs, bool require_signed)
    : _top_dir(top_dir),
      _user_dir(dirs.load.empty() ? std::string() : dirs.load.back()),
      _require_signed(require_signed)
{
    R_LOG_INFO("r_system_plugin_host constructor called with top_dir=%s", top_dir.c_str());

    if(_require_signed && trusted_plugin_keys().empty())
        R_LOG_ERROR("This build loads only signed system plugins but trusts no signing key, so none will load.");

    try
    {
        // A plugin left where this install can't load it (installed for the
        // Snap before it had a folder of its own): say where it belongs. Only a
        // hint, so nothing here may stop the real plugins loading: error_code
        // overloads throughout (a folder can stat but not list).
        if (!dirs.unloadable.empty())
        {
            std::error_code ec;
            fs::directory_iterator it(dirs.unloadable, ec), end;
            for (; !ec && it != end; it.increment(ec))
            {
                std::error_code fec;
                std::string filename = it->path().filename().string();
                if (it->is_regular_file(fec) && _has_plugin_ext(filename))
                {
                    R_LOG_ERROR("System plugin %s is in %s, where the Snap can't load it. Run its installer again, or move it to %s.",
                        filename.c_str(), dirs.unloadable.c_str(), dirs.load.back().c_str());
                }
            }
            if (ec && ec != std::errc::no_such_file_or_directory)
                R_LOG_WARNING("Could not check %s for left-over system plugins: %s", dirs.unloadable.c_str(), ec.message().c_str());
        }

        // Every copy of each plugin file, in scan order, before any is opened: the
        // same plugin can be both next to the exe and in the user folder, and which
        // copy loads depends on their checks. dlopen runs a library's static
        // initializers at once, so only the chosen copy is ever opened.
        std::vector<std::string> filenames;
        std::map<std::string, std::vector<std::string>> copies;
        for (const auto& plugin_dir : dirs.load)
        {
            if (!r_fs::is_dir(plugin_dir))
                continue;
            R_LOG_INFO("Searching for system plugins in: %s", plugin_dir.c_str());
            for (const auto& entry : fs::directory_iterator(plugin_dir))
            {
                if (!entry.is_regular_file())
                    continue;
                std::string filename = entry.path().filename().string();
                if (!_has_plugin_ext(filename))
                    continue;
                // Uninstalled by the user: deleted, not loaded, even if deleting fails.
                std::error_code mec;
                if (fs::exists(fs::path(plugin_uninstall_marker_path(entry.path().string())), mec))
                {
                    std::string why;
                    if (remove_uninstalled_system_plugin(entry.path().string(), why, _top_dir))
                        R_LOG_INFO("Uninstalled system plugin %s", entry.path().string().c_str());
                    else R_LOG_ERROR("System plugin %s was uninstalled, so it isn't loaded, but it couldn't be deleted (%s). Revere tries again at its next start.",
                                     entry.path().string().c_str(), why.c_str());
                    continue;
                }
                auto& paths = copies[filename];
                if (paths.empty())
                    filenames.push_back(filename);
                paths.push_back(entry.path().string());
            }
        }

        for (const auto& filename : filenames)
        {
            const auto& paths = copies[filename];
            std::vector<r_plugin_check_result> checks;
            for (const auto& path : paths)
                checks.push_back(check_system_plugin(path));

            if (_require_signed)
            {
                for (size_t i = 0; i < paths.size(); ++i)
                {
                    if (!checks[i].ok())
                        R_LOG_WARNING("System plugin %s failed its check (%s): %s", paths[i].c_str(),
                                      plugin_check_name(checks[i].status), checks[i].detail.c_str());
                }
            }

            int chosen = choose_system_plugin_copy(checks, _require_signed);
            if (chosen < 0)
            {
                r_skipped_system_plugin skipped;
                skipped.name = _plugin_name(filename);
                skipped.path = paths.back();
                skipped.check = checks.back();
                _skip(skipped);
                R_LOG_ERROR("System plugin %s not loaded: %s", filename.c_str(),
                            skipped.needs_update() ? "it needs updating for this version of revere" : "no copy passed its integrity check");
                continue;
            }

            if (paths.size() > 1)
                R_LOG_INFO("System plugin %s is in %zu folders; loading %s%s", filename.c_str(), paths.size(),
                           paths[chosen].c_str(), checks[chosen].ok() ? ", verified" : "");

            std::string why;
            if (!_load(paths[chosen], why))
                R_LOG_WARNING("System plugin %s not loaded: %s", filename.c_str(), why.c_str());
        }

        R_LOG_INFO("Loaded %zu system plugins", _plugins.size());
    }
    catch (const std::exception& e)
    {
        R_LOG_ERROR("Error loading system plugins: %s", e.what());
    }
}

bool r_system_plugin_host::_load(const std::string& path, std::string& why)
{
    std::string filename = fs::path(path).filename().string();
    if (!_has_plugin_ext(filename))
    {
        why = filename + " isn't a " + PLUGIN_EXT + " file";
        return false;
    }

    // Dedupe by filename BEFORE dlopen: loading a second copy of a plugin can
    // crash in its static initializers (e.g. a duplicate protobuf/OpenCV pulled in
    // by a differently-built copy) before we ever reach the GUID check below.
    if (_loaded_filenames.count(filename) > 0)
    {
        why = "a plugin named " + filename + " is already loaded";
        return false;
    }

    std::string plugin_name = _plugin_name(filename);

    // Not this revere's plugin: say so, so the UI can offer to update it. Checked in every
    // build, signed or not, since nothing else would stop it.
    auto refuse = [&](const r_plugin_check_result& check) {
        r_skipped_system_plugin skipped;
        skipped.name = plugin_name;
        skipped.path = path;
        skipped.check = check;
        _skip(skipped);
        why = "it can't run in this revere (" + std::string(plugin_check_name(check.status)) + "): " + check.detail +
              ". Install the one made for this version of revere.";
        return false;
    };

    // Before it's opened: opening runs its static initializers, and opening one built for
    // another revere can fail, or crash.
    auto api_check = check_plugin_api(path, R_SYSTEM_PLUGIN_API_VERSION);
    if (!api_check.ok())
        return refuse(api_check);

    // What can be set on it (r_plugin_setup.h), from its manifest, also before it's opened: changes are checked
    // against it, so one whose setup is malformed isn't loaded.
    std::shared_ptr<const r_plugin_setup> setup;
    {
        std::string setup_why;
        if (!read_plugin_setup(path, setup, setup_why))
        {
            r_plugin_check_result check;
            check.status = r_plugin_check::malformed;
            check.detail = setup_why;
            return refuse(check);
        }
    }

    try
    {
        std::unique_ptr<r_dynamic_library> lib;
        try
        {
            lib = std::make_unique<r_dynamic_library>(path);
        }
        catch (const std::exception& e)
        {
            R_LOG_ERROR("System plugin %s couldn't be opened: %s", path.c_str(), e.what());
            r_plugin_check_result check;
            check.status = r_plugin_check::wont_load;
            check.detail = plugin_load_error_text(e.what());
            return refuse(check);
        }

        auto api_func = _symbol<get_system_plugin_api_version_func>(*lib, "get_system_plugin_api_version");
        if (api_func)
        {
            auto check = check_plugin_api_version(api_func(), R_SYSTEM_PLUGIN_API_VERSION);
            if (!check.ok())
                return refuse(check);   // closed again (lib's destructor), never loaded
        }
        else R_LOG_WARNING("System plugin %s doesn't say which plugin interface it was built for (get_system_plugin_api_version); loading it as before", path.c_str());

        _loaded_filenames.insert(filename);

        auto guid_func = _symbol<get_system_plugin_guid_func>(*lib, "get_system_plugin_guid");
        auto load_func = _symbol<load_system_plugin_func>(*lib, "load_system_plugin");
        auto start_func = _symbol<start_system_plugin_func>(*lib, "start_system_plugin");
        auto stop_func = _symbol<stop_system_plugin_func>(*lib, "stop_system_plugin");
        auto destroy_func = _symbol<destroy_system_plugin_func>(*lib, "destroy_system_plugin");
        auto enabled_func = _symbol<system_plugin_enabled_func>(*lib, "system_plugin_enabled");
        auto set_enabled_func = _symbol<system_plugin_set_enabled_func>(*lib, "system_plugin_set_enabled");
        if (!guid_func || !load_func || !start_func || !stop_func || !destroy_func || !enabled_func || !set_enabled_func)
        {
            why = filename + " does not export required symbols";
            return false;
        }

        // Optional exports: nullptr if not supported.
        auto status_func = _symbol<system_plugin_get_status_func>(*lib, "system_plugin_get_status");
        auto status_message_func = _symbol<system_plugin_get_status_message_func>(*lib, "system_plugin_get_status_message");
        auto post_detection_func = _symbol<system_plugin_post_detection_func>(*lib, "system_plugin_post_detection");
        auto post_detection_v2_func = _symbol<system_plugin_post_detection_v2_func>(*lib, "system_plugin_post_detection_v2");
        auto set_api_result_cb_func = _symbol<system_plugin_set_api_result_cb_func>(*lib, "system_plugin_set_api_result_cb");
        auto cameras_changed_func = _symbol<system_plugin_cameras_changed_func>(*lib, "system_plugin_cameras_changed");
        auto post_motion_func = _symbol<system_plugin_post_motion_func>(*lib, "system_plugin_post_motion");
        auto camera_state_func = _symbol<system_plugin_camera_state_func>(*lib, "system_plugin_camera_state");
        auto doorbell_ring_func = _symbol<system_plugin_doorbell_ring_func>(*lib, "system_plugin_doorbell_ring");
        auto action_func = _symbol<void (*)(r_system_plugin_handle, const char*)>(*lib, "system_plugin_action");
        auto set_host_api_func = _symbol<void (*)(r_system_plugin_handle, const r_system_plugin_host_api*)>(*lib, "system_plugin_set_host_api");

        std::string plugin_version;
        auto version_func = _symbol<get_system_plugin_version_func>(*lib, "get_system_plugin_version");
        if (version_func)
        {
            const char* v = version_func();
            if (v)
                plugin_version = v;
        }

        const char* guid_cstr = guid_func();
        std::string plugin_guid = guid_cstr ? guid_cstr : "";
        if (plugin_guid.empty())
        {
            why = filename + " returned an empty GUID";
            return false;
        }
        if (_loaded_guids.count(plugin_guid) > 0)
        {
            why = "a plugin with GUID " + plugin_guid + " is already loaded";
            return false;
        }

        // Call load_system_plugin with top_dir and logger state
        r_system_plugin_handle plugin_handle = load_func(_top_dir.c_str(), r_logger::get_logger_state());
        if (!plugin_handle)
        {
            why = filename + "'s load_system_plugin returned null";
            return false;
        }

        _loaded_guids.insert(plugin_guid);
        plugin_info p {
            std::move(lib),
            plugin_handle,
            start_func,
            stop_func,
            destroy_func,
            enabled_func,
            set_enabled_func,
            status_func,
            status_message_func,
            post_detection_func,
            post_detection_v2_func,
            set_api_result_cb_func,
            cameras_changed_func,
            action_func,
            plugin_name,
            plugin_guid,
            plugin_version
        };
        // Read once here, on the host's own thread, so a plugin's set_plugin_state never has to ask it (_may_publish_state).
        try
        {
            _note_enabled(plugin_guid, enabled_func(plugin_handle));
        }
        catch(const std::exception&)
        {
            _note_enabled(plugin_guid, false);
        }
        // The plugin that may read every plugin's state and ask for actions is picked by the GUID it gives. A build that
        // requires signed plugins only loads what its keys signed, so only the cloud's can give it; one that doesn't would
        // take any plugin's word.
        if(plugin_guid == PLUGIN_STATES_READER_GUID && !_require_signed)
            R_LOG_WARNING("System plugin %s claims the GUID that may read every plugin's state and run actions on them, and this build doesn't require signed plugins: nothing checks that it is the cloud's.", plugin_name.c_str());
        p.set_host_api_func = set_host_api_func;
        p.post_motion_func = post_motion_func;
        p.camera_state_func = camera_state_func;
        p.doorbell_ring_func = doorbell_ring_func;
        if (post_motion_func || camera_state_func || doorbell_ring_func)
            p.notifier = std::make_shared<r_plugin_notifier>();
        p.path = path;
        p.setup = setup;

        // Wired up before anything else can see it.
        p.results->host = this;
        if (set_api_result_cb_func && _api_result_fn)
            set_api_result_cb_func(plugin_handle, _api_result_bridge, p.results.get());
        _give_frames(p);

        {
            std::lock_guard<std::mutex> g(_list_lock);
            _plugins.push_back(std::move(p));
            _skipped.erase(std::remove_if(_skipped.begin(), _skipped.end(),
                                          [&](const r_skipped_system_plugin& s) { return s.name == plugin_name; }),
                           _skipped.end());
        }

        R_LOG_INFO("Loaded system plugin: %s (GUID: %s, version: %s)", path.c_str(), plugin_guid.c_str(),
            plugin_version.empty() ? "unknown" : plugin_version.c_str());
        return true;
    }
    catch (const std::exception& e)
    {
        why = "failed to load " + filename + ": " + e.what();
        return false;
    }
}

void r_system_plugin_host::_skip(const r_skipped_system_plugin& skipped)
{
    std::lock_guard<std::mutex> g(_list_lock);
    for (auto& s : _skipped)
    {
        if (s.name == skipped.name)
        {
            s = skipped;
            return;
        }
    }
    _skipped.push_back(skipped);
}

bool r_system_plugin_host::load_and_start(const std::string& path, std::string& why)
{
    std::lock_guard<std::mutex> g(_ops_lock);

    std::string filename = fs::path(path).filename().string();
    if (_require_signed && _has_plugin_ext(filename))
    {
        auto check = check_system_plugin(path);
        if (!check.ok())
        {
            r_skipped_system_plugin skipped;
            skipped.name = _plugin_name(filename);
            skipped.path = path;
            skipped.check = check;
            _skip(skipped);
            why = std::string("it failed its check (") + plugin_check_name(check.status) + "): " + check.detail;
            R_LOG_ERROR("System plugin %s not loaded: %s", path.c_str(), why.c_str());
            return false;
        }
    }

    if (!_load(path, why))
    {
        R_LOG_WARNING("System plugin %s not loaded: %s", path.c_str(), why.c_str());
        return false;
    }

    if (_started)
    {
        auto p = _snapshot().back();   // the one just loaded: only loads append, and they hold _ops_lock
        try
        {
            R_LOG_INFO("Starting system plugin: %s", p->name.c_str());
            p->start_func(p->plugin_handle);
        }
        catch (const std::exception& e)
        {
            R_LOG_ERROR("Error starting system plugin %s: %s", p->name.c_str(), e.what());
        }
        _replay_camera_states(*p);
    }
    return true;
}

std::vector<r_skipped_system_plugin> r_system_plugin_host::get_skipped_plugins() const
{
    std::lock_guard<std::mutex> g(_list_lock);
    return _skipped;
}

std::vector<r_system_plugin_host::plugin_info*> r_system_plugin_host::_snapshot()
{
    std::lock_guard<std::mutex> g(_list_lock);
    std::vector<plugin_info*> out;
    for (auto& p : _plugins)
        out.push_back(&p);
    return out;
}

std::vector<const r_system_plugin_host::plugin_info*> r_system_plugin_host::_snapshot() const
{
    std::lock_guard<std::mutex> g(_list_lock);
    std::vector<const plugin_info*> out;
    for (const auto& p : _plugins)
        out.push_back(&p);
    return out;
}

const r_system_plugin_host::plugin_info* r_system_plugin_host::_find(const std::string& plugin_name) const
{
    std::lock_guard<std::mutex> g(_list_lock);
    for (const auto& p : _plugins)
    {
        if (p.name == plugin_name)
            return &p;
    }
    return nullptr;
}

r_system_plugin_host::plugin_info* r_system_plugin_host::_find(const std::string& plugin_name)
{
    std::lock_guard<std::mutex> g(_list_lock);
    for (auto& p : _plugins)
    {
        if (p.name == plugin_name)
            return &p;
    }
    return nullptr;
}

r_system_plugin_host::~r_system_plugin_host()
{
    // Stop and destroy all plugins
    stop_all();

    // keep_frames: a call still inside the plugin may be reading the frame its last next_frame returned.
    auto close_feeds_and_talks = [this](plugin_info& p, bool keep_frames) {
        // Feeds a plugin never unsubscribed: closed when it stopped, freed now.
        if(p.frames)
        {
            std::lock_guard<std::mutex> g(p.frames->lock);
            for(auto& sub : p.frames->subs)
                if(_feeds)
                    _feeds->unsubscribe(sub.second->id);
            if(!keep_frames)
                p.frames->subs.clear();
        }
        // Talks it never closed: closed now.
        if(p.frames)
        {
            std::set<uint64_t> talks;
            {
                std::lock_guard<std::mutex> g(p.frames->lock);
                talks.swap(p.frames->talks);
            }
            if(p.frames->talk)
                for(auto id : talks)
                    p.frames->talk->close(id);
        }
    };

    for(auto& p : _plugins)
    {
        // A call that never returned (stop_all() gave up on it) is still inside the plugin: its code must stay loaded
        // and its handle alive, or the call runs on into freed memory when it does return. Both are left as they are
        // (the library is never closed), and the notification thread is let go instead of joined.
        const bool stuck = p.detections_inside->load() > 0 || (p.notifier && p.notifier->running());
        // Its notification thread goes first: it calls into the plugin.
        if(p.notifier)
            p.notifier->shutdown(stuck ? std::chrono::milliseconds(0) : _stop_wait);
        p.notifier.reset();
        if(stuck)
        {
            R_LOG_ERROR("System plugin %s did not return from a call; it is left loaded.", p.name.c_str());
            p.library.release();
            // What it calls from here on is refused (the calls it is inside now are waited for), and what it holds a
            // pointer to is never freed.
            if(p.frames)
            {
                if(!p.frames->calls.close_and_wait(_stop_wait))
                    R_LOG_ERROR("System plugin %s did not return from a call into revere.", p.name.c_str());
                new std::shared_ptr<frame_api>(p.frames);
            }
            if(p.results)
            {
                if(!p.results->calls.close_and_wait(_stop_wait))
                    R_LOG_ERROR("System plugin %s did not return from a result callback.", p.name.c_str());
                new std::shared_ptr<result_sink>(p.results);
            }
            close_feeds_and_talks(p, true);
            continue;
        }
        if (p.plugin_handle && p.destroy_func)
        {
            try
            {
                p.destroy_func(p.plugin_handle);
            }
            catch (const std::exception& e)
            {
                R_LOG_ERROR("Error destroying system plugin %s: %s", p.name.c_str(), e.what());
            }
        }
        close_feeds_and_talks(p, false);
    }
    std::lock_guard<std::mutex> g(_list_lock);
    _plugins.clear();
}

void r_system_plugin_host::start_all()
{
    std::lock_guard<std::mutex> g(_ops_lock);
    _started = true;
    _dispatch_gate->open();
    for(auto p : _snapshot())
    {
        if (p->plugin_handle && p->start_func)
        {
            try
            {
                R_LOG_INFO("Starting system plugin: %s", p->name.c_str());
                p->start_func(p->plugin_handle);
            }
            catch (const std::exception& e)
            {
                R_LOG_ERROR("Error starting system plugin %s: %s", p->name.c_str(), e.what());
            }
        }
        _replay_camera_states(*p);
    }
}

void r_system_plugin_host::stop_all()
{
    std::lock_guard<std::mutex> g(_ops_lock);
    _started = false;
    // Detections stop here, and the ones inside a plugin are waited for (a while), before a plugin is told to stop.
    const bool detections_done = _dispatch_gate->close_and_wait(_stop_wait);
    if(!detections_done)
        R_LOG_ERROR("A system plugin did not return from a detection within %lld ms; stopping anyway.", (long long)_stop_wait.count());
    for(auto p : _snapshot())
    {
        // No more notifications for a plugin that is stopping.
        if (p->notifier && !p->notifier->accept(false, _stop_wait))
            R_LOG_ERROR("System plugin %s did not return from a notification within %lld ms; stopping it anyway.",
                        p->name.c_str(), (long long)_stop_wait.count());
        if (p->plugin_handle && p->stop_func)
        {
            try
            {
                R_LOG_INFO("Stopping system plugin: %s", p->name.c_str());
                p->stop_func(p->plugin_handle);
            }
            catch (const std::exception& e)
            {
                R_LOG_ERROR("Error stopping system plugin %s: %s", p->name.c_str(), e.what());
            }
        }
        // Stopped (and about to be unloaded, when the host is going): its state is no longer true.
        _states.remove(p->guid);
    }
    // A plugin stopping unsubscribes its feeds; any left are closed, so a next_frame
    // on them returns -1 at once. They're freed when the plugin is destroyed.
    if(_feeds)
        _feeds->close_all();
}

std::vector<std::string> r_system_plugin_host::get_loaded_plugins() const
{
    std::vector<std::string> plugin_names;
    for(auto p : _snapshot())
        plugin_names.push_back(p->name);
    return plugin_names;
}

static std::string _lower(std::string s)
{
    for (auto& c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}

bool r_vss::plugin_data_path_ok(const std::string& path, const std::string& plugin_id)
{
    if (plugin_id.empty() || path.empty() || path.size() > 200 || path.front() == '/' || path.back() == '/')
        return false;
    if (path.find_first_of(":\\") != std::string::npos)
        return false;
    for (unsigned char c : path)
        if (c < 0x20 || c == 0x7f)
            return false;
    std::vector<std::string> names;
    size_t start = 0;
    while (start <= path.size())
    {
        auto end = path.find('/', start);
        auto name = path.substr(start, end == std::string::npos ? std::string::npos : end - start);
        // Windows drops a trailing dot or space, so "a. " is "a": refused, whatever the platform.
        if (name.empty() || name == "." || name == ".." || name.back() == '.' || name.back() == ' ')
            return false;
        names.push_back(name);
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    const auto id = _lower(plugin_id);
    std::string bare = id;
    if (bare.compare(0, 7, "revere_") == 0 && bare.size() > 7)
        bare = bare.substr(7);
    const auto first = _lower(names[0]);
    // Revere's own top-level names are never a plugin's folder, whatever its id strips to ("revere_config" is "config").
    static const char* const reserved[] = {"config", "system_plugins", "video", "logs", "secret", "entitlements", "exports"};
    bool first_reserved = false;
    for (const auto* r : reserved)
        first_reserved = first_reserved || first == r;
    if (!first_reserved && (first == id || first == bare))
        return true;
    // One file of the shared config folder, named for the plugin.
    return names.size() == 2 && first == "config" && _lower(names[1]).compare(0, id.size() + 1, id + "_") == 0;
}

std::string r_vss::uninstall_mark_text(const r_uninstall_mark& mark)
{
    nlohmann::json j = {{"id", mark.id}, {"was_enabled", mark.was_enabled}, {"data", mark.data}};
    return j.dump() + "\n";
}

r_uninstall_mark r_vss::read_uninstall_mark(const std::string& plugin_path)
{
    r_uninstall_mark m;
    try
    {
        auto bytes = r_fs::read_file(plugin_uninstall_marker_path(plugin_path));
        auto j = nlohmann::json::parse(std::string(bytes.begin(), bytes.end()), nullptr, false);
        if (!j.is_object())
            return m;
        if (j.contains("id") && j["id"].is_string())
            m.id = j["id"].get<std::string>();
        if (j.contains("was_enabled") && j["was_enabled"].is_boolean())
            m.was_enabled = j["was_enabled"].get<bool>();
        // Only paths that are the plugin's own: an old mark, or one with no id, has none to delete.
        if (j.contains("data") && j["data"].is_array())
        {
            for (const auto& d : j["data"])
                if (d.is_string() && plugin_data_path_ok(d.get<std::string>(), m.id))
                    m.data.push_back(d.get<std::string>());
        }
    }
    catch (const std::exception&)
    {
    }
    return m;
}

bool r_vss::remove_uninstalled_system_plugin(const std::string& plugin_path, std::string& why, const std::string& top_dir)
{
    // Read first: the mark goes last, and what it lists is deleted before it.
    auto mark = read_uninstall_mark(plugin_path);
    // Its data first, so a failure keeps the plugin's files and its mark and the next start tries again. Only paths
    // that stay under the data folder, whatever the mark says.
    if (!top_dir.empty())
    {
        std::error_code root_ec;
        const auto root = fs::weakly_canonical(fs::path(top_dir), root_ec);
        for (const auto& rel : mark.data)
        {
            if (!plugin_data_path_ok(rel, mark.id))
                continue;
            const auto target = fs::path(top_dir) / fs::path(rel);
            auto inside = [](const fs::path& under, const fs::path& p) {
                auto r = under.generic_string();
                auto q = p.generic_string();
                if (!r.empty() && r.back() != '/')
                    r += '/';
                return q.size() >= r.size() && q.compare(0, r.size(), r) == 0;
            };
            // A symlinked folder could lead out: where the path really is must stay inside the plugin's own folder (the
            // first name), which itself must really be inside the data folder. A one-name path is that folder, whose parent
            // must be the data folder. (The last name may itself be a link: removing it removes the link, not its target.)
            std::error_code pec, oec;
            const auto parent = fs::weakly_canonical(target.parent_path(), pec);
            const auto first_dir = rel.substr(0, rel.find('/'));
            const bool one_name = first_dir == rel;
            const auto own = fs::weakly_canonical(fs::path(top_dir) / first_dir, oec);
            const bool stays = !root_ec && !pec && !oec && (one_name ? inside(root, parent / "x")
                                                                    : inside(root, own / "x") && inside(own, parent / "x"));
            if (!stays)
            {
                R_LOG_WARNING("Uninstall: %s is not inside the plugin's own folder once its folders are resolved; not deleted", rel.c_str());
                continue;
            }
            std::error_code dec;
            fs::remove_all(target, dec);
            if (dec)
            {
                why = "couldn't delete " + rel + ": " + dec.message();
                return false;
            }
        }
    }
    // The manifest first: without it a release build won't load what's left.
    for (const auto& path : {plugin_manifest_path(plugin_path), plugin_signature_path(plugin_path), plugin_path})
    {
        std::error_code ec;
        fs::remove(fs::path(path), ec);
        if (ec)
        {
            why = "couldn't delete " + path + ": " + ec.message();
            return false;
        }
    }
    std::error_code ec;
    fs::remove(fs::path(plugin_uninstall_marker_path(plugin_path)), ec);
    if (ec)
        R_LOG_WARNING("Uninstalled system plugin %s, but couldn't delete %s: %s", plugin_path.c_str(),
                      plugin_uninstall_marker_path(plugin_path).c_str(), ec.message().c_str());
    return true;
}

std::string r_system_plugin_host::_uninstallable_path(const std::string& plugin_name) const
{
    if (_user_dir.empty())
        return std::string();
    auto in_user_dir = [&](const std::string& path) {
        std::error_code ec;
        return !path.empty() && fs::equivalent(fs::path(path).parent_path(), fs::path(_user_dir), ec) && !ec;
    };
    std::lock_guard<std::mutex> g(_list_lock);
    for (const auto& p : _plugins)
    {
        if (p.name == plugin_name)
            return in_user_dir(p.path) ? p.path : std::string();
    }
    for (const auto& s : _skipped)
    {
        if (s.name == plugin_name)
            return in_user_dir(s.path) ? s.path : std::string();
    }
    return std::string();
}

bool r_system_plugin_host::can_uninstall(const std::string& plugin_name) const
{
    return !_uninstallable_path(plugin_name).empty();
}

bool r_system_plugin_host::mark_for_uninstall(const std::string& plugin_name, std::string& why, const r_uninstall_mark& info)
{
    auto path = _uninstallable_path(plugin_name);
    if (path.empty())
    {
        why = plugin_name + " isn't installed in " + (_user_dir.empty() ? std::string("the user's plugin folder") : _user_dir);
        return false;
    }
    try
    {
        const std::string mark = uninstall_mark_text(info);
        r_fs::atomic_write_file((const uint8_t*)mark.data(), mark.size(), plugin_uninstall_marker_path(path));
    }
    catch (const std::exception& e)
    {
        why = std::string("couldn't mark it: ") + e.what();
        return false;
    }
    R_LOG_INFO("System plugin %s will be uninstalled at the next start (%s)", plugin_name.c_str(), path.c_str());
    return true;
}

bool r_system_plugin_host::is_plugin_enabled(const std::string& plugin_name) const
{
    auto p = _find(plugin_name);
    if (p && p->plugin_handle && p->enabled_func)
    {
        try
        {
            return p->enabled_func(p->plugin_handle);
        }
        catch (const std::exception& e)
        {
            R_LOG_ERROR("Error checking enabled state for plugin %s: %s", plugin_name.c_str(), e.what());
        }
    }
    return false;
}

void r_system_plugin_host::set_plugin_enabled(const std::string& plugin_name, bool enabled)
{
    auto p = _find(plugin_name);
    if (p && p->plugin_handle && p->set_enabled_func)
    {
        try
        {
            p->set_enabled_func(p->plugin_handle, enabled);
            R_LOG_INFO("Set plugin %s enabled=%s", plugin_name.c_str(), enabled ? "true" : "false");
            _note_enabled(p->guid, enabled);
            // Disabled, it has nothing to say: what it said before is gone from the states (and the version moves).
            if(!enabled)
                _states.remove(p->guid);
        }
        catch (const std::exception& e)
        {
            R_LOG_ERROR("Error setting enabled state for plugin %s: %s", plugin_name.c_str(), e.what());
        }
    }
}

void r_system_plugin_host::_note_enabled(const std::string& guid, bool enabled)
{
    std::lock_guard<std::mutex> g(_enabled_lock);
    _enabled_by_guid[guid] = enabled;
}

// Whether the plugin with this GUID may have a state: it is loaded and on, and the host isn't stopping. It never calls the
// plugin: this runs inside the plugin's own set_plugin_state, which may hold a lock its enabled export takes.
bool r_system_plugin_host::_may_publish_state(const std::string& guid)
{
    return _plugin_on(guid);
}

bool r_system_plugin_host::_plugin_on(const std::string& guid)
{
    if(!_dispatch_gate->is_open())
        return false;
    std::lock_guard<std::mutex> g(_enabled_lock);
    auto it = _enabled_by_guid.find(guid);
    return it != _enabled_by_guid.end() && it->second;
}

bool r_system_plugin_host::run_plugin_action(const std::string& plugin_name, const std::string& action)
{
    auto p = _find(plugin_name);
    if(!p || !p->plugin_handle || !p->action_func)
        return false;
    try
    {
        p->action_func(p->plugin_handle, action.c_str());
        R_LOG_INFO("Ran plugin %s action %s", plugin_name.c_str(), _describe_action(action).c_str());
        return true;
    }
    catch (const std::exception& e)
    {
        R_LOG_ERROR("Error running plugin %s action %s: %s", plugin_name.c_str(), _describe_action(action).c_str(), e.what());
        return false;
    }
}

bool r_system_plugin_host::queue_plugin_action(const std::string& plugin_name, const std::string& action)
{
    auto p = _find(plugin_name);
    if(!p || !p->plugin_handle || !p->action_func)
        return false;
    std::lock_guard<std::mutex> g(_action_lock);
    _queued_actions.emplace_back(plugin_name, action);
    return true;
}

size_t r_system_plugin_host::run_queued_plugin_actions()
{
    std::vector<std::pair<std::string, std::string>> queued;
    {
        std::lock_guard<std::mutex> g(_action_lock);
        queued.swap(_queued_actions);
    }
    // Run without the lock: an action may take a while, and a request meanwhile only joins the next batch.
    for(const auto& a : queued)
        run_plugin_action(a.first, a.second);
    return queued.size();
}

// The caller's thread is not the UI's, and system_plugin_action is only ever called from it (r_system_plugin.h), so the
// action is queued for it (queue_plugin_action) and the answer says it was queued, not that it ran.
std::string r_system_plugin_host::plugin_action(const std::string& plugin_guid, const std::string& action_json)
{
    auto fail = [](const std::string& why) {
        nlohmann::json j = {{"ok", false}, {"error", why}};
        return j.dump();
    };
    // The action is a JSON object ({"set": ..., "value": ...}), as the contract has it. It comes through this call from the
    // cloud, not from the plugin's own panel, and says so: "from" is "remote", whatever the caller put there, so a plugin can
    // tell it from a button and keep what's only for the recorder's own screen to itself.
    auto j = nlohmann::json::parse(action_json, nullptr, false);
    if(!j.is_object())
        return fail("the action isn't a JSON object");

    std::string name;
    bool has_action = false, has_setup = false;
    for(auto p : _snapshot())
        if(p->guid == plugin_guid && p->plugin_handle)
        {
            name = p->name;
            has_action = p->action_func != nullptr;
            has_setup = p->setup != nullptr;
            break;
        }
    if(name.empty())
        return fail("no such plugin");
    if(!has_action)
        return fail("the plugin takes no actions");

    // A setup change to a plugin that declares its setup is checked against it (change_plugin_setup), which says where it
    // came from.
    if(has_setup && _is_setup_change(j))
    {
        j.erase("from");
        auto r = change_plugin_setup(name, j.dump(), true);
        return r.queued ? "{\"ok\":true}" : fail(r.error);
    }

    // Anything else passes as before: any action to a plugin that declares no setup, and for now one that isn't a setup
    // change to a plugin that does (the cloud's older shapes).
    j["from"] = "remote";
    const auto action = j.dump();
    if(!queue_plugin_action(name, action))
        return fail("the action could not be queued");
    return "{\"ok\":true}";
}

r_plugin_setup_result r_system_plugin_host::change_plugin_setup(const std::string& plugin_name, const std::string& change_json, bool from_cloud)
{
    r_plugin_setup_result r;
    auto p = _find(plugin_name);
    if(!p || !p->plugin_handle || !p->action_func)
    {
        r.status = 404;
        r.error = "no such plugin";
        return r;   // not logged: the name is the caller's, not a plugin's
    }
    auto refused = [&](int status, const std::string& why) {
        r.status = status;
        r.error = why;
        R_LOG_WARNING("Plugin %s: a setup change %s was refused: %s", plugin_name.c_str(), from_cloud ? "from the cloud" : "from this recorder", why.c_str());
        return r;
    };
    if(!p->setup)
        return refused(404, "the plugin declares no setup");
    if(!_plugin_on(p->guid))
        return refused(409, "the plugin is off");
    if(!_setup_change_allowed(plugin_name, from_cloud))
        return refused(429, "too many changes at once; try again in a moment");

    r_setup_context context;
    context.state_json = _states.get(p->guid);
    context.camera_exists = [this](const std::string& camera_id) { return _camera_known(camera_id); };
    context.from_cloud = from_cloud;
    auto c = check_setup_change(*p->setup, change_json, context);
    if(!c.ok)
        return refused(400, c.error);

    // Where it came from is the host's to say, never the caller's.
    auto message = nlohmann::json::parse(c.message, nullptr, false);
    if(!message.is_object())
        return refused(400, "the change couldn't be written again");
    message["from"] = from_cloud ? "remote" : "local";
    if(!queue_plugin_action(plugin_name, message.dump()))
        return refused(404, "the plugin takes no actions");

    R_LOG_INFO("Plugin %s: queued setup change %s %s", plugin_name.c_str(), c.log_text().c_str(), from_cloud ? "from the cloud" : "from this recorder");
    r.queued = true;
    r.status = 200;
    return r;
}

std::string r_system_plugin_host::get_plugin_setup(const std::string& plugin_name) const
{
    auto p = _find(plugin_name);
    if(!p || !p->setup)
        return {};
    nlohmann::json j;
    j["name"] = plugin_name;
    j["setup_api"] = plugin_api_name(p->setup->api);
    j["understood"] = p->setup->understood;
    j["setup"] = nlohmann::json::parse(p->setup->json, nullptr, false);
    auto state = _states.get(p->guid);
    j["state"] = state.empty() ? nlohmann::json(nullptr) : nlohmann::json::parse(state, nullptr, false);
    return j.dump();
}

void r_system_plugin_host::set_camera_lookup(std::function<bool(const std::string&)> camera_exists)
{
    _camera_exists = std::move(camera_exists);
}

bool r_system_plugin_host::_camera_known(const std::string& camera_id)
{
    if(_camera_exists)
        return _camera_exists(camera_id);
    std::lock_guard<std::mutex> g(_state_lock);
    return _camera_states.count(camera_id) > 0;
}

// At most SETUP_CHANGES_PER_WINDOW changes in any SETUP_CHANGE_WINDOW_MS from each side, refused ones included: a page
// or a cloud sending changes in a loop can't flood the plugin's UI-thread queue. The cloud and this recorder's own
// screens are counted apart, so changes arriving in a loop from one don't get the other's refused.
bool r_system_plugin_host::_setup_change_allowed(const std::string& plugin_name, bool from_cloud)
{
    const auto now = _steady_ms();
    std::lock_guard<std::mutex> g(_setup_lock);
    auto& times = _setup_changes[plugin_name][from_cloud ? 1 : 0];
    while(!times.empty() && now - times.front() >= SETUP_CHANGE_WINDOW_MS)
        times.pop_front();
    if(times.size() >= SETUP_CHANGES_PER_WINDOW)
        return false;
    times.push_back(now);
    return true;
}

std::string r_system_plugin_host::get_plugin_status(const std::string& plugin_name) const
{
    auto p = _find(plugin_name);
    if (p && p->plugin_handle && p->status_func)
    {
        try
        {
            const char* status = p->status_func(p->plugin_handle);
            return status ? std::string(status) : std::string();
        }
        catch (const std::exception& e)
        {
            R_LOG_ERROR("Error getting status for plugin %s: %s", plugin_name.c_str(), e.what());
        }
    }
    return std::string();
}

std::string r_system_plugin_host::get_plugin_version(const std::string& plugin_name) const
{
    auto p = _find(plugin_name);
    return p ? p->version : std::string();
}

std::string r_system_plugin_host::get_plugin_status_message(const std::string& plugin_name) const
{
    auto p = _find(plugin_name);
    if (p && p->plugin_handle && p->status_message_func)
    {
        try
        {
            const char* msg = p->status_message_func(p->plugin_handle);
            return msg ? std::string(msg) : std::string();
        }
        catch (const std::exception& e)
        {
            R_LOG_ERROR("Error getting status message for plugin %s: %s", plugin_name.c_str(), e.what());
        }
    }
    return std::string();
}

void r_system_plugin_host::connect_detection_bus(r_motion_event_plugin_host& meph)
{
    meph.register_detection_consumer(
        [](void* userdata, const r_detection& det, int64_t posted_at_ms) {
            reinterpret_cast<r_system_plugin_host*>(userdata)->dispatch_detection(det, posted_at_ms);
        },
        this
    );
}

void r_system_plugin_host::set_api_result_fn(std::function<void(const std::string&, const std::string&)> fn)
{
    std::lock_guard<std::mutex> g(_ops_lock);
    _api_result_fn = std::move(fn);
    for(auto p : _snapshot())
    {
        if(p->set_api_result_cb_func && p->plugin_handle)
            p->set_api_result_cb_func(p->plugin_handle, _api_result_bridge, p->results.get());
    }
}

void r_system_plugin_host::_on_api_result(const char* name, const char* json)
{
    if(_api_result_fn)
        _api_result_fn(name ? name : "", json ? json : "");
}

void r_vss::post_detection_to_plugin(r_system_plugin_handle plugin, system_plugin_post_detection_func v1,
                                     system_plugin_post_detection_v2_func v2, const r_detection& det, int64_t posted_at_ms)
{
    if (!plugin)
        return;
    if (v2)
        v2(plugin, det.camera_id.c_str(), det.ts, det.class_name.c_str(), det.confidence,
           det.x1, det.y1, det.x2, det.y2, posted_at_ms);
    else if (v1)
        v1(plugin, det.camera_id.c_str(), det.ts, det.class_name.c_str(), det.confidence,
           det.x1, det.y1, det.x2, det.y2);
}

void r_vss::post_motion_to_plugin(r_system_plugin_handle plugin, system_plugin_post_motion_func fn,
                                  const std::string& camera_id, bool started, int64_t ts_ms)
{
    if (plugin && fn)
        fn(plugin, camera_id.c_str(), started ? 1 : 0, ts_ms);
}

void r_vss::post_camera_state_to_plugin(r_system_plugin_handle plugin, system_plugin_camera_state_func fn,
                                        const std::string& camera_id, bool receiving_video, bool stream_failed)
{
    if (plugin && fn)
        fn(plugin, camera_id.c_str(), receiving_video ? 1 : 0, stream_failed ? 1 : 0);
}

void r_system_plugin_host::notify_motion(const std::string& camera_id, bool started, int64_t ts_ms)
{
    for(auto p : _snapshot())
    {
        if(!p->notifier || !p->post_motion_func || !p->plugin_handle)
            continue;
        auto handle = p->plugin_handle;
        auto fn = p->post_motion_func;
        p->notifier->post([handle, fn, camera_id, started, ts_ms]() { post_motion_to_plugin(handle, fn, camera_id, started, ts_ms); });
    }
}

void r_system_plugin_host::notify_doorbell_ring(const std::string& camera_id, int64_t ts_ms)
{
    for(auto p : _snapshot())
    {
        if(!p->notifier || !p->doorbell_ring_func || !p->plugin_handle)
            continue;
        auto handle = p->plugin_handle;
        auto fn = p->doorbell_ring_func;
        p->notifier->post([handle, fn, camera_id, ts_ms]() { fn(handle, camera_id.c_str(), ts_ms); });
    }
}

void r_system_plugin_host::notify_camera_state(const std::string& camera_id, bool receiving_video, bool stream_failed)
{
    std::lock_guard<std::mutex> g(_state_lock);
    _camera_states[camera_id] = {receiving_video, stream_failed};
    for(auto p : _snapshot())
    {
        if(!p->notifier || !p->camera_state_func || !p->plugin_handle)
            continue;
        auto handle = p->plugin_handle;
        auto fn = p->camera_state_func;
        p->notifier->post([handle, fn, camera_id, receiving_video, stream_failed]() {
            post_camera_state_to_plugin(handle, fn, camera_id, receiving_video, stream_failed);
        });
    }
}

void r_system_plugin_host::forget_camera_state(const std::string& camera_id)
{
    std::lock_guard<std::mutex> g(_state_lock);
    _camera_states.erase(camera_id);
}

// A plugin that has just started: it takes notifications from now, beginning with each camera's latest state.
void r_system_plugin_host::_replay_camera_states(plugin_info& p)
{
    if(!p.notifier)
        return;
    std::lock_guard<std::mutex> g(_state_lock);
    p.notifier->accept(true);
    if(!p.camera_state_func || !p.plugin_handle)
        return;
    for(const auto& s : _camera_states)
    {
        auto handle = p.plugin_handle;
        auto fn = p.camera_state_func;
        auto id = s.first;
        auto state = s.second;
        p.notifier->post([handle, fn, id, state]() { post_camera_state_to_plugin(handle, fn, id, state.first, state.second); });
    }
}

void r_system_plugin_host::notify_cameras_changed()
{
    for(auto p : _snapshot())
    {
        if(p->cameras_changed_func && p->plugin_handle)
        {
            try { p->cameras_changed_func(p->plugin_handle); }
            catch(...) {}  // a plugin must never take the stream keeper down
        }
    }
}

void r_system_plugin_host::dispatch_detection(const r_detection& det, int64_t posted_at_ms)
{
    // A plugin that never returns from this call can return after the host is gone (the host leaves it loaded). So
    // once in, this touches nothing of the host's: the gate and the counters are shared, and what is called is copied.
    auto gate_ptr = _dispatch_gate;
    r_call_gate_scope gate(*gate_ptr);
    if (!gate.entered())
        return;
    struct target
    {
        r_system_plugin_handle handle;
        system_plugin_post_detection_func v1;
        system_plugin_post_detection_v2_func v2;
        std::string name;
        std::shared_ptr<std::atomic<int>> inside;   // counted, so that a plugin that never returns is known at shutdown
    };
    std::vector<target> targets;
    for (auto p : _snapshot())
        targets.push_back({p->plugin_handle, p->post_detection_func, p->post_detection_v2_func, p->name, p->detections_inside});
    for (auto& t : targets)
    {
        // A plugin that did not return in time (stop_all() went on without it) can return after the host has closed
        // the libraries of the plugins behind it in the list: the stop closed the gate first, so it ends here.
        if (!gate_ptr->is_open())
            return;
        struct inside_scope
        {
            std::shared_ptr<std::atomic<int>> n;
            explicit inside_scope(std::shared_ptr<std::atomic<int>> c) : n(std::move(c)) { ++*n; }
            ~inside_scope() { --*n; }
        } inside(t.inside);
        try
        {
            post_detection_to_plugin(t.handle, t.v1, t.v2, det, posted_at_ms);
        }
        catch (const std::exception& e)
        {
            R_LOG_ERROR("Error dispatching detection to system plugin %s: %s", t.name.c_str(), e.what());
        }
    }
}
