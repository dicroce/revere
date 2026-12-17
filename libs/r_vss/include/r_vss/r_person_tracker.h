#ifndef __r_vss_r_person_tracker_h
#define __r_vss_r_person_tracker_h

#include "r_vss/r_early_alerts.h"
#include "r_utils/r_macro.h"
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace r_vss
{

// Keeps a person id per camera from one look to the next, and a running count of the people an event has seen.
// The cheapest tracker there is: a look's person boxes are matched to the camera's tracks by overlap first (IoU of
// MATCH_IOU or more, best first), then what is left by nearest centre (within MAX_STEP of the person's height), and
// anything still unmatched is someone new. No appearance, no motion model: it relies on looks about a second apart,
// when a walking person moves well under their own height. A track not matched for LOST_AFTER_MS is gone; someone
// who comes back after that is counted again.
class r_person_tracker final
{
public:
    static constexpr float MATCH_IOU = 0.3f;
    static constexpr float MAX_STEP = 1.0f;        // centre to centre, in person heights
    static constexpr int64_t LOST_AFTER_MS = 3000;

    // An event started on the camera: its tracks and counts start over, unless it carries straight on from the last
    // one (motion_event_continue), when the people in view are the same people.
    R_API void event_started(const std::string& camera_id, bool continues = false);
    // One look at ts: the person boxes in the whole frame. Returns each box's track id, in the same order.
    R_API std::vector<int> update(const std::string& camera_id, int64_t ts, const std::vector<r_box>& persons);
    // People in the camera's last look.
    R_API size_t in_view(const std::string& camera_id) const;
    // Whether the camera has anyone it may still match at ts: a track seen within LOST_AFTER_MS. Looks must keep
    // coming while it does, or someone missed for one look would be someone new by the next.
    R_API bool tracking(const std::string& camera_id, int64_t ts) const;
    // Different people the camera's event has seen (ids handed out since it started).
    R_API size_t people_seen(const std::string& camera_id) const;
    // The most people in any one look this event.
    R_API size_t most_at_once(const std::string& camera_id) const;

private:
    struct track
    {
        int id {0};
        r_box box;
        int64_t last_seen {0};
    };
    struct camera_state
    {
        std::vector<track> tracks;
        int next_id {1};
        size_t seen {0};
        size_t in_view {0};
        size_t most {0};
    };
    mutable std::mutex _mtx;
    std::map<std::string, camera_state> _cameras;
};

}

#endif
