#include "yolox_motion_plugin.h"
#include "r_utils/r_logger.h"
#include "r_vss/r_motion_event_plugin_host.h"
#include "r_vss/r_stream_keeper.h"
#include "r_utils/r_file.h"
#include "r_disco/r_devices.h"
#include "r_utils/r_time_utils.h"
#include "r_utils/r_std_utils.h"
#include "r_vss/r_detection_cap.h"
#include "r_vss/r_event_split.h"
#include "r_vss/r_tier_outputs.h"
#include <memory>
#include <vector>
#include <algorithm>
#include <fstream>
#include <string>
#include <cmath>
#include <cstdlib>
#include <map>
#include <list>
#include <set>
#include <net.h>
#include <cpu.h>
#include <opencv2/opencv.hpp>

using namespace r_utils;

namespace
{
// The model: models/yolox/<MODEL_NAME>.{param,bin}, converted from an
// official YOLOX checkpoint by tools/yolox/export_yolox_ncnn.py (no decode in
// the graph: raw regression + objectness + 80 COCO class scores per anchor).
const char* const MODEL_NAME = "yolox_s";
// Square input the network runs at. Frames arrive 640x640 letterboxed; any
// other size is resized to it and boxes are scaled back to 640 space.
const int MODEL_INPUT_SIZE = 640;
const int FRAME_SIZE = 640;
const int NUM_CLASSES = 80;
const int STRIDES[] = {8, 16, 32};
// Score = objectness * class score. Same starting point as the old yolov8
// plugin's 0.65 class score; to be calibrated against it.
const float DEFAULT_CONF_THRESHOLD = 0.65f;
const float NMS_THRESHOLD = 0.45f;

// REVERE_YOLOX_CONF_THRESHOLD (0..1) overrides it, for calibration
// (tools/detector_harness needs the detections under the default too).
float conf_threshold()
{
    static const float threshold = []() {
        const std::string env = r_std_utils::get_env("REVERE_YOLOX_CONF_THRESHOLD");
        if (!env.empty()) {
            char* end = nullptr;
            const float v = strtof(env.c_str(), &end);
            if (end != env.c_str() && v > 0.0f && v <= 1.0f) {
                R_LOG_INFO("yolox_motion_plugin: confidence threshold %.3f (REVERE_YOLOX_CONF_THRESHOLD)", v);
                return v;
            }
            R_LOG_WARNING("yolox_motion_plugin: ignoring REVERE_YOLOX_CONF_THRESHOLD=%s (want 0..1)", env.c_str());
        }
        return DEFAULT_CONF_THRESHOLD;
    }();
    return threshold;
}
}

yolox_motion_plugin::yolox_motion_plugin(r_vss::r_motion_event_plugin_host* host)
    : _host(host),
      _initialized(false),
      _running(false)
{
    _track_people = r_std_utils::get_env("REVERE_YOLOX_TRACK_PEOPLE") == "1";
    if (_track_people)
        R_LOG_INFO("yolox_motion_plugin: tracking people, a look every %lldms while anyone is in view (REVERE_YOLOX_TRACK_PEOPLE)", (long long)TRACK_LOOK_MS);
    try {
        auto working_directory = r_fs::working_directory();

        auto params_path = working_directory + "/models/yolox/" + MODEL_NAME + ".param";
        auto bin_path = working_directory + "/models/yolox/" + MODEL_NAME + ".bin";

        // Create NCNN network instance
        _net = std::make_unique<ncnn::Net>();

        // Configure NCNN options BEFORE loading model
        _net->opt.use_vulkan_compute = false;  // Use CPU for now
        _net->opt.num_threads = ncnn::get_big_cpu_count();

        // Load model
        int ret_param = _net->load_param(params_path.c_str());
        if (ret_param != 0) {
            R_LOG_ERROR("yolox_motion_plugin: Failed to load model param file: %s (ret=%d)", params_path.c_str(), ret_param);
            _net.reset();
            return;
        }

        int ret_bin = _net->load_model(bin_path.c_str());
        if (ret_bin != 0) {
            R_LOG_ERROR("yolox_motion_plugin: Failed to load model bin file: %s (ret=%d)", bin_path.c_str(), ret_bin);
            _net.reset();
            return;
        }

        _initialized = true;

        // Static anchors learnt before a restart (see r_vss::r_early_alerts).
        auto anchors_path = _anchors_path();
        if (!anchors_path.empty() && r_fs::file_exists(anchors_path)) {
            auto bytes = r_fs::read_file(anchors_path);
            _early.from_json(std::string(bytes.begin(), bytes.end()));
        }

        // Start processing thread
        _running = true;
        _thread = std::thread(&yolox_motion_plugin::_entry_point, this);

    } catch (const std::exception& e) {
        R_LOG_ERROR("yolox_motion_plugin: Failed to initialize: %s", e.what());
        _initialized = false;
    }
}

yolox_motion_plugin::~yolox_motion_plugin()
{
    stop();

    // Clean up network
    _net.reset();
}

void yolox_motion_plugin::stop()
{
    // Stop processing thread
    if (_running) {
        _running = false;
        _event_queue.wake();

        if (_thread.joinable()) {
            _thread.join();
        }

        // The worker is gone: learn what each camera's last chain left pending. Not from an end that has only just come:
        // the motion engine stopped right before this, and ended the events still open mid-motion.
        const int64_t now = r_vss::wall_clock_ms();
        std::vector<std::string> pending;
        for (const auto& p : _camera_pending_anchors) {
            if (r_vss::r_early_alerts::settled_end(p.second.ended_at, now))
                pending.push_back(p.first);
            else
                R_LOG_INFO("yolox_motion_plugin: anchors on %s: none learnt from an event that ended %lld ms before the stop",
                           p.first.c_str(), (long long)(now - p.second.ended_at));
        }
        for (const auto& camera_id : pending)
            _learn_pending_anchors(camera_id);
    }
}

void yolox_motion_plugin::_learn_pending_anchors(const std::string& camera_id)
{
    auto it = _camera_pending_anchors.find(camera_id);
    if (it == _camera_pending_anchors.end())
        return;
    auto p = std::move(it->second);
    _camera_pending_anchors.erase(it);
    try {
        std::vector<std::string> notes;
        if (_early.event_ended(camera_id, p.ts, p.start_seen, p.end_seen, &notes, &p.looks))
            _save_anchors();
        R_LOG_INFO("yolox_motion_plugin: anchors on %s: start frame %zu detections, end frame %zu, %zu anchors active",
                   camera_id.c_str(), p.start_seen.size(), p.end_seen.size(), _early.anchor_count(camera_id, p.ts));
        for (const auto& n : notes)
            R_LOG_INFO("yolox_motion_plugin: anchors on %s: %s", camera_id.c_str(), n.c_str());
    } catch (const std::exception& e) {
        R_LOG_ERROR("yolox_motion_plugin: couldn't learn anchors for %s: %s", camera_id.c_str(), e.what());
    }
}

