#ifndef __revere_restream_track_h
#define __revere_restream_track_h

#include "r_utils/r_macro.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <vector>

namespace r_vss
{

// A live restream track (one viewer session's audio or video) that hasn't
// asked for data for this long isn't being read: its RTSP client didn't set it
// up, or its branch of the session's pipeline stopped.
constexpr std::chrono::seconds LIVE_RESTREAM_TRACK_IDLE {5};

// Tracks whether a session's track is being pulled by its pipeline, so the
// source thread can stop queueing frames nobody will send (they'd only fill the
// queue and be dropped). Written by the session's streaming thread, read by the
// camera's source thread.
class r_restream_track_gate final
{
public:
    // Around each need-data call.
    R_API void begin_pull(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());
    R_API void end_pull(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now());

    // True while a pull is waiting for data, or one ended within `idle`.
    // False before the first pull.
    R_API bool wanted(std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now(),
                      std::chrono::steady_clock::duration idle = LIVE_RESTREAM_TRACK_IDLE) const;

    // Whether a buffer the track sends at pts_ns (lasting duration_ns, or -1 when unknown) breaks from the last one:
    // the first, or one more than RESTREAM_DISCONT_NS from where the last ended. Only a break is sent as a
    // discontinuity. An audio payloader takes a discontinuity as a gap: it re-stamps from the time and adds the
    // samples too, so a flag on every packet doubles its clock (and sets the marker on every packet).
    // Called by the session's streaming thread only.
    R_API bool breaks(int64_t pts_ns, int64_t duration_ns);

private:
    std::atomic<bool> _waiting {false};
    std::atomic<int64_t> _last_pull_ns {0}; // steady_clock; 0 = never
    int64_t _next_pts_ns {-1};               // where the last buffer ended; -1 before the first
};

// How far a buffer may start from where the last one ended and still follow on from it.
constexpr int64_t RESTREAM_DISCONT_NS = 100000000; // 100 ms

// Which tracks the live address of a camera that announces sound offers: both, or the picture alone while the sound is
// quiet. A new viewer gets no answer until every track it is offered has data, so with a quiet sound among them the
// picture doesn't open either. Whoever is connected already keeps what they were given.
//
// The quiet is counted by the pictures, HOP_MS at most for each: when nothing comes at all (a network that stalls) that
// isn't one, and the sound may simply be a moment behind the picture afterwards.
//
// One per connection to the camera. No clock: the caller passes the steady one. Pictures and sound come on two threads:
// the caller holds one lock around the question, making the address, and made(), so the last one made is the right one.
class r_restream_offer final
{
public:
    enum { QUIET_MS = 5000, HOP_MS = 1000 };
    enum tracks { NOTHING, PICTURE, BOTH };

    // One picture: whether the address has to be made (again) with the picture alone.
    R_API bool picture(int64_t steady_ms);
    // One sound packet: whether it has to be made (again) with both. Never before the first picture.
    R_API bool sound();
    // It was made so.
    R_API void made(tracks what) { _made = what; }

private:
    tracks _made {NOTHING};
    bool _has_picture {false};
    int64_t _picture_ms {0};
    int64_t _quiet_ms {0};      // of pictures since the last sound, or since the first picture
};

// One session's frames dropped since the last report.
struct restream_overflow
{
    std::string camera;      // friendly name, or id
    uint64_t session {0};
    size_t video_dropped {0};
    size_t audio_dropped {0};
};

// "Live restream overflow (frames dropped in the last 30 s): Front door session 3 audio 470; Garage session 5 video 12, audio 15"
// Sessions with nothing dropped are left out; empty when nothing was.
R_API std::string format_restream_overflow(const std::vector<restream_overflow>& sessions, int seconds);

}

#endif
