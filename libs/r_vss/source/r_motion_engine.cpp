
#include "r_vss/r_motion_engine.h"
#include "r_vss/r_pressure.h"
#include "r_vss/r_motion_event.h"
#include "r_motion/utils.h"
#include "r_av/r_codec_state.h"
#include "r_pipeline/r_stream_info.h"
#include "r_pipeline/r_gst_buffer.h"
#include "r_utils/r_logger.h"
#include <opencv2/opencv.hpp>
#include <chrono>
#include <algorithm>
#include <utility>

using namespace r_vss;
using namespace r_utils;
using namespace r_motion;
using namespace std;
using namespace std::chrono;

namespace {
    int64_t steady_ms()
    {
        return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
    }

    // Letterbox parameters for 640x640 target
    struct letterbox_params {
        int scaled_w;
        int scaled_h;
        int pad_x;
        int pad_y;
        float scale;
    };

    letterbox_params calc_letterbox(int input_w, int input_h, int target_size = 640) {
        letterbox_params p;
        p.scale = std::min((float)target_size / input_w, (float)target_size / input_h);
        p.scaled_w = (int)(input_w * p.scale);
        p.scaled_h = (int)(input_h * p.scale);
        p.pad_x = (target_size - p.scaled_w) / 2;
        p.pad_y = (target_size - p.scaled_h) / 2;
        return p;
    }

    // Create letterboxed 640x640 image and return ROI mat for motion detection
    // letterbox_out: receives the full 640x640 letterboxed image
    // Returns: ROI mat pointing to content region (zero-copy)
    cv::Mat create_letterbox(const std::vector<uint8_t>& decoded_data, int scaled_w, int scaled_h,
                             const letterbox_params& lp, cv::Mat& letterbox_out) {
        // Wrap decoded data as cv::Mat (no copy)
        cv::Mat content(scaled_h, scaled_w, CV_8UC3, const_cast<uint8_t*>(decoded_data.data()));

        // Create 640x640 black image
        letterbox_out = cv::Mat::zeros(640, 640, CV_8UC3);

        // Copy content to center region
        cv::Rect roi(lp.pad_x, lp.pad_y, lp.scaled_w, lp.scaled_h);
        content.copyTo(letterbox_out(roi));

        // Return ROI mat (zero-copy reference to content region in letterbox)
        return letterbox_out(roi);
    }
}

r_motion_engine::r_motion_engine(r_motion_work_context_factory factory, r_motion_event_sink& meph) :
    _factory(std::move(factory)),
    _work(),
    _work_contexts(),
    _running(false),
    _thread(),
    _meph(meph)
{
}

r_motion_engine::~r_motion_engine() noexcept
{
    stop();
}

void r_motion_engine::start()
{
    _running = true;
    _thread = thread(&r_motion_engine::_entry_point, this);
}

void r_motion_engine::stop() noexcept
{
    if(_thread.joinable())
    {
        _running = false;
        _work.wake();
        _thread.join();
    }
}

void r_motion_engine::post_frame(r_pipeline::r_gst_buffer buffer, int64_t ts, const string& video_codec_name, const string& video_codec_parameters, const string& id, bool is_key_frame, int64_t ingest_lag_ms)
{
    // Motion detection intentionally operates on key frames only. Do not make
    // every inter frame compete with useful work in the bounded queue.
    if(!is_key_frame)
        return;

    r_motion_work_item item;
    item.frame = buffer;
    item.video_codec_name = video_codec_name;
    item.video_codec_parameters = video_codec_parameters;
    item.id = id;
    item.ts = ts;
    item.is_key_frame = is_key_frame;
    item.seq = _newest.posted(id);
    item.ingest_lag_ms = ingest_lag_ms;
    item.posted_ms = steady_ms();

    _work.post(item);
}