void yolox_motion_plugin::post_motion_event(r_vss::r_motion_event evt, const std::string& camera_id, int64_t ts, const std::vector<uint8_t>& frame_data, uint16_t width, uint16_t height, const r_vss::motion_region& motion_bbox)
{
    post_motion_event(evt, camera_id, ts, frame_data, width, height, motion_bbox, {});
}

void yolox_motion_plugin::post_motion_event(r_vss::r_motion_event evt, const std::string& camera_id, int64_t ts, const std::vector<uint8_t>& frame_data, uint16_t width, uint16_t height, const r_vss::motion_region& motion_bbox, const std::vector<r_vss::motion_region>& motion_regions)
{
    if (!_running)
        return;

    MotionEventMessage msg;
    msg.evt = evt;
    msg.camera_id = camera_id;
    msg.ts = ts;
    msg.frame_data = frame_data;
    msg.width = width;
    msg.height = height;
    msg.motion_bbox = motion_bbox;
    msg.motion_regions = motion_regions;
    msg.handed_at = r_vss::wall_clock_ms();

    if (evt == r_vss::motion_event_update) {
        // UPDATE frames: buffer them, and queue periodic frames: every second
        // until the event has sent an early alert, then every 5 seconds.
        // Tracking people: about once a second while anyone may still be matched (seen within LOST_AFTER_MS), so a
        // look that misses someone is followed soon enough by one that finds them again.
        const int64_t LONG_EVENT_INTERVAL_MS = (_track_people && _tracker.tracking(camera_id, ts))
            ? TRACK_LOOK_MS : _early.look_interval_ms(camera_id);
        bool should_queue_periodic = false;

        {
            std::lock_guard<std::mutex> lock(_buffer_mutex);
            _camera_buffered_update[camera_id] = msg; // Buffer the latest

            // Check if we should queue a periodic frame
            auto last_periodic_it = _camera_last_periodic_ts.find(camera_id);
            int64_t last_ts = (last_periodic_it != _camera_last_periodic_ts.end()) ? last_periodic_it->second : 0;

            if (last_ts > 0 && (ts - last_ts) >= LONG_EVENT_INTERVAL_MS) {
                should_queue_periodic = true;
                _camera_last_periodic_ts[camera_id] = ts;
            }
        }

        if (should_queue_periodic) {
            // Queue this frame as a periodic update
            const size_t MAX_QUEUE_DEPTH = 30;
            if (_event_queue.size() < MAX_QUEUE_DEPTH) {
                _event_queue.post(msg);
            }
        }
        return;
    }

    // START and END events go to the queue
    // Drop if queue is too deep (system performance limit)
    const size_t MAX_QUEUE_DEPTH = 30;
    if (_event_queue.size() >= MAX_QUEUE_DEPTH) {
        R_LOG_WARNING("yolox_motion_plugin: System performance limit exceeded - dropping frame (queue depth: %zu)", _event_queue.size());
        return;
    }

    _event_queue.post(msg);
}

void yolox_motion_plugin::_entry_point()
{
    while (_running) {
        try {
            auto maybe_msg = _event_queue.poll();
            if (!maybe_msg.is_null()) {
                _process_motion_event(maybe_msg.value());
            }

        } catch (const std::exception& e) {
            R_LOG_ERROR("yolox_motion_plugin: Error in worker thread: %s", e.what());
        }
    }

    // Stopping. The motion engine stopped first and ended the events still open, so their ends are among what is
    // queued: what was seen in them is written now, or the events stay without it. Nothing more is looked at (see
    // _process_motion_event), so this is quick however much is queued.
    while (_event_queue.size() > 0) {
        try {
            auto maybe_msg = _event_queue.poll(std::chrono::milliseconds(1));
            if (!maybe_msg.is_null()) {
                _process_motion_event(maybe_msg.value());
            }
        } catch (const std::exception& e) {
            R_LOG_ERROR("yolox_motion_plugin: Error in worker thread: %s", e.what());
        }
    }
}

