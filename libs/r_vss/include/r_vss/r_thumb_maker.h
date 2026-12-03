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
    // The recording's oldest frame (epoch ms), or 0 when it isn't known.
    std::function<int64_t(const std::string& camera_id)> oldest_video_ms;
    // Now, in ms. Any clock that only goes forward.
    std::function<int64_t()> now_ms;
};

// Keeps every recording camera's thumbnail strip (r_storage/r_thumb_storage_file.h): one small picture per camera every
// THUMB_INTERVAL_S, from the newest key frame the camera's stream delivered. One thread for all the cameras, apart from
// the streams' own: a picture is one frame's decode, and the streams never wait for it. A camera whose strip can't be
// written (a full disk) is left alone for a while and tried again; it never stops the others.
//
// Once an hour a camera's strip gives back the blocks that hold only pictures older than its recording.
class r_thumb_maker final
{
public:
    static constexpr int64_t INTERVAL_MS = r_storage::THUMB_INTERVAL_S * 1000;
    static constexpr int64_t FREE_EVERY_MS = 60 * 60 * 1000;
    // After a strip couldn't be opened or written, how long its camera is left alone.
    static constexpr int64_t RETRY_AFTER_MS = 10 * 60 * 1000;
    static constexpr int64_t TICK_MS = 2000;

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
        int64_t last_freed_ms {-1};   // when old blocks were last given back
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
