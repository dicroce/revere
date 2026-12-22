#ifndef __yolox_motion_plugin_h
#define __yolox_motion_plugin_h

#include "r_vss/r_motion_plugin.h"
#include "r_utils/r_macro.h"
#include "r_utils/r_blocking_q.h"
#include "r_vss/r_early_alerts.h"
#include "r_vss/r_person_tracker.h"
#include "r_vss/r_event_timing.h"
#include "r_vss/r_event_split.h"
#include <atomic>
#include <set>
#include <memory>
#include <vector>
#include <thread>
#include <mutex>
#include <map>
#include <list>
#include <set>

namespace ncnn {
    class Net;
}

namespace r_vss {
    class r_motion_event_plugin_host;
}

class yolox_motion_plugin : public r_vss::r_motion_plugin
{
public:
    struct Detection {
        float x1, y1, x2, y2;  // Bounding box coordinates
        float score;           // Confidence score
        int class_id;          // Class ID
        std::string camera_id; // Camera ID
        int64_t timestamp;     // Timestamp
    };

    struct MotionEventMessage {
        r_vss::r_motion_event evt;
        std::string camera_id;
        int64_t ts;
        std::vector<uint8_t> frame_data;
        uint16_t width;
        uint16_t height;
        r_vss::motion_region motion_bbox;
        std::vector<r_vss::motion_region> motion_regions;
        int64_t handed_at {0}; // wall clock when the host handed it to this plugin
    };

    R_API yolox_motion_plugin(r_vss::r_motion_event_plugin_host* host);
    R_API virtual ~yolox_motion_plugin();

    R_API void stop();

    // Every object YOLOX finds in one RGB24 frame (640x640), no motion filter,
    // nothing written or emitted. Safe alongside the worker thread: ncnn runs
    // each call on its own extractor.
    R_API std::vector<Detection> detect_objects(const uint8_t* rgb_data, int width, int height);
    R_API static const char* class_name(int class_id) { return get_class_name(class_id); }

    R_API virtual void post_motion_event(r_vss::r_motion_event evt, const std::string& camera_id, int64_t ts, const std::vector<uint8_t>& frame_data, uint16_t width, uint16_t height, const r_vss::motion_region& motion_bbox) override;
    R_API void post_motion_event(r_vss::r_motion_event evt, const std::string& camera_id, int64_t ts, const std::vector<uint8_t>& frame_data, uint16_t width, uint16_t height, const r_vss::motion_region& motion_bbox, const std::vector<r_vss::motion_region>& motion_regions);

private:
    r_vss::r_motion_event_plugin_host* _host;
    std::unique_ptr<ncnn::Net> _net;
    bool _initialized;
    std::atomic<bool> _running;
    std::thread _thread;
    r_utils::r_blocking_q<MotionEventMessage> _event_queue;
    std::map<std::string, std::list<Detection>> _camera_detections;
    std::map<std::string, int64_t> _camera_motion_start_time;
    // The camera's chain of events (see motion_event_continue): when its first started, and this event's place in it.
    std::map<std::string, int64_t> _camera_chain_start;
    std::map<std::string, int> _camera_chain_index;
    // The chain the records are written in. A piece of motion is written as one record for each appearance in it
    // (r_vss::split_event), and only an appearance that runs on into the next piece carries a chain on
    // (r_vss::chain_parts): the camera's chain is the record chain of its current piece, and a camera is in
    // _camera_record_chain_open while its last record ran to a cut.
    std::map<std::string, r_vss::r_event_chain> _camera_record_chain;
    std::set<std::string> _camera_record_chain_open;
    // Static anchors are learnt once a chain: from the frame that started its first event and the frame that ended
    // its last. An end is held here until the camera's next event says whether it was the chain's last (a plain
    // start: learn from it then, before that event looks for anything) or a cut (a continue: drop it). Learning from a
    // cut's frames, mid-motion, would make an anchor of someone standing still across it. When the plugin stops there is
    // no next event, and only an end that has settled is learnt from (r_vss::r_early_alerts::settled_end).
    struct pending_anchors
    {
        int64_t ts {0};
        int64_t ended_at {0};   // wall clock when the end was handed to this plugin
        std::vector<r_vss::r_early_alerts::r_seen> start_seen, end_seen;
        std::vector<r_vss::r_early_alerts::r_look> looks;
    };
    std::map<std::string, std::vector<r_vss::r_early_alerts::r_seen>> _camera_chain_start_seen;
    // Every look of the chain so far, as YOLO saw the whole frame (vehicles only): what tells a vehicle that sat
    // still all event from one that arrived (r_early_alerts::in_place_through).
    std::map<std::string, std::vector<r_vss::r_early_alerts::r_look>> _camera_chain_looks;
    void _note_look(const std::string& camera_id, int64_t ts, const std::vector<Detection>& whole_frame);
    std::map<std::string, pending_anchors> _camera_pending_anchors;
    void _learn_pending_anchors(const std::string& camera_id);
    std::map<std::string, std::set<int>> _camera_disproven_classes; // Classes detected but not overlapping motion
    std::mutex _buffer_mutex; // Protects _camera_buffered_update and _camera_last_periodic_ts
    std::map<std::string, MotionEventMessage> _camera_buffered_update; // Most recent UPDATE frame per camera
    std::map<std::string, int64_t> _camera_last_periodic_ts; // Timestamp of last queued periodic frame per camera
    std::map<std::string, int64_t> _camera_last_processed_ts; // Timestamp of last processed frame per camera (worker thread only)
    std::map<std::string, std::vector<Detection>> _camera_start_frame_detections;
    std::map<std::string, std::vector<Detection>> _camera_end_frame_detections;
    // What the event's newest look after its start frame saw, whole frame: it stands in for the end frame of an event
    // that ends as the plugin stops, which isn't looked at.
    std::map<std::string, std::vector<Detection>> _camera_last_look;
    r_vss::r_early_alerts _early;
    // Person tracking (REVERE_YOLOX_TRACK_PEOPLE=1, off by default): while anyone may still be matched it is looked at
    // every TRACK_LOOK_MS, not every SLOW_LOOK_MS once its early alert has gone, and each look's people are matched to
    // the last look's (r_vss::r_person_tracker) for a person id and a running count.
    bool _track_people {false};
    r_vss::r_person_tracker _tracker;
    static constexpr int64_t TRACK_LOOK_MS = 1000;
    std::map<std::string, r_vss::r_event_timing> _camera_timing; // Wall-clock stage times per camera's current event

    void _entry_point();
    void _process_motion_event(const MotionEventMessage& msg);
    std::vector<Detection> detect_persons(const uint8_t* rgb_data, int width, int height, const std::string& camera_id, int64_t timestamp, const r_vss::motion_region& motion_bbox, const std::vector<r_vss::motion_region>& motion_regions, std::vector<Detection>* unfiltered_detections = nullptr);
    void _analyze_and_log_detections(const std::string& camera_id, int64_t end_time_ms);
    // Notes a key frame YOLOX just ran on for the camera's event, and how many detections it added.
    void _record_look(const std::string& camera_id, int64_t ts, size_t n_dets);
    // Puts the first person, vehicle or animal of each class in an event on
    // the detection bus as soon as YOLOX sees it (r_vss::r_early_alerts), and logs each decision.
    void _early_alerts_for(const std::string& camera_id, const std::vector<Detection>& detections);
    std::string _anchors_path() const;
    void _save_anchors();
    static const char* get_class_name(int class_id);
};

#endif