void yolox_motion_plugin::_process_motion_event(const MotionEventMessage& msg)
{
    if (!_initialized || !_host) {
        return;
    }

    try {
        // Stopping: no more looks. Detection on what is queued could hold the stop up for seconds, and a quit that runs
        // long is killed.
        const bool look = _running;
        const bool continues = (msg.evt == r_vss::motion_event_continue);
        if (msg.evt == r_vss::motion_event_start || continues) {
            // The chain: an event that continues the camera's last one (cut at the engine's max event length) keeps
            // the chain's start and counts on, for the record (chain_start_time, chain_index).
            const bool in_chain = continues && _camera_chain_start.count(msg.camera_id);
            if (in_chain) {
                ++_camera_chain_index[msg.camera_id];
                _camera_pending_anchors.erase(msg.camera_id);   // that end was a cut
            } else {
                _learn_pending_anchors(msg.camera_id);          // the last chain's end was its last
                _camera_chain_start[msg.camera_id] = msg.ts;
                _camera_chain_index[msg.camera_id] = 0;
                _camera_chain_start_seen.erase(msg.camera_id);
                _camera_chain_looks.erase(msg.camera_id);
            }
            // The records' chain: on into this piece only if the last record ran to the cut.
            if (continues && _camera_record_chain_open.count(msg.camera_id))
                ++_camera_record_chain[msg.camera_id].index;
            else
                _camera_record_chain[msg.camera_id] = {msg.ts, 0};
            _camera_record_chain_open.erase(msg.camera_id);

            // Clear any existing detections for this camera (handle missing end events)
            _camera_detections[msg.camera_id].clear();
            _camera_disproven_classes[msg.camera_id].clear();
            _camera_start_frame_detections.erase(msg.camera_id);
            _camera_end_frame_detections.erase(msg.camera_id);
            _camera_last_look.erase(msg.camera_id);
            {
                std::lock_guard<std::mutex> lock(_buffer_mutex);
                _camera_buffered_update.erase(msg.camera_id);
                _camera_last_periodic_ts[msg.camera_id] = msg.ts; // Initialize for periodic frame tracking
            }
            // Record motion start time
            _camera_motion_start_time[msg.camera_id] = msg.ts;
            _early.event_started(msg.camera_id, continues);
            if (_track_people)
                _tracker.event_started(msg.camera_id, continues);
            _camera_timing[msg.camera_id] = r_vss::r_event_timing();
            _camera_timing[msg.camera_id].confirmed_at = msg.handed_at;

            // Process START frame immediately
            size_t expected_size = msg.width * msg.height * 3;
            if (look && msg.frame_data.size() == expected_size) {
                std::vector<Detection> endpoint_detections;
                auto detections = detect_persons(msg.frame_data.data(), msg.width, msg.height, msg.camera_id, msg.ts, msg.motion_bbox, msg.motion_regions, &endpoint_detections);
                if (!in_chain) {
                    auto& seen = _camera_chain_start_seen[msg.camera_id];
                    for (const auto& d : endpoint_detections)
                        seen.push_back({get_class_name(d.class_id), {d.x1, d.y1, d.x2, d.y2}});
                }
                _note_look(msg.camera_id, msg.ts, endpoint_detections);
                _camera_start_frame_detections[msg.camera_id] = std::move(endpoint_detections);
                const bool kept = r_vss::has_valid_motion_evidence(msg.motion_bbox, msg.motion_regions);
                _record_look(msg.camera_id, msg.ts, kept ? detections.size() : 0);
                if(kept)
                {
                    _camera_detections[msg.camera_id].insert(_camera_detections[msg.camera_id].end(), detections.begin(), detections.end());
                    _early_alerts_for(msg.camera_id, detections);
                }
                _camera_last_processed_ts[msg.camera_id] = msg.ts;
            }
        }

        // Periodic UPDATE events come through the queue for long events
        if (msg.evt == r_vss::motion_event_update) {
            size_t expected_size = msg.width * msg.height * 3;
            if (look && msg.frame_data.size() == expected_size) {
                std::vector<Detection> whole_frame;
                auto detections = detect_persons(msg.frame_data.data(), msg.width, msg.height, msg.camera_id, msg.ts, msg.motion_bbox, msg.motion_regions, &whole_frame);
                _note_look(msg.camera_id, msg.ts, whole_frame);
                _record_look(msg.camera_id, msg.ts, detections.size());
                _camera_detections[msg.camera_id].insert(_camera_detections[msg.camera_id].end(), detections.begin(), detections.end());
                _camera_last_processed_ts[msg.camera_id] = msg.ts;
                _early_alerts_for(msg.camera_id, detections);
                _camera_last_look[msg.camera_id] = std::move(whole_frame);
            }
        }

        if (msg.evt == r_vss::motion_event_end) {
            _camera_timing[msg.camera_id].ended_at = msg.handed_at;

            // Grab the buffered UPDATE frame (if any) under lock, and clear periodic tracking
            MotionEventMessage buffered;
            bool have_buffered = false;
            {
                std::lock_guard<std::mutex> lock(_buffer_mutex);
                auto buffered_it = _camera_buffered_update.find(msg.camera_id);
                if (buffered_it != _camera_buffered_update.end()) {
                    buffered = std::move(buffered_it->second);
                    have_buffered = true;
                    _camera_buffered_update.erase(buffered_it);
                }
                _camera_last_periodic_ts.erase(msg.camera_id);
            }

            // Process buffered UPDATE frame if we have one (middle frame)
            // Skip if it's older than the last processed frame (we already sent a PERIODIC frame after it)
            if (look && have_buffered) {
                auto last_ts_it = _camera_last_processed_ts.find(msg.camera_id);
                bool should_process = (last_ts_it == _camera_last_processed_ts.end()) ||
                                      (buffered.ts > last_ts_it->second);

                if (should_process) {
                    size_t expected_size = buffered.width * buffered.height * 3;
                    if (buffered.frame_data.size() == expected_size) {
                        std::vector<Detection> whole_frame;
                        auto detections = detect_persons(buffered.frame_data.data(), buffered.width, buffered.height, buffered.camera_id, buffered.ts, buffered.motion_bbox, buffered.motion_regions, &whole_frame);
                        _note_look(msg.camera_id, buffered.ts, whole_frame);
                        _record_look(msg.camera_id, buffered.ts, detections.size());
                        _camera_detections[msg.camera_id].insert(_camera_detections[msg.camera_id].end(), detections.begin(), detections.end());
                        _camera_last_look[msg.camera_id] = std::move(whole_frame);
                    }
                }
            }

            const auto start_ts_it = _camera_motion_start_time.find(msg.camera_id);
            const bool ends_on_start_frame = (start_ts_it != _camera_motion_start_time.end()) &&
                r_vss::r_early_alerts::ends_on_start_frame(start_ts_it->second, msg.ts, _camera_last_look.count(msg.camera_id) > 0);

            // Process END frame
            size_t expected_size = msg.width * msg.height * 3;
            if (ends_on_start_frame) {
                // Already looked at, and no end frame to compare with: everything sits still between a frame and itself,
                // and the person who started the event would be left out of its record.
            } else if (!look) {
                // Not looked at: what the last look saw is in its place, so an object that sat still from the event's
                // start until then is left out of the record as it would be. With no look since the start frame there
                // is nothing to tell it by, and what the start frame saw moving is kept.
                auto last_it = _camera_last_look.find(msg.camera_id);
                if (last_it != _camera_last_look.end())
                    _camera_end_frame_detections[msg.camera_id] = std::move(last_it->second);
            } else if (msg.frame_data.size() == expected_size) {
                std::vector<Detection> endpoint_detections;
                auto detections = detect_persons(msg.frame_data.data(), msg.width, msg.height, msg.camera_id, msg.ts, msg.motion_bbox, msg.motion_regions, &endpoint_detections);
                _note_look(msg.camera_id, msg.ts, endpoint_detections);
                _camera_end_frame_detections[msg.camera_id] = std::move(endpoint_detections);
                // Endpoint inference is also used to identify static objects. Do not
                // promote an unfiltered END-frame recognition when the frame itself
                // contains no current motion evidence.
                const bool kept = r_vss::has_valid_motion_evidence(msg.motion_bbox, msg.motion_regions);
                _record_look(msg.camera_id, msg.ts, kept ? detections.size() : 0);
                if(kept)
                    _camera_detections[msg.camera_id].insert(_camera_detections[msg.camera_id].end(), detections.begin(), detections.end());
            }

            // Analyze all detections for this motion sequence and log results
            if (_track_people)
                R_LOG_INFO("yolox_motion_plugin: %s people: %zu seen this event, %zu at most at once, %zu in view at its end",
                           msg.camera_id.c_str(), _tracker.people_seen(msg.camera_id), _tracker.most_at_once(msg.camera_id), _tracker.in_view(msg.camera_id));
            _analyze_and_log_detections(msg.camera_id, msg.ts);

            // Static anchors, from the frames that started the chain and ended this event: held until the next event
            // says whether this end was the chain's last (see _camera_pending_anchors). Not without a look at an end frame:
            // when the plugin is stopping, what sat still up to an earlier look may have left since.
            if (look && !ends_on_start_frame) {
                pending_anchors pending;
                pending.ts = msg.ts;
                pending.ended_at = msg.handed_at;
                pending.start_seen = _camera_chain_start_seen[msg.camera_id];
                pending.looks = _camera_chain_looks[msg.camera_id];
                for (const auto& d : _camera_end_frame_detections[msg.camera_id])
                    pending.end_seen.push_back({get_class_name(d.class_id), {d.x1, d.y1, d.x2, d.y2}});
                _camera_pending_anchors[msg.camera_id] = std::move(pending);
            }

            // Clear the detection list for this camera
            _camera_detections[msg.camera_id].clear();
            _camera_motion_start_time.erase(msg.camera_id);
            _camera_disproven_classes.erase(msg.camera_id);
            _camera_last_processed_ts.erase(msg.camera_id);
            _camera_start_frame_detections.erase(msg.camera_id);
            _camera_end_frame_detections.erase(msg.camera_id);
            _camera_last_look.erase(msg.camera_id);
            _camera_timing.erase(msg.camera_id);
        }

    } catch (const std::exception& e) {
        R_LOG_ERROR("yolox_motion_plugin: Failed to process motion event: %s", e.what());
    }
}