void r_motion_engine::_end_event_before_reset(r_motion_work_context& wc, const char* why)
{
    if(!wc.get_in_event())
        return;
    auto& kfs = wc.keyframe_motion_buffer();
    auto start_ts = wc.get_event_start_ts();
    auto end_ts = kfs.empty() ? start_ts : (std::max)(start_ts, kfs.at(kfs.size() - 1).ts);
    try
    {
        if(wc.first_ts_valid() && start_ts > 0)
        {
            uint8_t motion_flag = 1;
            wc.storage_sink().write_range(system_clock::time_point{milliseconds{start_ts}},
                                          system_clock::time_point{milliseconds{end_ts}}, &motion_flag);
            wc.set_last_written_second(end_ts / 1000);
        }
    }
    catch(const std::exception& e)
    {
        R_LOG_ERROR("motion: couldn't write camera %s's event before its motion state was reset: %s",
                    wc.get_camera_id().c_str(), e.what());
    }
    wc.set_in_event(false);
    wc.set_no_motion_count(0);
    wc.set_event_start_ts(-1);
    if(kfs.empty())
        _meph.post(r_vss::motion_event_end, wc.get_camera_id(), end_ts, std::vector<uint8_t>(), 0, 0, motion_region{});
    else
    {
        const auto& last = kfs.at(kfs.size() - 1);
        _meph.post(r_vss::motion_event_end, wc.get_camera_id(), end_ts, last.decoded_image, last.width, last.height,
                   last.bbox, last.regions);
    }
    R_LOG_INFO("motion: camera %s's event ended at %lld, as its motion state was reset (%s)",
               wc.get_camera_id().c_str(), (long long)end_ts, why);
}

void r_motion_engine::_continue_event(r_motion_work_context& wc, const r_keyframe_motion_entry& kf)
{
    auto start_ts = wc.get_event_start_ts();
    if(wc.first_ts_valid() && start_ts > 0)
    {
        uint8_t motion_flag = 1;
        wc.storage_sink().write_range(system_clock::time_point{milliseconds{start_ts}},
                                      system_clock::time_point{milliseconds{kf.ts}}, &motion_flag);
        wc.set_last_written_second(kf.ts / 1000);
    }
    _meph.post(r_vss::motion_event_end, wc.get_camera_id(), kf.ts, kf.decoded_image, kf.width, kf.height, kf.bbox, kf.regions);
    wc.set_event_start_ts(kf.ts);
    _meph.post(r_vss::motion_event_continue, wc.get_camera_id(), kf.ts, kf.decoded_image, kf.width, kf.height, kf.bbox, kf.regions);
    R_LOG_INFO("motion: camera %s's event reached %lld ms with the motion still going; the next one carries on from %lld",
               wc.get_camera_id().c_str(), (long long)(kf.ts - start_ts), (long long)kf.ts);
}

void r_motion_engine::remove_work_context(const string& camera_id)
{
    // Post a special work item to trigger removal in the worker thread
    // This ensures the work context is removed from the same thread that accesses it
    r_motion_work_item item;
    item.id = camera_id;
    item.ts = -1; // Use -1 as a sentinel value to indicate removal request
    _work.post(item);
}

size_t r_motion_engine::get_and_reset_dropped_count()
{
    size_t count = _work.dropped_count();
    _work.reset_dropped_count();
    return count;
}

size_t r_motion_engine::get_queue_size() const
{
    return _work.size();
}

