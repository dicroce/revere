
#include "r_vss/r_motion_event_plugin_host.h"
#include "r_vss/r_event_timing.h"
#include "r_vss/r_plugin_manifest.h"
#include "r_utils/r_dynamic_library.h"
#include "r_utils/r_file.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_string_utils.h"
#include <filesystem>
#include <vector>

using namespace r_vss;
using namespace r_utils;
namespace fs = std::filesystem;

// C API function pointer types
typedef r_motion_plugin_handle (*load_plugin_func)(r_motion_event_plugin_host_handle);
typedef void (*stop_plugin_func)(r_motion_plugin_handle);
typedef void (*destroy_plugin_func)(r_motion_plugin_handle);
typedef void (*post_motion_event_func)(r_motion_plugin_handle, int, const char*, int64_t, const uint8_t*, size_t, uint16_t, uint16_t, int, int, int, int, bool);
typedef void (*post_motion_event_regions_func)(r_motion_plugin_handle, int, const char*, int64_t, const uint8_t*, size_t, uint16_t, uint16_t, int, int, int, int, bool, const int*, size_t);
typedef int (*detect_objects_func)(r_motion_plugin_handle, const uint8_t*, size_t, uint16_t, uint16_t, r_object_detection_cb, void*);
typedef int (*abi_version_func)();

std::string r_vss::motion_plugin_abi_problem(abi_version_func abi_version)
{
    if (!abi_version)
        return r_string_utils::format("it was built before motion plugins carried an ABI version (this Revere's is %d); rebuild it with this Revere", R_MOTION_PLUGIN_ABI_VERSION);
    int v = abi_version();
    if (v != R_MOTION_PLUGIN_ABI_VERSION)
        return r_string_utils::format("it was built for motion plugin ABI version %d, and this Revere's is %d; rebuild it with this Revere", v, R_MOTION_PLUGIN_ABI_VERSION);
    return std::string();
}

std::string r_vss::motion_plugin_load_problem(const std::string& error)
{
    // Windows: ERROR_PROC_NOT_FOUND. Linux: "undefined symbol: ...". macOS: "Symbol not found: ...".
    if (error.find("Windows error code: 127") != std::string::npos || error.find("undefined symbol") != std::string::npos ||
        error.find("Symbol not found") != std::string::npos || error.find("symbol not found") != std::string::npos)
        return "it needs a function this Revere's libraries don't have, so it was built for another version of Revere; rebuild it with this Revere";
    return plugin_load_error_text(error);
}