std::vector<yolox_motion_plugin::Detection> yolox_motion_plugin::detect_persons(const uint8_t* rgb_data, int width, int height, const std::string& camera_id, int64_t timestamp, const r_vss::motion_region& motion_bbox, const std::vector<r_vss::motion_region>& motion_regions, std::vector<Detection>* unfiltered_detections)
{
    std::vector<Detection> detections;

    if (!_initialized || !_net) {
        return detections;
    }

    try {
        // Input is 640x640 letterboxed RGB from the motion engine. YOLOX wants
        // BGR, 0..255, no normalisation; resized only if the model runs at
        // another size.
        if (width <= 0 || height <= 0) {
            return detections;
        }

        ncnn::Mat in = (width == MODEL_INPUT_SIZE && height == MODEL_INPUT_SIZE)
            ? ncnn::Mat::from_pixels(rgb_data, ncnn::Mat::PIXEL_RGB2BGR, width, height)
            : ncnn::Mat::from_pixels_resize(rgb_data, ncnn::Mat::PIXEL_RGB2BGR, width, height, MODEL_INPUT_SIZE, MODEL_INPUT_SIZE);
        if (in.empty()) {
            return detections;
        }

        // Model space back to the frame's (640) space.
        const float scale_x = (float)width / MODEL_INPUT_SIZE;
        const float scale_y = (float)height / MODEL_INPUT_SIZE;
        const float max_x = (float)width - 1.0f;
        const float max_y = (float)height - 1.0f;

        // Create extractor and run inference
        ncnn::Extractor ex = _net->create_extractor();

        int ret = ex.input("in0", in);
        if (ret != 0) {
            return detections;
        }

        ncnn::Mat out;
        ret = ex.extract("out0", out);
        if (ret != 0) {
            return detections;
        }

        // Check if output is empty
        if (out.empty()) {
            return detections;  // Empty detections is valid - nothing found
        }

        // YOLOX post-processing. Output: w=85 (dx, dy, log w, log h, objectness,
        // 80 class scores; sigmoids already applied), h=8400 anchors ordered
        // stride 8, 16, 32, row-major over each stride's grid.
        const float conf_threshold = ::conf_threshold();
        const float nms_threshold = NMS_THRESHOLD;

        int expected_anchors = 0;
        for (int stride : STRIDES)
            expected_anchors += (MODEL_INPUT_SIZE / stride) * (MODEL_INPUT_SIZE / stride);

        if (out.w == 5 + NUM_CLASSES && out.h == expected_anchors && out.c == 1) {
            std::vector<Detection> proposals;

            int anchor = 0;
            for (int stride : STRIDES) {
                const int grid = MODEL_INPUT_SIZE / stride;
                for (int gy = 0; gy < grid; gy++) {
                    for (int gx = 0; gx < grid; gx++, anchor++) {
                        const float* row = out.row(anchor);

                        const float objectness = row[4];
                        if (objectness < conf_threshold) {
                            continue;  // score = objectness * class score <= objectness
                        }

                        float max_class_score = 0.0f;
                        int max_class_id = -1;
                        for (int j = 0; j < NUM_CLASSES; j++) {
                            if (row[5 + j] > max_class_score) {
                                max_class_score = row[5 + j];
                                max_class_id = j;
                            }
                        }

                        const float score = objectness * max_class_score;
                        if (max_class_id < 0 || score < conf_threshold) {
                            continue;
                        }

                        // Decode against the grid, in model space.
                        const float cx = (row[0] + gx) * stride;
                        const float cy = (row[1] + gy) * stride;
                        const float bw = std::exp(row[2]) * stride;
                        const float bh = std::exp(row[3]) * stride;

                        Detection detection;
                        detection.x1 = (cx - bw * 0.5f) * scale_x;
                        detection.y1 = (cy - bh * 0.5f) * scale_y;
                        detection.x2 = (cx + bw * 0.5f) * scale_x;
                        detection.y2 = (cy + bh * 0.5f) * scale_y;
                        detection.score = score;
                        detection.class_id = max_class_id;
                        detection.camera_id = camera_id;
                        detection.timestamp = timestamp;

                        // Clamp to image bounds (640x640)
                        detection.x1 = std::max(0.0f, std::min(max_x, detection.x1));
                        detection.y1 = std::max(0.0f, std::min(max_y, detection.y1));
                        detection.x2 = std::max(0.0f, std::min(max_x, detection.x2));
                        detection.y2 = std::max(0.0f, std::min(max_y, detection.y2));

                        proposals.push_back(detection);
                    }
                }
            }
            
            // Apply NMS (Non-Maximum Suppression) - only within same class
            std::vector<int> indices;
            for (int i = 0; i < proposals.size(); i++) {
                indices.push_back(i);
            }

            // Sort by confidence (descending)
            std::sort(indices.begin(), indices.end(), [&](int a, int b) {
                return proposals[a].score > proposals[b].score;
            });

            std::vector<bool> suppressed(proposals.size(), false);
            std::vector<Detection> nms_detections;

            for (int i = 0; i < indices.size(); i++) {
                if (suppressed[indices[i]]) continue;

                nms_detections.push_back(proposals[indices[i]]);

                // Suppress overlapping detections of the same class
                for (int j = i + 1; j < indices.size(); j++) {
                    if (suppressed[indices[j]]) continue;

                    const auto& det1 = proposals[indices[i]];
                    const auto& det2 = proposals[indices[j]];

                    // Only suppress if same class
                    if (det1.class_id != det2.class_id) continue;

                    // Calculate IoU
                    float inter_x1 = std::max(det1.x1, det2.x1);
                    float inter_y1 = std::max(det1.y1, det2.y1);
                    float inter_x2 = std::min(det1.x2, det2.x2);
                    float inter_y2 = std::min(det1.y2, det2.y2);

                    if (inter_x1 < inter_x2 && inter_y1 < inter_y2) {
                        float inter_area = (inter_x2 - inter_x1) * (inter_y2 - inter_y1);
                        float area1 = (det1.x2 - det1.x1) * (det1.y2 - det1.y1);
                        float area2 = (det2.x2 - det2.x1) * (det2.y2 - det2.y1);
                        float union_area = area1 + area2 - inter_area;

                        if (union_area > 0) {
                            float iou = inter_area / union_area;
                            if (iou > nms_threshold) {
                                suppressed[indices[j]] = true;
                            }
                        }
                    }
                }
            }

            // A detection must be spatially explained by motion. Individual connected
            // components prevent the empty space inside a large union box from admitting
            // unrelated parked objects. The union box remains a compatibility fallback.
            const float motion_margin = 32.0f; // pixels in 640x640 space (~5% of frame)

            if(unfiltered_detections)
                *unfiltered_detections = nms_detections;

            for(const auto& det : nms_detections) {
                const float center_x = (det.x1 + det.x2) * 0.5f;
                const float center_y = (det.y1 + det.y2) * 0.5f;
                if(r_vss::motion_evidence_contains_point(
                       motion_bbox, motion_regions, center_x, center_y, motion_margin)) {
                    detections.push_back(det);
                }
            }
        } else {
            // A model converted with other settings (decode in the graph,
            // another input size or class count) finds nothing; say so once.
            static bool logged = false;
            if (!logged) {
                logged = true;
                R_LOG_ERROR("yolox_motion_plugin: unexpected model output w=%d h=%d c=%d (want w=%d h=%d c=1); no detections",
                            out.w, out.h, out.c, 5 + NUM_CLASSES, expected_anchors);
            }
        }

    } catch (const std::exception& e) {
        R_LOG_ERROR("yolox_motion_plugin: YOLOX detection failed: %s", e.what());
    }
    
    return detections;
}

