
#ifndef __r_vss_r_prune_h
#define __r_vss_r_prune_h

#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include "r_vss/r_ws.h"
#include "r_vss/r_query.h"
#include "r_disco/r_camera.h"
#include <atomic>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <functional>
#include <map>
#include <set>
#include <chrono>

namespace r_vss
{

struct prune_state
{
    r_disco::r_camera camera;
    std::chrono::system_clock::time_point cursor;
};

class r_prune final
{
public:
    // motion_retry: how long a camera whose motion can't be read is left alone.
    R_API r_prune(const std::string& top_dir, r_disco::r_devices& devices, std::chrono::milliseconds motion_retry = std::chrono::minutes(1));
    R_API ~r_prune() noexcept;

    R_API void start();
    R_API void stop();

    // Nothing of this camera is deleted from when hold() returns true until release(): its files are being moved or made anew.
    // It waits for what is being deleted now; false when that took longer than `wait`, or give_up() said so.
    R_API bool hold(const std::string& camera_id, std::chrono::milliseconds wait, const std::function<bool()>& give_up = {});
    R_API void release(const std::string& camera_id);

private:
    void _entry_point();
    void _update_cameras();
    void _rotate_cameras();
    r_utils::r_nullable<known_motion> _known_motion(const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end);
    bool _prune_audio(const std::string& camera_id, std::chrono::system_clock::time_point oldest, std::chrono::system_clock::time_point cutoff);

    std::atomic<bool> _running;
    std::thread _prune_th;
    std::mutex _stop_mutex;
    std::condition_variable _stop_cv;
    // Held while the thread works on a camera, never while it waits.
    std::timed_mutex _work_mutex;
    std::multiset<std::string> _held;   // one operation may hold a camera before the last one has released it
    std::string _top_dir;
    r_disco::r_devices& _devices;

    std::deque<r_disco::r_camera> _cameras;
    std::chrono::system_clock::time_point _last_camera_fetch;

    r_utils::r_nullable<prune_state> _ps;
    std::map<std::string, std::chrono::system_clock::time_point> _prune_hwm;
    std::map<std::string, std::chrono::steady_clock::time_point> _audio_pruned;

    std::chrono::milliseconds _motion_retry;
    // The cameras whose motion couldn't be read, and when it's tried again.
    std::map<std::string, std::chrono::steady_clock::time_point> _motion_unreadable;
};

}

#endif
