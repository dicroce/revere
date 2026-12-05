#ifndef __r_vss_r_event_pictures_h
#define __r_vss_r_event_pictures_h

#include "r_utils/r_macro.h"
#include "r_storage/r_thumb_storage_file.h"
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace r_vss
{

// The picture inside a size x size letterbox (RGB24, black bars around it): where it starts and how big it is. False
// for a frame that is all black, or too small to be one. The bars are found by looking: the frames come with no word
// of the size they were scaled from. A picture whose own first rows are black on one side only is still found whole,
// as the bars are the same on both sides.
R_API bool letterbox_content(const uint8_t* rgb, size_t bytes, uint16_t size, uint16_t& x, uint16_t& y, uint16_t& w, uint16_t& h);

// An RGB24 picture as a WebP (an odd width or height loses its last column or row); empty when it can't be made.
R_API std::vector<uint8_t> rgb_to_webp(const uint8_t* rgb, uint16_t w, uint16_t h);

// Which frame of a camera's motion is offered.
enum r_event_frame
{
    event_frame_start,   // the first of a motion event
    event_frame_update,  // a later one
    event_frame_end,     // its last (it may come with no picture: the event is over all the same)
    event_frame_look     // a frame object detection looked at, of a camera that reports its own motion
};

// What the keeper asks of the recorder.
struct r_event_picture_deps
{
    // Where the camera's recording is, if it is recording now; empty if not (nothing of it is kept then).
    std::function<std::string(const std::string& camera_id)> record_file_path;
    // The days of video the camera's recording holds once it has filled; 0 while that isn't known.
    std::function<double(const std::string& camera_id)> days;
    // The size of the pictures in the camera's recording, which a picture asked for at a time is decoded from; 0 by 0
    // when not known. A kept picture answers a box only when it is as large as that would give, so this is not the
    // size of the frames motion is found in: those may come from the camera's smaller stream while main is recorded.
    std::function<std::pair<uint16_t, uint16_t>(const std::string& camera_id)> source_size;
    // The newest key frame the camera's stream delivered, as a picture THUMB_EVENT_WIDTH wide (one frame decoded, in
    // software): its time and the picture. False when there is none or it can't be made, and when it is no newer
    // than newer_than_ms (the one a picture was last made of: ts_ms says its time, and nothing is decoded). For take().
    std::function<bool(const std::string& camera_id, int64_t newer_than_ms, int64_t& ts_ms, std::vector<uint8_t>& image)> key_frame_picture;
    // An RGB24 picture as a WebP; empty when it can't be made (rgb_to_webp).
    std::function<std::vector<uint8_t>(const uint8_t* rgb, uint16_t w, uint16_t h)> encode;
    // The disk a path is on: its size and its free space, in bytes.
    std::function<void(const std::string& path, uint64_t& size, uint64_t& free)> disk;
    // Now, in ms. Any clock that only goes forward.
    std::function<int64_t()> now_ms;
};

// Keeps each camera's event pictures (r_storage/r_thumb_storage_file.h): a 640 px WebP of the frames its motion and
// object detection decoded anyway, so a picture asked for at one of those times is read and not decoded again.
//
// Which frames:
//  - Of a motion event Revere found itself (it decodes every key frame while one lasts): the first, the last, every
//    frame something was found in, and of the rest no more than one every THIN_MS.
//  - Of a camera that reports its own motion, with Revere's object detection looking at it: every frame it looked at.
//  - Of a camera whose motion and classes are all its own (nothing here looks at its video): the newest key frame is
//    decoded on purpose (take) when its motion starts, when it reports a person, a vehicle or an animal, and when its
//    motion ends. These are the only frames decoded for this.
// What was found in a frame is told later (found): for Revere's own events only when the event is over. So a frame
// waits, as a WebP in memory, until its event has ended and GRACE_MS more; a looked-at frame waits GRACE_MS. No frame
// waits longer than HOLD_MAX_MS, and no camera has more than WAITING_MAX waiting. Until it is written, a picture asked
// for at its time is decoded from the recording as before.
//
// The file is fixed in size and allocated whole. A camera set up in a dialog has it made there with its recording, at
// THUMB_EVENT_PER_DAY pictures a day for the days asked for (at most THUMB_EVENT_MAX_DAYS). A camera with none gets
// one here when its first picture is due, sized the same for its recording's days. While those aren't known (a
// recording says so only once it has filled) it is for the most days the disk has room for, so the first events'
// pictures are kept too. Either way only when the disk keeps the strip maker's margin free after it: with less room
// it keeps none, one line says so, and it is looked at again after RECHECK_MS.
//
// After MEASURE_MS of pictures the file is sized again from what the camera really writes a day, with HEADROOM, between
// THUMB_EVENT_PER_DAY_MIN and THUMB_EVENT_PER_DAY_MAX pictures a day at the budget: only when it is more than
// RESIZE_FACTOR off, when its recording's days are known, and when the disk has the room. The pictures in the old file
// are not carried over: those times are decoded from the recording again, as before there was a file.
//
// One thread makes the pictures and writes them; offer and found only hand over. A camera's file is closed the moment
// the recorder says so (release): what stops a camera's stream may delete or move its files next. A release waits for
// the one step the keeper is at with a camera; making a file is the long one (a second or so for a big one).
class r_event_picture_keeper final
{
public:
    static constexpr int64_t THIN_MS = 2000;
    static constexpr int64_t GRACE_MS = 10 * 1000;
    static constexpr int64_t HOLD_MAX_MS = 7 * 60 * 1000;
    static constexpr size_t WAITING_MAX = 400;
    // Frames handed over and not yet made into pictures; more are dropped.
    static constexpr size_t QUEUE_MAX = 64;
    static constexpr int64_t TICK_MS = 1000;
    // What was found is matched to the frame of exactly its time, or the nearest within this.
    static constexpr int64_t FOUND_NEAR_MS = 1000;
    static constexpr int64_t RETRY_AFTER_MS = 10 * 60 * 1000;
    static constexpr int64_t RECHECK_MS = 24LL * 60 * 60 * 1000;
    static constexpr int64_t MEASURE_MS = 3LL * 24 * 60 * 60 * 1000;
    static constexpr double HEADROOM = 1.25;
    static constexpr double RESIZE_FACTOR = 1.5;

    // Whether a waiting frame is written: the first and last of an event, one something was found in and one that was
    // looked at always; another only THIN_MS after the last one written.
    R_API static bool keeps(bool first, bool last, bool looked_at, bool found, int64_t ts_ms, int64_t last_kept_ms);

    // The blocks a file of `blocks` should have for a camera that writes `bytes_a_day` and keeps `days`, or 0 to leave
    // it as it is.
    R_API static uint32_t right_blocks(uint32_t blocks, double bytes_a_day, double days);

    R_API explicit r_event_picture_keeper(r_event_picture_deps deps);
    R_API ~r_event_picture_keeper() noexcept;

    r_event_picture_keeper(const r_event_picture_keeper&) = delete;
    r_event_picture_keeper& operator=(const r_event_picture_keeper&) = delete;

    R_API void start();
    // Writes what is waiting, and stops.
    R_API void stop();

    // A frame of the camera's motion: a size x size RGB24 letterbox, as motion and object detection have it. Any
    // thread; it copies the picture out of the letterbox and returns.
    R_API void offer(const std::string& camera_id, int64_t ts_ms, const std::vector<uint8_t>& rgb, uint16_t size, r_event_frame frame);

    // A picture of the camera now, made on purpose from its newest key frame (deps.key_frame_picture, on the keeper's
    // thread): the start or the end of a motion event the camera reported, or (event_frame_update, with class_name)
    // its report of what it saw, at ts_ms. The picture's own time is the key frame's: the one a picture asked for at
    // ts_ms would be decoded from. Any thread.
    R_API void take(const std::string& camera_id, int64_t ts_ms, r_event_frame frame, const std::string& class_name = std::string());

    // Something was found in the camera's frame of ts_ms. Any thread.
    R_API void found(const std::string& camera_id, int64_t ts_ms, const std::string& class_name);

    // The camera's file is closed now, before this returns, and what waits for it is dropped. Any thread. Not to be
    // called holding a lock the keeper's deps take.
    R_API void release(const std::string& camera_id);

    // One pass: makes the pictures of the frames handed over, and writes those that are due (all that wait, with
    // `everything`). Returns how many it wrote. What the thread runs each tick; public for the tests.
    R_API size_t run_once(bool everything = false);

    // For the tests.
    R_API bool has_open(const std::string& camera_id);
    R_API size_t waiting(const std::string& camera_id);
    R_API size_t dropped() const;

private:
    struct handed
    {
        std::string camera_id;
        int64_t ts_ms {0};
        r_event_frame frame {event_frame_update};
        std::vector<uint8_t> rgb;   // the picture, out of its letterbox; empty for an end with none
        bool on_purpose {false};    // take(): the picture is the camera's newest key frame, made when this is taken up
        int64_t at_ms {0};          // take(): the moment it is for (ts_ms becomes the key frame's time)
        std::string class_name;     // take(): what the camera reported
        uint16_t w {0};
        uint16_t h {0};
    };
    struct waiting_picture
    {
        r_storage::r_thumbnail picture;
        int64_t arrived_ms {0};
        int64_t due_ms {0};
        bool first {false};
        bool last {false};
        bool looked_at {false};
        bool in_open_event {false};
    };
    struct early_find
    {
        int64_t ts_ms {0};
        std::string class_name;
        int64_t at_ms {0};
    };
    static constexpr size_t EARLY_MAX = 64;
    struct camera_state
    {
        std::unique_ptr<r_storage::r_thumb_storage_file> file;
        std::string path;                 // the event picture file
        std::deque<waiting_picture> waiting;   // oldest first
        bool event_open {false};
        int64_t event_start_ms {0};
        int64_t last_kept_ms {0};
        int64_t last_written_ms {0};
        int64_t last_key_ms {0};          // the key frame a picture was last made of on purpose
        int64_t retry_at_ms {0};
        // What it has written, for sizing the file again.
        int64_t measure_since_ms {-1};
        uint64_t measured_bytes {0};
        // What was found in a frame whose picture hadn't been made yet (a looked-at frame's result can come before
        // its picture is made): given to the picture when it comes.
        std::vector<early_find> early;
    };

    void _loop();
    void _take(camera_state& st, const handed& frame, std::vector<uint8_t> image, int64_t now);
    size_t _write_due(camera_state& st, const std::string& camera_id, int64_t now, bool everything);
    // Opens the camera's file, making it first if it has none and may have one. False when it has none to write to.
    bool _open(camera_state& st, const std::string& camera_id, int64_t now);
    void _resize(camera_state& st, const std::string& camera_id, int64_t now);

    r_event_picture_deps _deps;
    std::mutex _state_lock;   // _cameras and every file: held for one camera's step at a time
    std::map<std::string, camera_state> _cameras;
    std::mutex _lock;         // _in, _running, _dropped
    std::condition_variable _cv;
    std::deque<handed> _in;
    size_t _dropped {0};
    bool _running {false};
    std::thread _thread;
};

}

#endif