std::vector<yolox_motion_plugin::Detection> yolox_motion_plugin::detect_objects(const uint8_t* rgb_data, int width, int height)
{
    if (!_running)
        return {};
    // No motion evidence: every detection passes the region filter.
    r_vss::motion_region none = {0, 0, 0, 0, false};
    return detect_persons(rgb_data, width, height, std::string(), 0, none, {});
}

void yolox_motion_plugin::_record_look(const std::string& camera_id, int64_t ts, size_t n_dets)
{
    r_vss::add_look(_camera_timing[camera_id], {ts, r_vss::wall_clock_ms(), (int)n_dets});
}

void yolox_motion_plugin::_analyze_and_log_detections(const std::string& camera_id, int64_t end_time_ms)
{
    auto& devices = _host->get_devices();

    auto maybe_camera = devices.get_camera_by_id(camera_id);

    if(maybe_camera.is_null()) {
        return;
    }

    auto maybe_friendly_name = maybe_camera->friendly_name;

    auto it = _camera_detections.find(camera_id);
    if (it == _camera_detections.end() || it->second.empty()) {
        return;
    }

    // Get start time for this motion event
    int64_t start_time_ms = end_time_ms; // fallback if not found
    auto start_it = _camera_motion_start_time.find(camera_id);
    if (start_it != _camera_motion_start_time.end()) {
        start_time_ms = start_it->second;
    }

    // Get disproven classes for this camera
    std::set<int> disproven;
    auto disproven_it = _camera_disproven_classes.find(camera_id);
    if (disproven_it != _camera_disproven_classes.end()) {
        disproven = disproven_it->second;
    }

    // Suppress individual static objects, not their entire class. Class-wide
    // suppression loses a moving car whenever a different parked car is present.
    std::vector<Detection> static_anchors;
    {
        const float static_iou_threshold = 0.85f;
        auto sf_it = _camera_start_frame_detections.find(camera_id);
        auto ef_it = _camera_end_frame_detections.find(camera_id);
        if (sf_it != _camera_start_frame_detections.end() && ef_it != _camera_end_frame_detections.end()) {
            for (const auto& sd : sf_it->second) {
                for (const auto& ed : ef_it->second) {
                    if (sd.class_id != ed.class_id) continue;
                    float ix1 = std::max(sd.x1, ed.x1), iy1 = std::max(sd.y1, ed.y1);
                    float ix2 = std::min(sd.x2, ed.x2), iy2 = std::min(sd.y2, ed.y2);
                    if (ix1 < ix2 && iy1 < iy2) {
                        float inter = (ix2 - ix1) * (iy2 - iy1);
                        float a1 = (sd.x2 - sd.x1) * (sd.y2 - sd.y1);
                        float a2 = (ed.x2 - ed.x1) * (ed.y2 - ed.y1);
                        float uni = a1 + a2 - inter;
                        if (uni > 0 && (inter / uni) >= static_iou_threshold) {
                            static_anchors.push_back(sd);
                        }
                    }
                }
            }
        }
    }

    // What the start frame showed: a learnt vehicle anchor only drops a car that was already parked then.
    std::vector<r_vss::r_early_alerts::r_seen> start_seen;
    {
        auto sf_it = _camera_start_frame_detections.find(camera_id);
        if(sf_it != _camera_start_frame_detections.end())
            for(const auto& d : sf_it->second)
                start_seen.push_back({get_class_name(d.class_id), {d.x1, d.y1, d.x2, d.y2}});
    }

    // A parked car the camera has seen sit still in earlier events, even if this event's first and last frames
    // missed it (night, IR): left out of the record, so a raccoon's event isn't a vehicle's.
    // The event's looks, whole frames: a parked vehicle the start frame missed was in place whenever one saw it.
    static const std::vector<r_vss::r_early_alerts::r_look> no_looks;
    auto looks_it = _camera_chain_looks.find(camera_id);
    const auto& looks = (looks_it != _camera_chain_looks.end()) ? looks_it->second : no_looks;
    const auto is_parked = [this, &start_seen, &camera_id, end_time_ms, &looks](const Detection& detection) {
        return _early.is_parked_vehicle(camera_id, get_class_name(detection.class_id), {detection.x1, detection.y1, detection.x2, detection.y2}, end_time_ms, start_seen,
                                        nullptr, nullptr, &looks);
    };
    // Still between this event's own first and last frames.
    const auto is_still_in_event = [&static_anchors](const Detection& detection) {
        const float static_iou_threshold = 0.85f;
        for(const auto& anchor : static_anchors) {
            if(anchor.class_id != detection.class_id) continue;
            const float ix1 = std::max(anchor.x1, detection.x1);
            const float iy1 = std::max(anchor.y1, detection.y1);
            const float ix2 = std::min(anchor.x2, detection.x2);
            const float iy2 = std::min(anchor.y2, detection.y2);
            if(ix1 >= ix2 || iy1 >= iy2) continue;
            const float inter = (ix2 - ix1) * (iy2 - iy1);
            const float anchor_area = (anchor.x2 - anchor.x1) * (anchor.y2 - anchor.y1);
            const float detection_area = (detection.x2 - detection.x1) *
                                         (detection.y2 - detection.y1);
            const float union_area = anchor_area + detection_area - inter;
            if(union_area > 0.0f && inter / union_area >= static_iou_threshold)
                return true;
        }
        return false;
    };
    const auto is_static_detection = [&is_parked, &is_still_in_event](const Detection& detection) {
        return is_parked(detection) || is_still_in_event(detection);
    };

    // Each vehicle class: how many detections the record keeps and leaves out, and for the first one kept, its box
    // and the nearest anchor, so a parked car that stays in the record (and goes on the bus) says why.
    {
        struct vehicle_tally { int kept {0}, parked {0}, still {0}; bool have_kept {false}; r_vss::r_box first_kept; int64_t first_ts {0}; };
        std::map<std::string, vehicle_tally> vehicles;
        for (const auto& detection : it->second) {
            if (disproven.find(detection.class_id) != disproven.end()) continue;
            const std::string name = get_class_name(detection.class_id);
            if (r_vss::alert_group_of(name) != "vehicle") continue;
            auto& t = vehicles[name];
            if (is_parked(detection)) ++t.parked;
            else if (is_still_in_event(detection)) ++t.still;
            else {
                ++t.kept;
                if (!t.have_kept) {
                    t.have_kept = true;
                    t.first_kept = {detection.x1, detection.y1, detection.x2, detection.y2};
                    t.first_ts = detection.timestamp;
                }
            }
        }
        for (const auto& [name, t] : vehicles) {
            bool in_start = false;
            for (const auto& s : start_seen)
                in_start = in_start || s.class_name == name;
            if (t.have_kept)
                R_LOG_INFO("yolox_motion_plugin: record on %s: %s: %d kept, %d left out as parked, %d as still in the event; first kept %s, %s; %s in the start frame",
                           camera_id.c_str(), name.c_str(), t.kept, t.parked, t.still, r_vss::box_text(t.first_kept).c_str(),
                           _early.nearest_anchor(camera_id, name, t.first_kept, t.first_ts).c_str(), in_start ? "one" : "none");
            else
                R_LOG_INFO("yolox_motion_plugin: record on %s: %s: none kept, %d left out as parked, %d as still in the event",
                           camera_id.c_str(), name.c_str(), t.parked, t.still);
        }
    }

    // Count detections by class for logging (excluding disproven and static classes)
    std::map<int, int> class_counts;
    std::map<int, float> max_confidence;

    for (const auto& detection : it->second) {
        if (disproven.find(detection.class_id) != disproven.end()) continue;
        if (is_static_detection(detection)) continue;
        if (!r_vss::recorded_class(get_class_name(detection.class_id))) continue;
        class_counts[detection.class_id]++;
        if (max_confidence.find(detection.class_id) == max_confidence.end()) {
            max_confidence[detection.class_id] = detection.score;
        } else {
            max_confidence[detection.class_id] = std::max(max_confidence[detection.class_id], detection.score);
        }
    }

    // Log what we detected during the motion sequence with confidence
    for (const auto& pair : class_counts) {
        const char* class_name = get_class_name(pair.first);
        float confidence = max_confidence[pair.first];
        R_LOG_INFO("yolox_motion_plugin: camera: %s detected: %s (%d frames, max confidence: %.1f%%)",
                   (!maybe_friendly_name.is_null())?maybe_friendly_name.value().c_str():"unknown",
                   class_name, pair.second, confidence * 100);
    }

    // One motion that went on past the engine's max event length is several pieces back to back, a chain: when the
    // chain started, and which one of it this is (0 for the first). Each record of this piece has its own place
    // (r_vss::chain_parts): an appearance only joins the chain it carries on.
    auto chain_it = _camera_record_chain.find(camera_id);
    const r_vss::r_event_chain piece_chain = (chain_it != _camera_record_chain.end()) ? chain_it->second : r_vss::r_event_chain{start_time_ms, 0};

    // The event's detections: all but the disproven and the static ones.
    std::vector<const Detection*> valid;
    std::vector<r_vss::r_split_detection> for_split;
    for (const auto& detection : it->second) {
        if (disproven.find(detection.class_id) != disproven.end()) continue;
        if (is_static_detection(detection)) continue;
        // A train, airplane or boat, when those are left out of the record (r_vss::RECORD_UNLIKELY_CLASSES).
        if (!r_vss::recorded_class(get_class_name(detection.class_id))) continue;
        valid.push_back(&detection);
        for_split.push_back({detection.timestamp, get_class_name(detection.class_id)});
    }

    // Only write metadata and emit detections if we have valid detections
    if (valid.empty())
        return;

    // When each stage happened, by the wall clock (frame ts can't say when work ran).
    auto timing_it = _camera_timing.find(camera_id);
    const std::string timing_members = r_vss::event_timing_json_members(
        timing_it != _camera_timing.end() ? timing_it->second : r_vss::r_event_timing(), r_vss::wall_clock_ms());

    // The motion is written as one event for each appearance in it (r_vss::split_event): a person passing and an
    // animal arriving a minute later are two events, each with its own bounds.
    auto& stream_keeper = _host->get_stream_keeper();
    const auto parts = r_vss::split_event(start_time_ms, end_time_ms, for_split);
    bool carried_on = false;
    const auto chains = r_vss::chain_parts(piece_chain, start_time_ms, end_time_ms, parts, &carried_on);
    // If the motion goes on in a next piece, it carries on the last record's chain only if that record ran to the cut.
    _camera_record_chain[camera_id] = chains.back();
    if (carried_on)
        _camera_record_chain_open.insert(camera_id);
    else
        _camera_record_chain_open.erase(camera_id);
    for (size_t p = 0; p < parts.size(); ++p) {
        const auto& part = parts[p];
        const int64_t chain_start_ms = chains[p].start_ms;
        const int chain_index = chains[p].index;
        std::string json_metadata = R"({"analytics": {"motion_start_time": ")" + r_time_utils::tp_to_iso_8601(r_time_utils::epoch_millis_to_tp(part.start_ms), true) +
                                    R"(", "motion_end_time": ")" + r_time_utils::tp_to_iso_8601(r_time_utils::epoch_millis_to_tp(part.end_ms), true) + "\"";
        json_metadata += R"(, "chain_start_time": ")" + r_time_utils::tp_to_iso_8601(r_time_utils::epoch_millis_to_tp(chain_start_ms), true) +
                         R"(", "chain_index": )" + std::to_string(chain_index) +
                         R"(, "detections": [)";

        // The part's detections, and the ones the record keeps: a long busy
        // event is capped (whole frames, see r_vss::cap_event_detections) so the
        // record fits its metadata block. total_detections stays the full count.
        std::vector<r_vss::r_capped_detection> for_cap;
        for (auto i : part.detections) {
            const auto& detection = *valid[i];
            for_cap.push_back({detection.timestamp, get_class_name(detection.class_id), detection.score,
                               (detection.x2 - detection.x1) * (detection.y2 - detection.y1)});
        }
        const auto keep = r_vss::cap_event_detections(for_cap);
        const size_t dropped = (size_t)std::count(keep.begin(), keep.end(), false);

        bool first = true;
        int64_t first_detection_ts = part.start_ms;
        for (size_t k = 0; k < part.detections.size(); ++k) {
            if (!keep[k]) continue;
            const auto& detection = *valid[part.detections[k]];

            if (!first) {
                json_metadata += ", ";
            }
            if (first) first_detection_ts = detection.timestamp;
            first = false;

            auto det_tp = r_time_utils::epoch_millis_to_tp(detection.timestamp);
            std::string det_time_str = r_time_utils::tp_to_iso_8601(det_tp, true);
            const char* class_name = get_class_name(detection.class_id);

            // Format confidence to 3 decimal places
            char conf_buf[32];
            snprintf(conf_buf, sizeof(conf_buf), "%.3f", detection.score);

            char x1_buf[16], y1_buf[16], x2_buf[16], y2_buf[16];
            snprintf(x1_buf, sizeof(x1_buf), "%.4f", detection.x1 / 640.0f);
            snprintf(y1_buf, sizeof(y1_buf), "%.4f", detection.y1 / 640.0f);
            snprintf(x2_buf, sizeof(x2_buf), "%.4f", detection.x2 / 640.0f);
            snprintf(y2_buf, sizeof(y2_buf), "%.4f", detection.y2 / 640.0f);

            json_metadata += R"({"timestamp": ")" + det_time_str +
                            R"(", "class_name": ")" + class_name +
                            R"(", "confidence": )" + conf_buf +
                            R"(, "x1": )" + x1_buf +
                            R"(, "y1": )" + y1_buf +
                            R"(, "x2": )" + x2_buf +
                            R"(, "y2": )" + y2_buf + "}";
        }

        json_metadata += R"(], "total_detections": )" + std::to_string(part.detections.size());
        if (dropped > 0)
            json_metadata += R"(, "detections_dropped": )" + std::to_string(dropped);
        json_metadata += timing_members;
        json_metadata += "}}";

        stream_keeper.write_metadata(camera_id, "yolox_motion_plugin", json_metadata, first_detection_ts);
    }

    for (const auto& detection : it->second) {
        if (disproven.find(detection.class_id) != disproven.end()) continue;
        if (is_static_detection(detection)) continue;
        // Left out of the record, so not on the bus either.
        if (!r_vss::recorded_class(get_class_name(detection.class_id))) continue;
        // Already on the bus, sent early.
        if (_early.sent_early(camera_id, get_class_name(detection.class_id), detection.timestamp)) continue;

        r_vss::r_detection det;
        det.camera_id  = camera_id;
        det.ts         = detection.timestamp;
        det.class_name = get_class_name(detection.class_id);
        det.confidence = detection.score;
        det.x1         = detection.x1;
        det.y1         = detection.y1;
        det.x2         = detection.x2;
        det.y2         = detection.y2;
        _host->emit_detection(det);
    }
}

