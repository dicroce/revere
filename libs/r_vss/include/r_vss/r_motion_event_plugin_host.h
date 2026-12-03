
#ifndef __r_motion_event_plugin_host_h
#define __r_motion_event_plugin_host_h

#include "r_vss/r_motion_event_sink.h"
#include "r_vss/r_motion_plugin.h"
#include "r_utils/r_dynamic_library.h"
#include "r_utils/r_macro.h"
#include "r_disco/r_devices.h"

#include <atomic>
#include <list>
#include <map>
#include <mutex>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace r_vss
{

class r_stream_keeper;

struct r_detection
{
    std::string camera_id;
    int64_t     ts;
    std::string class_name;
    float       confidence;
    float       x1, y1, x2, y2;  // 640x640 letterbox space
    // Where it came from: "" for object detection (YOLO); "camera" for a class
    // the camera reported itself ("person", "vehicle", "animal"), which has no
    // box and no confidence: both are 0.
    std::string source;
};

// A camera's own report, with no box or confidence.
inline bool is_camera_report(const r_detection& d) { return d.source == "camera"; }

// Why a motion plugin can't be loaded, from its motion_plugin_abi_version
// (null when it doesn't export one: built before the check), or "" when its
// version is this host's R_MOTION_PLUGIN_ABI_VERSION.
R_API std::string motion_plugin_abi_problem(int (*abi_version)());

// Why a motion plugin's library couldn't be opened, from the loader's error (r_dynamic_library's). The ABI version
// can't be asked of a library that doesn't open, and one built for another Revere often doesn't: it needs a function
// this Revere's libraries no longer have under that name. That case says so, and to rebuild it; any other is
// plugin_load_error_text()'s words.
R_API std::string motion_plugin_load_problem(const std::string& error);

// posted_at_ms: gateway wall clock (epoch ms) when the detection was put on the bus.
typedef void (*r_detection_callback)(void* userdata, const r_detection& det, int64_t posted_at_ms);

class r_motion_event_plugin_host : public r_motion_event_sink
{
public:
    R_API r_motion_event_plugin_host(r_disco::r_devices& devices, const std::string& top_dir, r_stream_keeper& stream_keeper);
    R_API ~r_motion_event_plugin_host();

    // Stop all plugins - signals them to stop processing and waits for threads to finish
    // Must be called before gst_deinit() to ensure clean shutdown
    R_API void stop();

    R_API void post(r_motion_event evt, const std::string& camera_id, int64_t ts, const std::vector<uint8_t>& frame_data, uint16_t width, uint16_t height, const motion_region& motion_bbox) override;
    R_API void post(r_motion_event evt, const std::string& camera_id, int64_t ts, const std::vector<uint8_t>& frame_data, uint16_t width, uint16_t height, const motion_region& motion_bbox, const std::vector<motion_region>& motion_regions) override;

    // Object detection on one RGB24 frame by the first plugin that offers it
    // (detect_objects), with no side effects; false if none could. Fills in
    // camera_id and ts on each detection.
    R_API bool has_object_detector() const;
    R_API bool detect_objects(const std::string& camera_id, int64_t ts, const std::vector<uint8_t>& frame_data,
                              uint16_t width, uint16_t height, std::vector<r_detection>& out);

    R_API void emit_detection(const r_detection& det);
    R_API void register_detection_consumer(r_detection_callback callback, void* userdata);

    r_disco::r_devices& get_devices() { return _devices; }
    const std::string& get_top_dir() const { return _top_dir; }
    r_stream_keeper& get_stream_keeper() { return _stream_keeper; }

private:
    struct plugin_info
    {
        std::unique_ptr<r_utils::r_dynamic_library> library;
        r_motion_plugin_handle plugin_handle;  // Changed to use C API handle
        void (*stop_func)(r_motion_plugin_handle);  // Function pointer to stop_plugin
        void (*destroy_func)(r_motion_plugin_handle);  // Function pointer to destroy_plugin
        void (*post_func)(r_motion_plugin_handle, int, const char*, int64_t, const uint8_t*, size_t, uint16_t, uint16_t, int, int, int, int, bool);  // Function pointer to post_motion_event
        void (*post_regions_func)(r_motion_plugin_handle, int, const char*, int64_t, const uint8_t*, size_t, uint16_t, uint16_t, int, int, int, int, bool, const int*, size_t); // Optional v2 entry point
        int (*detect_func)(r_motion_plugin_handle, const uint8_t*, size_t, uint16_t, uint16_t, r_object_detection_cb, void*); // Optional
    };

    r_disco::r_devices& _devices;
    std::string _top_dir;
    r_stream_keeper& _stream_keeper;
    std::list<plugin_info> _plugins;
    std::vector<std::pair<r_detection_callback, void*>> _detection_consumers;
    std::atomic<bool> _stopped {false};
    std::mutex _detection_consumers_mutex;
};

}

#endif
