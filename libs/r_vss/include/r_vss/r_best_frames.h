#ifndef __r_vss_r_best_frames_h
#define __r_vss_r_best_frames_h

#include "r_utils/r_macro.h"
#include "r_vss/r_motion_event_plugin_host.h"
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace r_vss
{

// What a find counts for when an event's best frames are chosen: its box's share of the frame times its confidence,
// or its confidence alone when it has no box (a class a camera reported itself counts 0).
R_API double detection_score(const r_detection& d);

// A frame's score: its best find's. 0 for a frame with none.
R_API double frame_score(const std::vector<r_detection>& finds);

// A frame's confidence: its most confident find's. 0 for a frame with none.
R_API double frame_confidence(const std::vector<r_detection>& finds);

// The kinds found in a frame (person, vehicle, animal: detection_group), each with its most confident find's
// confidence. Other classes are left out.
R_API std::map<std::string, double> frame_kinds(const std::vector<r_detection>& finds);

// The time of an event's hero frame: its most confident find's (the first of those equally confident; a find with no
// confidence counts 0). False for an event with no finds. Those who read an event's record choose its hero the same way.
R_API bool hero_frame_time(const std::vector<r_detection>& finds, int64_t& ts_ms);

// The times of an event's best frames: its hero's first, then its finds' other distinct times ranked by each time's
// best find (of two that score the same, the one reported first), `max` of them in all.
R_API std::vector<int64_t> best_frame_times(const std::vector<r_detection>& finds, size_t max);

// What POST /best_frames answers: 403 unless the caller holds the local token, 400 unless the body is
// {"per_event": 0 to max}, else 200 with per_event set to the number asked for.
R_API int best_frames_post(bool local_token, const std::string& body, size_t max, size_t& per_event);

// One of an event's best frames, as it is kept.
struct r_best_frame
{
    int64_t ts_ms {0};
    std::vector<uint8_t> jpeg;
    // 0 for the event's best frame, 1 for the next, and so on.
    int rank {0};
    double score {0.0};
    int64_t event_start_ms {0};
    int64_t event_end_ms {0};
    // What was found in the frame, comma separated ("person,car").
    std::string classes;
};

// One event of a camera's motion, for r_best_frame_keeper::ended: its bounds and the finds its record keeps.
struct r_best_frame_event
{
    int64_t start_ms {0};
    int64_t end_ms {0};
    std::vector<r_detection> record;
};

struct r_best_frame_deps
{
    // Keeps a frame of the camera's. False when it couldn't be kept. An event's frames come oldest first.
    std::function<bool(const std::string& camera_id, const r_best_frame& frame)> keep;
};

// Keeps the best frames of each motion event at full size, from the frames object detection decoded while the event
// lasted, so a large picture asked for at one of those times afterwards is read and not decoded again.
//
// Off until it is told how many to keep an event (set): until then it holds nothing and makes no picture.
//
// While a camera's event lasts, each frame something was found in is offered with its score (looked). Its picture is
// made only if the frame is then among the best held, and at most HELD_FACTOR times the number to keep are held, as
// JPEGs in memory. When the event is over (ended) the finds its record keeps decide: an event's record may leave out
// what was found on something that never moves, so the choice is made from the record, by best_frame_times, and only
// then are the chosen frames kept. A frame the record ranks among the best that was not held (it fell out while more
// than HELD_FACTOR times the number scored higher before the record was made) is not kept; a picture asked for at its
// time is decoded from the recording, as before.
class r_best_frame_keeper final
{
public:
    static constexpr size_t HELD_FACTOR = 2;

    R_API explicit r_best_frame_keeper(r_best_frame_deps deps);

    r_best_frame_keeper(const r_best_frame_keeper&) = delete;
    r_best_frame_keeper& operator=(const r_best_frame_keeper&) = delete;

    // How many frames an event keeps; 0 turns it off and drops what is held. Any thread.
    R_API void set(size_t per_event);
    R_API size_t per_event() const;

    // A frame of the camera's event that something was found in, with its score. `picture` makes its JPEG (empty when
    // it can't): called before this returns, with no lock held, and only when the frame is among the best held.
    // Returns whether the frame is held. `confidence` is its most confident find's: the most confident frame held so
    // far is never the one that makes room for another, as it may be the event's hero. `kinds` are its kinds
    // (frame_kinds): for each kind, the frame most confidently of it is never the one that makes room either, within
    // each run of sightings. A motion may be written as several events (r_vss::split_event: sightings more than
    // EVENT_JOIN_GAP_MS apart start a new one), each choosing from its own finds: a cat seen after a person, less
    // surely and in smaller boxes, or a second person after the first had gone, would otherwise find none of its
    // frames held. So a camera holds up to HELD_FACTOR times the number to keep, and over that only frames kept for
    // their kinds (at most one a kind in each run). Frames are looked at in time order. Any thread.
    R_API bool looked(const std::string& camera_id, int64_t ts_ms, double score, const std::function<std::vector<uint8_t>()>& picture,
                      double confidence = 0.0, const std::map<std::string, double>& kinds = {});

    // The camera's event, from start_ms to end_ms, is over, and `record` is the finds its record keeps: the best of
    // the held frames are kept (deps.keep), oldest first, and the rest dropped. Returns how many were kept.
    R_API size_t ended(const std::string& camera_id, int64_t start_ms, int64_t end_ms, const std::vector<r_detection>& record);

    // The same for a motion written as several events (r_vss::split_event): the frames held for the motion are shared
    // out, each event choosing its best from those found in its own record. Returns how many were kept in all.
    R_API size_t ended(const std::string& camera_id, const std::vector<r_best_frame_event>& events);

    // What is held for the camera is dropped (its stream stopped, or its event came to nothing).
    R_API void drop(const std::string& camera_id);

    // For the tests.
    R_API size_t held(const std::string& camera_id) const;

private:
    struct held_frame
    {
        int64_t ts_ms {0};
        double score {0.0};
        double confidence {0.0};
        std::map<std::string, double> kinds;
        std::vector<uint8_t> jpeg;
        int run {0};
    };

    // Where a camera's sightings are: its current run of them (split_event's events), and its last sighting.
    struct runs
    {
        int run {0};
        int64_t last_ms {0};
        bool any {false};
    };

    // Whether a frame of this score would be held among these: there is room, it beats the lowest, it is more
    // confident than every one held, or it is more confidently of a kind than every one held.
    bool _would_hold(const std::vector<held_frame>& frames, double score, double confidence, const std::map<std::string, double>& kinds, int run) const;
    // The most confident of these (the first of equals), or their count when none has a confidence.
    static size_t _most_confident(const std::vector<held_frame>& frames);
    // Which of these never make room: the most confident, and for each kind the one most confidently of it in each run
    // (the first of equals).
    static std::vector<bool> _protected(const std::vector<held_frame>& frames);

    r_best_frame_deps _deps;
    mutable std::mutex _lock;
    size_t _per_event {0};
    std::map<std::string, std::vector<held_frame>> _held;   // each camera's, in the order they came
    std::map<std::string, runs> _runs;
};

}

#endif