void yolox_motion_plugin::_note_look(const std::string& camera_id, int64_t ts, const std::vector<Detection>& whole_frame)
{
    if (_track_people) {
        std::vector<r_vss::r_box> people;
        for (const auto& d : whole_frame)
        {
            const char* name = get_class_name(d.class_id);
            const r_vss::r_box box {d.x1, d.y1, d.x2, d.y2};
            // Not one on an anchor (a statue, a poster YOLO takes for someone): it would keep the camera on fast looks.
            if (r_vss::alert_group_of(name) == "person" && d.score >= r_vss::r_early_alerts::MIN_CONFIDENCE &&
                _early.anchored(camera_id, name, box, ts).verdict != r_vss::r_early_alerts::early_anchored)
                people.push_back(box);
        }
        _tracker.update(camera_id, ts, people);
    }
    auto& looks = _camera_chain_looks[camera_id];
    if (looks.size() >= (size_t)r_vss::r_early_alerts::MAX_LOOKS)
        return;
    r_vss::r_early_alerts::r_look look;
    look.ts = ts;
    for (const auto& d : whole_frame) {
        const char* name = get_class_name(d.class_id);
        if (r_vss::alert_group_of(name) == "vehicle")
            look.seen.push_back({name, {d.x1, d.y1, d.x2, d.y2}});
    }
    looks.push_back(std::move(look));
}