void r_motion_engine::_entry_point()
{
    while(_running)
    {
        auto maybe_work = _work.poll(chrono::milliseconds(1000));

        if(!maybe_work.is_null())
        {
            auto work = maybe_work.value();

            // Check for removal request (sentinel value ts == -1)
            if(work.ts == -1)
            {
                auto found_wc = _work_contexts.find(work.id);
                if(found_wc != _work_contexts.end())
                {
                    _end_event_before_reset(*found_wc->second, "its motion source was removed");
                    _work_contexts.erase(found_wc);
                }
                ++_processed;
                _newest.forget(work.id);
                _skip_log.erase(work.id);
                continue;
            }

            // Behind: look at this camera's newest key frame instead, so a
            // person at the door is seen as soon as their frame arrives.
            auto started_ms = steady_ms();
            if(_newest.skip(work.id, work.seq, started_ms - work.posted_ms))
            {
                ++_skipped;
                if(auto* pressure = _pressure.load())
                    pressure->note_motion_skip(started_ms);
                auto& sl = _skip_log[work.id];
                ++sl.second;
                if(started_ms - sl.first >= 10000)
                {
                    R_LOG_WARNING("motion[%s]: skipped %zu stale key frames for newer ones (this one waited %lld ms)",
                                  work.id.c_str(), sl.second, (long long)(started_ms - work.posted_ms));
                    sl = {started_ms, 0};
                }
                ++_processed;   // finished, for processed_count()
                continue;
            }

            try
            {
                auto found_wc = _work_contexts.find(work.id);
                // A frame of another stream than the one the decoder was built for (a move between the camera's streams
                // whose frame was already queued, or whose removal request was dropped by a full queue): start over
                // from this frame, as after a removal, instead of decoding it with the other stream's decoder.
                if(found_wc != _work_contexts.end() && !found_wc->second->is_source(work.video_codec_name, work.video_codec_parameters))
                {
                    _end_event_before_reset(*found_wc->second, "a frame of another stream");
                    _work_contexts.erase(found_wc);
                    found_wc = _work_contexts.end();
                }
                if(found_wc == _work_contexts.end())
                    found_wc = _create_work_context(work);

                auto& wc = found_wc->second;

                if(work.is_key_frame)
                {
                    auto mi = work.frame.map(r_pipeline::r_gst_buffer::MT_READ);
                    wc->decoder().attach_buffer(mi.data(), mi.size());

                    bool decode_again = true;
                    while(decode_again)
                    {
                        auto ds = wc->decoder().decode();

                        if(ds == r_av::R_CODEC_STATE_HAS_OUTPUT || ds == r_av::R_CODEC_STATE_AGAIN_HAS_OUTPUT)
                        {
                            uint16_t input_w = wc->decoder().input_width();
                            uint16_t input_h = wc->decoder().input_height();

                            // Calculate letterbox parameters for 640x640 target
                            auto lp = calc_letterbox(input_w, input_h);

                            // Decode to scaled size (maintains aspect ratio)
                            auto decoded = wc->decoder().get(AV_PIX_FMT_RGB24, (uint16_t)lp.scaled_w, (uint16_t)lp.scaled_h, 1);

                            // Create 640x640 letterboxed image and get ROI for motion detection
                            cv::Mat letterbox_img;
                            cv::Mat roi_mat = create_letterbox(*decoded, lp.scaled_w, lp.scaled_h, lp, letterbox_img);

                            // Process motion on ROI only (efficient), with offset correction
                            auto maybe_motion_info = wc->motion_state().process(
                                roi_mat, lp.pad_x, lp.pad_y, false, work.ts);

                            if(!maybe_motion_info.is_null())
                            {
                                auto motion_info = maybe_motion_info.value();
                                bool is_significant = motion_info.significant;

                                // Convert motion region from r_motion to r_vss format
                                // Coordinates are already in 640x640 letterbox space (corrected by motion_state)
                                r_vss::motion_region motion_bbox;
                                motion_bbox.x = motion_info.motion_bbox.x;
                                motion_bbox.y = motion_info.motion_bbox.y;
                                motion_bbox.width = motion_info.motion_bbox.width;
                                motion_bbox.height = motion_info.motion_bbox.height;
                                motion_bbox.has_motion = motion_info.motion_bbox.has_motion;

                                std::vector<r_vss::motion_region> motion_regions;
                                motion_regions.reserve(motion_info.motion_regions.size());
                                for(const auto& region : motion_info.motion_regions)
                                {
                                    motion_regions.push_back({region.x, region.y, region.width, region.height, region.has_motion});
                                }

                                // Copy letterboxed image to vector
                                std::vector<uint8_t> letterbox_data(letterbox_img.data,
                                    letterbox_img.data + letterbox_img.total() * letterbox_img.elemSize());

                                // Push to keyframe motion buffer for event start detection
                                r_keyframe_motion_entry kf_entry;
                                kf_entry.ts = work.ts;
                                kf_entry.has_motion = is_significant;
                                kf_entry.decoded_image = letterbox_data;
                                kf_entry.width = 640;
                                kf_entry.height = 640;
                                kf_entry.bbox = motion_bbox;
                                kf_entry.regions = motion_regions;
                                kf_entry.ingest_lag_ms = work.ingest_lag_ms;
                                kf_entry.posted_ms = work.posted_ms;
                                kf_entry.detected_ms = steady_ms();
                                if(auto* pressure = _pressure.load())
                                    pressure->note_detection_latency(kf_entry.detected_ms - work.posted_ms, kf_entry.detected_ms);
                                wc->keyframe_motion_buffer().push(kf_entry);

                                // Event state machine (keyframe-only mode)
                                if(!wc->get_in_event())
                                {
                                    // N consecutive statistically significant keyframes are enough
                                    // to start an event. Endpoint displacement used to be a hard
                                    // veto, which missed approaching, returning, and growing objects.
                                    size_t n = wc->get_motion_confirm_frames();
                                    bool should_start = wc->keyframe_motion_buffer().last_n_match(
                                        n, [](const r_keyframe_motion_entry& e) { return e.has_motion; });

                                    // Not confirmed yet: object detection may confirm this frame alone.
                                    if(_probe && probe_due(should_start, is_significant, wc->get_last_probe_ts(), work.ts))
                                    {
                                        wc->set_last_probe_ts(work.ts);
                                        if(_probe(wc->get_camera_id(), work.ts, letterbox_data, 640, 640, motion_bbox, motion_regions))
                                        {
                                            should_start = true;
                                            n = 1;
                                        }
                                    }

                                    if(should_start)
                                    {
                                        // Find the first triggering frame
                                        size_t first_motion_idx = wc->keyframe_motion_buffer().size() - n;
                                        const auto& trigger_entry = wc->keyframe_motion_buffer().at(first_motion_idx);

                                        // Start new event
                                        wc->set_in_event(true);
                                        wc->set_event_start_ts(trigger_entry.ts);
                                        wc->set_no_motion_count(0);

                                        // Post event start with the first triggering frame
                                        auto confirmed_ms = steady_ms();
                                        _meph.post(r_vss::motion_event_start, wc->get_camera_id(), trigger_entry.ts,
                                                   trigger_entry.decoded_image, trigger_entry.width, trigger_entry.height, trigger_entry.bbox, trigger_entry.regions);
                                        auto handed_ms = steady_ms();

                                        // Where the time from the person at the door to the event went, for
                                        // the trigger frame: behind live on arrival (camera encode and the
                                        // network's own fixed delay aren't measurable here), in the motion queue
                                        // (with decode and MOG2), waiting for the n key frames that confirm
                                        // it, and in the motion plugins. revere_cloud's push comes after.
                                        R_LOG_INFO("motion event latency[%s]: trigger frame %lld ms behind live when handed to the plugins "
                                                   "(ingest lag %lld, queue+decode+motion %lld, confirming over %zu key frames %lld, plugins %lld)",
                                                   wc->get_camera_id().c_str(),
                                                   (long long)(trigger_entry.ingest_lag_ms + handed_ms - trigger_entry.posted_ms),
                                                   (long long)trigger_entry.ingest_lag_ms,
                                                   (long long)(trigger_entry.detected_ms - trigger_entry.posted_ms),
                                                   n, (long long)(confirmed_ms - trigger_entry.detected_ms),
                                                   (long long)(handed_ms - confirmed_ms));

                                        // Post updates for subsequent frames (including current)
                                        for(size_t i = first_motion_idx + 1; i < wc->keyframe_motion_buffer().size(); ++i)
                                        {
                                            const auto& entry = wc->keyframe_motion_buffer().at(i);
                                            _meph.post(r_vss::motion_event_update, wc->get_camera_id(), entry.ts,
                                                       entry.decoded_image, entry.width, entry.height, entry.bbox, entry.regions);
                                        }
                                    }
                                }
                                else
                                {
                                    // Already in event
                                    if(is_significant)
                                    {
                                        // Reset no-motion counter and send update
                                        wc->set_no_motion_count(0);
                                        if(work.ts - wc->get_event_start_ts() >= wc->get_max_event_ms())
                                            _continue_event(*wc, wc->keyframe_motion_buffer().at(wc->keyframe_motion_buffer().size() - 1));
                                        else
                                            _meph.post(r_vss::motion_event_update, wc->get_camera_id(), work.ts,
                                                       letterbox_data, 640, 640, motion_bbox, motion_regions);
                                    }
                                    else
                                    {
                                        // No motion - count consecutive no-motion frames
                                        wc->set_no_motion_count(wc->get_no_motion_count() + 1);

                                        if(wc->get_no_motion_count() >= DEFAULT_MOTION_END_FRAMES)
                                        {
                                            // End event
                                            wc->set_in_event(false);
                                            wc->set_no_motion_count(0);

                                            // Backfill event duration with motion=1
                                            if(wc->first_ts_valid() && wc->get_event_start_ts() > 0)
                                            {
                                                system_clock::time_point start_tp{milliseconds{wc->get_event_start_ts()}};
                                                system_clock::time_point end_tp{milliseconds{work.ts}};
                                                uint8_t motion_flag = 1;
                                                wc->storage_sink().write_range(start_tp, end_tp, &motion_flag);
                                                wc->set_last_written_second(work.ts / 1000);
                                            }

                                            wc->set_event_start_ts(-1);
                                            _meph.post(r_vss::motion_event_end, wc->get_camera_id(), work.ts,
                                                       letterbox_data, 640, 640, motion_bbox, motion_regions);
                                        }
                                    }
                                }

                                // Write motion flag to storage ring (only when not in event)
                                if(!wc->get_in_event() && wc->first_ts_valid() && ((work.ts - wc->get_first_ts()) > 60000))
                                {
                                    system_clock::time_point tp{milliseconds{work.ts}};
                                    int64_t current_second = work.ts / 1000;
                                    if(current_second != wc->get_last_written_second())
                                    {
                                        uint8_t motion_flag = 0;
                                        wc->storage_sink().write(tp, &motion_flag);
                                        wc->set_last_written_second(current_second);
                                    }
                                }

                                if(!wc->first_ts_valid())
                                    wc->set_first_ts(work.ts);
                            }

                            if(ds == r_av::R_CODEC_STATE_HAS_OUTPUT)
                                decode_again = false;
                        }
                        else
                        {
                            // HUNGRY or error — decoder needs more data or had a problem.
                            // Don't throw; leave the work context intact so the decoder
                            // can be primed by subsequent key frames.
                            decode_again = false;
                        }
                    }
                }
            }
            catch(const std::exception& e)
            {
                R_LOG_ERROR("MOTION DECODE ERROR for camera ID: %s, work.ts = %lld, work.is_key_frame = %s: %s", work.id.c_str(), work.ts, work.is_key_frame?"true":"false", e.what());
                printf("MOTION DECODE ERROR: %s\n", e.what());
                fflush(stdout);
                auto failed = _work_contexts.find(work.id);
                if(failed != _work_contexts.end())
                {
                    try { _end_event_before_reset(*failed->second, "a decode error"); }
                    catch(const std::exception& end_e) { R_LOG_EXCEPTION_AT(end_e, __FILE__, __LINE__); }
                    _work_contexts.erase(failed);
                }
            }
            ++_processed;
        }
    }

    // Stopping, with motion still going on some cameras: their events end here. An event's seconds reach the motion ring
    // only when it ends, so one left open was never recorded. Each on its own: one that fails doesn't lose the others.
    for(auto& wc : _work_contexts)
    {
        try { _end_event_before_reset(*wc.second, "the recorder is stopping"); }
        catch(const std::exception& e) { R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__); }
    }
}

map<string, shared_ptr<r_motion_work_context>>::iterator r_motion_engine::_create_work_context(const r_motion_work_item& item)
{
    auto wc = _factory(item);
    wc->set_source(item.video_codec_name, item.video_codec_parameters);
    return _work_contexts.insert(make_pair(item.id, wc)).first;
}
