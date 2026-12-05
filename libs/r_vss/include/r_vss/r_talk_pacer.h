#ifndef __r_vss_r_talk_pacer_h
#define __r_vss_r_talk_pacer_h

#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include <cstdint>
#include <deque>
#include <vector>

namespace r_vss
{

// Sends a talk's payloads to the camera at the pace they play: one every ptime_ms on a steady clock, as a phone call
// does. What came over the network comes in bursts; sent as it came, a burst overran a doorbell's small playout buffer,
// which played late and broke up, and its firmware could crash. A small jitter buffer: a talk spurt starts once
// target_ms of audio is in hand (or target_ms after its first payload came, whichever is sooner), and when more than
// max_ms is waiting the oldest is dropped down to target_ms, so the delay the recorder adds stays bounded. Times are the
// caller's steady milliseconds. Not thread-safe. (Its functions are exported one by one, not the class: its members
// hold the standard library's types, which can't cross a DLL boundary in an exported class's layout.)
class r_talk_pacer final
{
public:
    struct out
    {
        std::vector<uint8_t> payload;
        bool spurt_start {false};   // the first of a talk spurt: the RTP marker, and the timestamp moves on by the gap
    };

    R_API explicit r_talk_pacer(int ptime_ms, int target_ms = 60, int max_ms = 300);

    // One payload in. Returns how many were dropped to keep the buffer within max_ms.
    R_API size_t push(std::vector<uint8_t> payload, int64_t now_ms);

    // The next payload when one is due at now_ms, else null. Call until null.
    R_API r_utils::r_nullable<out> next(int64_t now_ms);

    // How long until next() could have one: 0 when one is due, -1 when nothing is waiting.
    R_API int64_t ms_until_due(int64_t now_ms) const;

    size_t waiting() const { return _q.size(); }
    int ptime_ms() const { return _ptime; }

private:
    int _ptime;
    size_t _target;     // payloads
    size_t _max;        // payloads
    std::deque<std::vector<uint8_t>> _q;
    bool _playing {false};
    int64_t _next_due {0};
    int64_t _first_queued {0};
};

}

#endif