void yolox_motion_plugin::_early_alerts_for(const std::string& camera_id, const std::vector<Detection>& detections)
{
    std::vector<r_vss::r_early_alerts::r_seen> same_frame;
    for (const auto& d : detections)
        same_frame.push_back({get_class_name(d.class_id), {d.x1, d.y1, d.x2, d.y2}});
    for (size_t at = 0; at < detections.size(); ++at) {
        const auto& d = detections[at];
        const char* class_name = get_class_name(d.class_id);
        auto decision = _early.consider(camera_id, class_name, d.score, {d.x1, d.y1, d.x2, d.y2}, d.timestamp, &same_frame);
        switch (decision.verdict) {
            case r_vss::r_early_alerts::early_not_alerting:
            case r_vss::r_early_alerts::early_already_sent:
                continue;
            case r_vss::r_early_alerts::early_below_floor:
                R_LOG_INFO("yolox_motion_plugin: early %s on %s at %.0f%%: held, under the %.0f%% floor",
                           class_name, camera_id.c_str(), d.score * 100, r_vss::r_early_alerts::MIN_CONFIDENCE * 100);
                continue;
            case r_vss::r_early_alerts::early_anchored:
                R_LOG_INFO("yolox_motion_plugin: early %s on %s at %.0f%%: held, on a %s static anchor (IoU %.2f)",
                           class_name, camera_id.c_str(), d.score * 100, decision.strong_anchor ? "parked" : "recurring", decision.anchor_iou);
                continue;
            case r_vss::r_early_alerts::early_behind_mover:
                R_LOG_INFO("yolox_motion_plugin: early %s on %s at %.0f%%: held, behind something larger that moves",
                           class_name, camera_id.c_str(), d.score * 100);
                continue;
            case r_vss::r_early_alerts::early_sent:
                break;
        }

        // A vehicle that goes out says why no anchor held it: a parked car that keeps alerting shows here.
        if (r_vss::alert_group_of(class_name) == "vehicle") {
            const r_vss::r_box box = {d.x1, d.y1, d.x2, d.y2};
            R_LOG_INFO("yolox_motion_plugin: early %s on %s at %.0f%%: sent, %s, %s", class_name, camera_id.c_str(), d.score * 100,
                       r_vss::box_text(box).c_str(), _early.nearest_anchor(camera_id, class_name, box, d.timestamp).c_str());
        } else
            R_LOG_INFO("yolox_motion_plugin: early %s on %s at %.0f%%: sent", class_name, camera_id.c_str(), d.score * 100);
        r_vss::r_detection det;
        det.camera_id  = camera_id;
        det.ts         = d.timestamp;
        det.class_name = class_name;
        det.confidence = d.score;
        det.x1         = d.x1;
        det.y1         = d.y1;
        det.x2         = d.x2;
        det.y2         = d.y2;
        _host->emit_detection(det);

        // A person: the others in the frame go out with it, so the alert's frame shows how many people there are
        // (r_early_alerts::frame_people). They are sent early as far as the event's end is concerned already.
        if (r_vss::alert_group_of(class_name) == "person") {
            std::vector<r_vss::r_early_alerts::r_scored> frame;
            for (const auto& o : detections)
                frame.push_back({get_class_name(o.class_id), {o.x1, o.y1, o.x2, o.y2}, o.score});
            for (size_t i : _early.frame_people(camera_id, d.timestamp, frame, at)) {
                const auto& o = detections[i];
                if (o.timestamp != d.timestamp) continue;
                r_vss::r_detection other;
                other.camera_id  = camera_id;
                other.ts         = o.timestamp;
                other.class_name = get_class_name(o.class_id);
                other.confidence = o.score;
                other.x1 = o.x1; other.y1 = o.y1; other.x2 = o.x2; other.y2 = o.y2;
                _host->emit_detection(other);
            }
        }
    }
}

