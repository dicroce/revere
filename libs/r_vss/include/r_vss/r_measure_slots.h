#ifndef __r_vss_r_measure_slots_h
#define __r_vss_r_measure_slots_h

#include <mutex>
#include <set>
#include <string>

namespace r_vss
{

// Which cameras are being measured right now. Several workers measure at once, but a camera is only ever measured by
// one of them: a second job for the same camera has to wait for the first to finish.
class r_measure_slots
{
public:
    // True when the camera was free and is now taken by the caller; false when another worker has it.
    bool claim(const std::string& camera_id)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        return _taken.insert(camera_id).second;
    }

    void release(const std::string& camera_id)
    {
        std::lock_guard<std::mutex> lock(_mutex);
        _taken.erase(camera_id);
    }

private:
    std::mutex _mutex;
    std::set<std::string> _taken;
};

}

#endif
