#ifndef __r_vss_r_thumb_maker_h
#define __r_vss_r_thumb_maker_h

#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include "r_vss/r_live_key_frame.h"
#include "r_storage/r_thumb_storage_file.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace r_vss
{

// A camera the maker keeps a strip for: its id, and where its recording is.
struct r_thumb_camera
{
    std::string camera_id;
    std::string record_file_path;
};

// What the maker asks of the recorder.
struct r_thumb_maker_deps
{
    // The cameras recording now.
    std::function<std::vector<r_thumb_camera>()> cameras;
    // A camera's newest key frame as its stream delivered it; null while it has none.
    std::function<r_utils::r_nullable<r_live_key_frame>(const std::string& camera_id)> key_frame;
    // That key frame as a small JPEG (one frame decoded, in software); empty when it can't be made.
    std::function<std::vector<uint8_t>(const r_live_key_frame&)> jpeg;
    // How many days of video the camera's recording holds (its file's size over its bitrate); 0 while that isn't known.
    std::function<double(const std::string& camera_id)> retention_days;
    // The disk a path is on: its size and its free space, in bytes.
    std::function<void(const std::string& path, uint64_t& size, uint64_t& free)> disk;
    // Now, in ms. Any clock that only goes forward.
    std::function<int64_t()> now_ms;
};

// Keeps every recording camera's thumbnail strip (r_storage/r_thumb_storage_file.h): one small picture per camera every
// THUMB_INTERVAL_S, from the newest key frame the camera's stream delivered. One thread for all the cameras, apart from
// the streams' own: a picture is one frame's decode, and the streams never wait for it. A camera whose strip can't be
// written (a full disk) is left alone for a while and tried again; it never stops the others.
//
// A camera with no strip yet (a new camera, or a recorder just upgraded) gets one sized to its recording's days
// (r_storage::thumb_blocks_for_days), allocated whole, and only when the disk keeps a margin free after it: the larger
// of MARGIN_MIN_BYTES and MARGIN_SHARE of the disk. With less room the camera has no strip (its thumbnails are read
// from the recording as before), one line says so, and it is looked at again after RECHECK_MS.
class r_thumb_maker final
{
public:
    static constexpr int64_t INTERVAL_MS = r_storage::THUMB_INTERVAL_S * 1000;
    // After a strip couldn't be opened or written, how long its camera is left alone.
    static constexpr int64_t RETRY_AFTER_MS = 10 * 60 * 1000;
    static constexpr int64_t TICK_MS = 2000;
    // The free space left on the disk after a strip is made, at least: 2 GiB, or 5% of the disk if that is more.
    static constexpr uint64_t MARGIN_MIN_BYTES = 2ULL * 1024 * 1024 * 1024;
    static constexpr uint64_t MARGIN_SHARE = 20;   // one part in this many
    // A camera that got no strip for want of room is looked at again after this long.
    static constexpr int64_t RECHECK_MS = 24LL * 60 * 60 * 1000;

    // The room a disk of `disk_size` bytes must have free for a strip of `strip_bytes` to be made on it.
    R_API static uint64_t room_needed(uint64_t strip_bytes, uint64_t disk_size);

    R_API explicit r_thumb_maker(r_thumb_maker_deps deps);
    R_API ~r_thumb_maker() noexcept;

    r_thumb_maker(const r_thumb_maker&) = delete;
    r_thumb_maker& operator=(const r_thumb_maker&) = delete;

    R_API void start();
    R_API void stop();

    // One look at every camera: makes the pictures that are due. Returns how many it wrote. What the thread runs each
    // tick; public for the tests.
    R_API size_t run_once();

private:
    struct camera_state
    {
        std::unique_ptr<r_storage::r_thumb_storage_file> file;
        std::string thumb_path;
        int64_t last_try_ms {-1};     // when a picture was last due and looked at
        int64_t retry_at_ms {0};      // after a failure: not before this
    };

    void _loop();

    r_thumb_maker_deps _deps;
    std::map<std::string, camera_state> _cameras;
    std::thread _thread;
    std::mutex _lock;
    std::condition_variable _cv;
    bool _running {false};
};

}

#endif