r_motion_event_plugin_host::r_motion_event_plugin_host(r_disco::r_devices& devices, const std::string& top_dir, r_stream_keeper& stream_keeper)
    : _devices(devices),
      _top_dir(top_dir),
      _stream_keeper(stream_keeper)
{
    try
    {
        // Get the current working directory and append "/motion_plugins"
        std::string plugin_dir = r_fs::working_directory() + "/motion_plugins";
        
        // Check if the directory exists
        if (!r_fs::is_dir(plugin_dir))
        {
            R_LOG_WARNING("Motion plugin directory does not exist: %s", plugin_dir.c_str());
            return;
        }
        
        const std::string plugin_ext = r_utils::r_dynamic_library::extension();
        
        // Iterate through all files in the plugin directory
        for (const auto& entry : fs::directory_iterator(plugin_dir))
        {
            if (entry.is_regular_file())
            {
                std::string filename = entry.path().filename().string();
                
                // Check if file has the correct extension
                if (filename.size() > plugin_ext.size() && 
                    filename.substr(filename.size() - plugin_ext.size()) == plugin_ext)
                {
                    try
                    {
                        // Load the dynamic library. One that doesn't open is left out, and revere goes on.
                        std::unique_ptr<r_dynamic_library> lib;
                        try
                        {
                            lib = std::make_unique<r_dynamic_library>(entry.path().string());
                        }
                        catch(const std::exception& e)
                        {
                            R_LOG_ERROR("Motion plugin %s not loaded: %s", filename.c_str(), motion_plugin_load_problem(e.what()).c_str());
                            continue;
                        }

                        // Before anything else is called: a plugin built against other
                        // headers would use the host's objects with the wrong layout.
                        void* abi_symbol = nullptr;
                        try
                        {
                            abi_symbol = lib->resolve_symbol("motion_plugin_abi_version");
                        }
                        catch(const std::exception&)
                        {
                        }
                        auto abi_problem = motion_plugin_abi_problem(reinterpret_cast<abi_version_func>(abi_symbol));
                        if (!abi_problem.empty())
                        {
                            R_LOG_ERROR("Motion plugin %s not loaded: %s", filename.c_str(), abi_problem.c_str());
                            continue;
                        }

                        // Look for the required C API symbols
                        void* load_symbol = lib->resolve_symbol("load_plugin");
                        void* stop_symbol = lib->resolve_symbol("stop_plugin");
                        void* destroy_symbol = lib->resolve_symbol("destroy_plugin");
                        void* post_symbol = lib->resolve_symbol("post_motion_event");

                        // This symbol is deliberately optional so existing plugin
                        // binaries remain loadable.
                        void* post_regions_symbol = nullptr;
                        try
                        {
                            post_regions_symbol = lib->resolve_symbol("post_motion_event_regions");
                        }
                        catch(const std::exception&)
                        {
                        }

                        void* detect_symbol = nullptr;
                        try
                        {
                            detect_symbol = lib->resolve_symbol("detect_objects");
                        }
                        catch(const std::exception&)
                        {
                        }

                        if (load_symbol && destroy_symbol && post_symbol)
                        {
                            // Cast to function pointers
                            load_plugin_func load_func = reinterpret_cast<load_plugin_func>(load_symbol);
                            stop_plugin_func stop_func = stop_symbol ? reinterpret_cast<stop_plugin_func>(stop_symbol) : nullptr;
                            destroy_plugin_func destroy_func = reinterpret_cast<destroy_plugin_func>(destroy_symbol);
                            post_motion_event_func post_func = reinterpret_cast<post_motion_event_func>(post_symbol);
                            post_motion_event_regions_func post_regions_func = post_regions_symbol ? reinterpret_cast<post_motion_event_regions_func>(post_regions_symbol) : nullptr;
                            detect_objects_func detect_func = detect_symbol ? reinterpret_cast<detect_objects_func>(detect_symbol) : nullptr;

                            // Call load_plugin with host handle (this pointer cast to opaque handle)
                            r_motion_plugin_handle plugin_handle = load_func(reinterpret_cast<r_motion_event_plugin_host_handle>(this));

                            if (plugin_handle)
                            {
                                _plugins.push_back({std::move(lib), plugin_handle, stop_func, destroy_func, post_func, post_regions_func, detect_func});
                                R_LOG_INFO("Loaded motion plugin: %s", filename.c_str());
                            }
                            else
                            {
                                R_LOG_WARNING("Plugin %s load_plugin returned null", filename.c_str());
                            }
                        }
                        else
                        {
                            R_LOG_WARNING("Plugin %s does not export required symbols (load_plugin, destroy_plugin, post_motion_event)", filename.c_str());
                        }
                    }
                    catch (const std::exception& e)
                    {
                        R_LOG_WARNING("Failed to load plugin %s: %s", filename.c_str(), e.what());
                    }
                }
            }
        }
        
        R_LOG_INFO("Loaded %zu motion plugins", _plugins.size());
    }
    catch (const std::exception& e)
    {
        R_LOG_ERROR("Error loading motion plugins: %s", e.what());
    }
}

r_motion_event_plugin_host::~r_motion_event_plugin_host()
{
    // Destroy all plugins using their destroy_plugin function
    for(auto& p : _plugins)
    {
        if (p.plugin_handle && p.destroy_func)
        {
            try
            {
                p.destroy_func(p.plugin_handle);
            }
            catch (const std::exception& e)
            {
                R_LOG_ERROR("Error destroying plugin: %s", e.what());
            }
        }
    }
    _plugins.clear();
}

bool r_motion_event_plugin_host::has_object_detector() const
{
    for(auto& p : _plugins)
        if(p.plugin_handle && p.detect_func)
            return true;
    return false;
}

