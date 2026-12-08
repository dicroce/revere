#ifndef __r_vss_r_fmp4_window_h
#define __r_vss_r_fmp4_window_h

// The time window one /transcode_fmp4 request may ask for. The web player asks for [where it got to, now]; a stalled
// or hung browser leaves "where it got to" behind, and every poll then loaded and muxed everything since, in memory,
// once per request (a request the client had already given up on kept running). The window is capped:
//
//  - a request that ends at the live edge (within LIVE_SLACK_MS of now) is a live viewer that fell behind: its start
//    moves forward, so it skips what it can't catch up on, as the player's own catch-up does;
//  - any other request (a seek or playback) keeps its start and ends sooner. The reply says where the next window
//    starts (X-Revere-Next-Start), so the player carries on from there.
//
// Long enough to hold a whole GOP of any camera we see (they are 1-10 s; the web player's own windows go up to 60 s).

#include "r_utils/interfaces/r_socket_base.h"
#include <cstdint>
#include <map>
#include <string>

namespace r_vss
{

constexpr int64_t FMP4_MAX_WINDOW_MS = 30000;
constexpr int64_t FMP4_LIVE_SLACK_MS = 5000;
// How far back the key frame a window starts from may be (the storage query's max_key_backup_ms). Past it the window
// is empty: a camera with no key frames made the query read everything back to the start of the recording.
constexpr int64_t FMP4_MAX_KEY_BACKUP_MS = 30000;

struct r_fmp4_window
{
    int64_t start_ms;
    int64_t end_ms;
    bool clamped;    // the request asked for more than FMP4_MAX_WINDOW_MS
    bool live;       // and it ends at the live edge, so the start moved
};

inline r_fmp4_window clamp_fmp4_window(int64_t start_ms, int64_t end_ms, int64_t now_ms, int64_t max_ms = FMP4_MAX_WINDOW_MS)
{
    r_fmp4_window w{start_ms, end_ms, false, false};
    if(end_ms - start_ms <= max_ms)
        return w;
    w.clamped = true;
    if(end_ms >= now_ms - FMP4_LIVE_SLACK_MS)
    {
        w.live = true;
        w.start_ms = end_ms - max_ms;
    }
    else
        w.end_ms = start_ms + max_ms;
    return w;
}

// passthrough=1 (or true) selects the remux-only mode of /transcode_fmp4.
inline bool fmp4_wants_passthrough(const std::map<std::string, std::string>& args)
{
    auto it = args.find("passthrough");
    return it != args.end() && (it->second == "1" || it->second == "true");
}

// Whether to stop building a reply: the client has gone (its request was given up on) or the server is stopping.
// Checked before the storage read, which is the expensive part, not only between frames.
inline bool fmp4_should_stop(const r_utils::r_socket_base& conn, bool server_stopping)
{
    return server_stopping || conn.peer_closed();
}

}

#endif
