#ifndef __r_vss_r_talk_stats_h
#define __r_vss_r_talk_stats_h

#include "r_utils/r_macro.h"
#include <cstdint>
#include <string>

namespace r_vss
{

// What one talk's audio did on its way through the recorder to the camera, over a window of time and in all: what
// came in, what was dropped because the talk fell behind, how long audio waited before it was sent, and how long
// sending to the camera took. Logged every few seconds while a talk runs and when it ends, so a talk that lags or
// breaks up shows where. Not thread-safe: the talk keeps it under its own lock.
struct R_API r_talk_stats
{
    struct counts
    {
        uint64_t in {0};            // packets pushed into the talk
        uint64_t dropped {0};       // packets dropped because the queue was full (the talk fell behind)
        uint64_t undecodable {0};   // packets the decoder refused
        uint64_t sent {0};          // payloads sent to the camera
        uint64_t queue_max {0};     // the most packets waiting at once
        uint64_t wait_max_ms {0};   // the longest a packet waited in the queue before it was taken
        uint64_t send_max_ms {0};   // the slowest single send to the camera
        uint64_t send_total_ms {0}; // all the time spent sending to the camera
        uint64_t trimmed {0};       // payloads dropped to keep the send buffer within its limit (the camera end behind)
        uint64_t made {0};          // payloads made from what came in (sent + trimmed + left to send)
        uint64_t left_in_queue {0}; // at the end: packets that came in and were never decoded (in = decoded + dropped + this)
        uint64_t left_to_send {0};  // at the end: payloads made and never sent (made = sent + trimmed + this)
    };

    counts window;  // since the last line
    counts total;   // since the talk opened

    void queued(uint64_t depth);
    void dropped();
    void taken(uint64_t waited_ms);
    void undecodable();
    void sent(uint64_t took_ms);
    void trimmed(uint64_t n);
    void made(uint64_t n);
    // What was still waiting when the talk ended: packets not yet decoded, and payloads not yet sent.
    void left(uint64_t in_queue, uint64_t to_send);

    // "in 250, sent 250, dropped 0, undecodable 0, queue max 3, wait max 41 ms, send max 2 ms, send total 30 ms,
    // trimmed 0, made 250, left in queue 0, left to send 0":
    // the window's (or the total's, when of_total) and the window starts again.
    std::string line(bool of_total = false);
};

}

#endif