std::string yolox_motion_plugin::_anchors_path() const
{
    if (!_host || _host->get_top_dir().empty())
        return std::string();
    return _host->get_top_dir() + PATH_SLASH + "yolox_static_anchors.json";
}

void yolox_motion_plugin::_save_anchors()
{
    auto path = _anchors_path();
    if (path.empty())
        return;
    try {
        auto j = _early.to_json();
        auto tmp = path + ".tmp";
        r_fs::write_file((const uint8_t*)j.data(), j.size(), tmp);
        r_fs::atomic_rename_file(tmp, path);
    } catch (const std::exception& e) {
        R_LOG_ERROR("yolox_motion_plugin: couldn't save static anchors: %s", e.what());
    }
}

const char* yolox_motion_plugin::get_class_name(int class_id)
{
    // COCO dataset class names (80 classes)
    static const char* class_names[] = {
        "person", "bicycle", "car", "motorbike", "aeroplane", "bus", "train", "truck", "boat", "traffic light",
        "fire hydrant", "stop sign", "parking meter", "bench", "bird", "cat", "dog", "horse", "sheep", "cow",
        "elephant", "bear", "zebra", "giraffe", "backpack", "umbrella", "handbag", "tie", "suitcase", "frisbee",
        "skis", "snowboard", "sports ball", "kite", "baseball bat", "baseball glove", "skateboard", "surfboard",
        "tennis racket", "bottle", "wine glass", "cup", "fork", "knife", "spoon", "bowl", "banana", "apple",
        "sandwich", "orange", "broccoli", "carrot", "hot dog", "pizza", "donut", "cake", "chair", "sofa",
        "pottedplant", "bed", "diningtable", "toilet", "tvmonitor", "laptop", "mouse", "remote", "keyboard",
        "cell phone", "microwave", "oven", "toaster", "sink", "refrigerator", "book", "clock", "vase", "scissors",
        "teddy bear", "hair drier", "toothbrush"
    };
    
    const int num_classes = sizeof(class_names) / sizeof(class_names[0]);
    
    if (class_id >= 0 && class_id < num_classes) {
        return class_names[class_id];
    }
    return "unknown";
}

// Pure C API implementation - no C++ types in function signatures
extern "C"
{

R_API int motion_plugin_abi_version()
{
    return R_MOTION_PLUGIN_ABI_VERSION;
}

R_API r_motion_plugin_handle load_plugin(r_motion_event_plugin_host_handle host)
{
    // Cast opaque handle back to actual type
    r_vss::r_motion_event_plugin_host* host_ptr = reinterpret_cast<r_vss::r_motion_event_plugin_host*>(host);

    // Create plugin instance
    yolox_motion_plugin* plugin = new yolox_motion_plugin(host_ptr);

    // Return as opaque handle
    return reinterpret_cast<r_motion_plugin_handle>(plugin);
}

R_API void stop_plugin(r_motion_plugin_handle plugin)
{
    // Cast opaque handle back to actual type and stop
    yolox_motion_plugin* plugin_ptr = reinterpret_cast<yolox_motion_plugin*>(plugin);
    plugin_ptr->stop();
}

R_API void destroy_plugin(r_motion_plugin_handle plugin)
{
    // Cast opaque handle back to actual type and delete
    yolox_motion_plugin* plugin_ptr = reinterpret_cast<yolox_motion_plugin*>(plugin);
    delete plugin_ptr;
}

R_API void post_motion_event(
    r_motion_plugin_handle plugin,
    int evt,
    const char* camera_id,
    int64_t ts,
    const uint8_t* frame_data,
    size_t frame_data_size,
    uint16_t width,
    uint16_t height,
    int motion_x,
    int motion_y,
    int motion_width,
    int motion_height,
    bool has_motion)
{
    // Cast opaque handle back to actual type
    yolox_motion_plugin* plugin_ptr = reinterpret_cast<yolox_motion_plugin*>(plugin);

    // Convert C types back to C++ types
    std::string camera_id_str(camera_id);
    std::vector<uint8_t> frame_data_vec(frame_data, frame_data + frame_data_size);
    r_vss::motion_region motion_bbox = {motion_x, motion_y, motion_width, motion_height, has_motion};
    r_vss::r_motion_event evt_enum = static_cast<r_vss::r_motion_event>(evt);

    // Call the C++ method
    plugin_ptr->post_motion_event(evt_enum, camera_id_str, ts, frame_data_vec, width, height, motion_bbox);
}

R_API int detect_objects(
    r_motion_plugin_handle plugin,
    const uint8_t* frame_data,
    size_t frame_data_size,
    uint16_t width,
    uint16_t height,
    r_object_detection_cb on_detection,
    void* userdata)
{
    if (!plugin || !frame_data || frame_data_size != (size_t)width * height * 3)
        return -1;
    yolox_motion_plugin* plugin_ptr = reinterpret_cast<yolox_motion_plugin*>(plugin);
    try
    {
        for (const auto& d : plugin_ptr->detect_objects(frame_data, width, height))
            on_detection(userdata, yolox_motion_plugin::class_name(d.class_id), d.score, d.x1, d.y1, d.x2, d.y2);
        return 0;
    }
    catch (const std::exception& e)
    {
        R_LOG_ERROR("yolox_motion_plugin: detect_objects failed: %s", e.what());
        return -1;
    }
}

R_API void post_motion_event_regions(
    r_motion_plugin_handle plugin,
    int evt,
    const char* camera_id,
    int64_t ts,
    const uint8_t* frame_data,
    size_t frame_data_size,
    uint16_t width,
    uint16_t height,
    int motion_x,
    int motion_y,
    int motion_width,
    int motion_height,
    bool has_motion,
    const int* motion_regions_xywh,
    size_t motion_region_count)
{
    yolox_motion_plugin* plugin_ptr = reinterpret_cast<yolox_motion_plugin*>(plugin);

    std::vector<r_vss::motion_region> motion_regions;
    if(motion_regions_xywh)
    {
        motion_regions.reserve(motion_region_count);
        for(size_t i = 0; i < motion_region_count; ++i)
        {
            const size_t offset = i * 4;
            motion_regions.push_back({motion_regions_xywh[offset],
                                      motion_regions_xywh[offset + 1],
                                      motion_regions_xywh[offset + 2],
                                      motion_regions_xywh[offset + 3],
                                      true});
        }
    }

    std::string camera_id_str(camera_id);
    std::vector<uint8_t> frame_data_vec(frame_data, frame_data + frame_data_size);
    r_vss::motion_region motion_bbox = {motion_x, motion_y, motion_width, motion_height, has_motion};
    r_vss::r_motion_event evt_enum = static_cast<r_vss::r_motion_event>(evt);

    plugin_ptr->post_motion_event(evt_enum, camera_id_str, ts, frame_data_vec, width, height,
                                  motion_bbox, motion_regions);
}

}