bool r_motion_event_plugin_host::detect_objects(const std::string& camera_id, int64_t ts, const std::vector<uint8_t>& frame_data,
                                                uint16_t width, uint16_t height, std::vector<r_detection>& out)
{
    if(_stopped)
        return false;

    struct ctx_t
    {
        const std::string* camera_id;
        int64_t ts;
        std::vector<r_detection>* out;
    } ctx {&camera_id, ts, &out};

    for(auto& p : _plugins)
    {
        if(!p.plugin_handle || !p.detect_func)
            continue;
        out.clear();
        int rc = p.detect_func(p.plugin_handle, frame_data.data(), frame_data.size(), width, height,
            [](void* userdata, const char* class_name, float confidence, float x1, float y1, float x2, float y2) {
                auto c = static_cast<ctx_t*>(userdata);
                r_detection d;
                d.camera_id = *c->camera_id;
                d.ts = c->ts;
                d.class_name = class_name ? class_name : "";
                d.confidence = confidence;
                d.x1 = x1; d.y1 = y1; d.x2 = x2; d.y2 = y2;
                c->out->push_back(d);
            }, &ctx);
        if(rc == 0)
            return true;
    }
    return false;
}

void r_motion_event_plugin_host::stop()
{
    _stopped = true;
    R_LOG_INFO("Stopping all motion plugins...");

    // Stop all plugins using their stop_plugin function
    for(auto& p : _plugins)
    {
        if (p.plugin_handle && p.stop_func)
        {
            try
            {
                R_LOG_INFO("Stopping motion plugin...");
                p.stop_func(p.plugin_handle);
                R_LOG_INFO("Motion plugin stopped.");
            }
            catch (const std::exception& e)
            {
                R_LOG_ERROR("Error stopping plugin: %s", e.what());
            }
        }
    }

    R_LOG_INFO("All motion plugins stopped.");
}

void r_motion_event_plugin_host::emit_detection(const r_detection& det)
{
    const auto posted_at_ms = wall_clock_ms();
    std::lock_guard<std::mutex> lock(_detection_consumers_mutex);
    for(auto& [cb, ud] : _detection_consumers)
        cb(ud, det, posted_at_ms);
}

void r_motion_event_plugin_host::register_detection_consumer(r_detection_callback callback, void* userdata)
{
    std::lock_guard<std::mutex> lock(_detection_consumers_mutex);
    _detection_consumers.emplace_back(callback, userdata);
}

void r_motion_event_plugin_host::post(r_motion_event evt, const std::string& camera_id, int64_t ts, const std::vector<uint8_t>& frame_data, uint16_t width, uint16_t height, const motion_region& motion_bbox)
{
    post(evt, camera_id, ts, frame_data, width, height, motion_bbox, {});
}

void r_motion_event_plugin_host::post(r_motion_event evt, const std::string& camera_id, int64_t ts, const std::vector<uint8_t>& frame_data, uint16_t width, uint16_t height, const motion_region& motion_bbox, const std::vector<motion_region>& motion_regions)
{
    std::vector<int> packed_regions;
    packed_regions.reserve(motion_regions.size() * 4);
    for(const auto& region : motion_regions)
    {
        packed_regions.push_back(region.x);
        packed_regions.push_back(region.y);
        packed_regions.push_back(region.width);
        packed_regions.push_back(region.height);
    }

    for(auto& p : _plugins)
    {
        if(p.plugin_handle && p.post_regions_func)
        {
            p.post_regions_func(
                p.plugin_handle,
                static_cast<int>(evt),
                camera_id.c_str(),
                ts,
                frame_data.data(),
                frame_data.size(),
                width,
                height,
                motion_bbox.x,
                motion_bbox.y,
                motion_bbox.width,
                motion_bbox.height,
                motion_bbox.has_motion,
                packed_regions.data(),
                motion_regions.size()
            );
        }
        else if(p.plugin_handle && p.post_func)
        {
            // Call the C API post_motion_event function
            p.post_func(
                p.plugin_handle,
                static_cast<int>(evt),
                camera_id.c_str(),
                ts,
                frame_data.data(),
                frame_data.size(),
                width,
                height,
                motion_bbox.x,
                motion_bbox.y,
                motion_bbox.width,
                motion_bbox.height,
                motion_bbox.has_motion
            );
        }
    }
}
