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
// A GOP longer than the cap is still served: the storage query backs up to the key frame before the window (bounded in
// bytes), and a passthrough playback window, which needs a whole GOP, reads on to the next key frame.

#include "r_utils/interfaces/r_socket_base.h"
#include "r_utils/r_exception.h"
#include <atomic>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace r_vss
{

constexpr int64_t FMP4_MAX_WINDOW_MS = 30000;
constexpr int64_t FMP4_LIVE_SLACK_MS = 5000;
// Per request: how much video the walk back to a window's key frame may cover, and a read past the window's end for the
// next one (r_storage_file_reader::query). 128 MB is 64 s of a 16 Mbit/s stream.
constexpr int64_t FMP4_MAX_GOP_BYTES = 128 * 1024 * 1024;
// All /transcode_fmp4 requests together: how much recorded video they may have loaded at once. A request holds several
// copies of what it loads while it builds the reply, so this, not the per-request cap times the concurrency cap, is
// what bounds the process: long GOPs are served a few at a time, and the rest are told to come back (503).
constexpr int64_t FMP4_SHARED_BYTES = 512 * 1024 * 1024;

// The shared budget. A request takes what it loads through a lease, which gives it all back when the request is done.
class r_fmp4_budget
{
public:
    explicit r_fmp4_budget(int64_t max_bytes = FMP4_SHARED_BYTES) : _max(max_bytes) {}

    class lease
    {
    public:
        explicit lease(r_fmp4_budget& budget) : _budget(budget) {}
        lease(const lease&) = delete;
        lease& operator=(const lease&) = delete;
        ~lease() { _budget._used.fetch_sub(_held); }

        bool take(int64_t bytes)
        {
            if(_budget._used.fetch_add(bytes) + bytes > _budget._max)
            {
                _budget._used.fetch_sub(bytes);
                return false;
            }
            _held += bytes;
            return true;
        }
    private:
        r_fmp4_budget& _budget;
        int64_t _held = 0;
    };

    int64_t used() const { return _used.load(); }

private:
    const int64_t _max;
    std::atomic<int64_t> _used{0};
};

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

// What the storage read of one request is asked for.
struct r_fmp4_read
{
    int64_t start_ms;
    int64_t end_ms;
    int64_t max_gop_bytes;
    int64_t extend_to_ms;    // 0: no reading past end_ms
};

// The storage read of one request, as both /transcode_fmp4 modes do it: the window is clamped (start_ms and w say how),
// nothing is read for a client that has gone, and nothing is built for one that went while reading. A passthrough
// playback window cut short may read on to its next key frame, never past what was asked for.
template<typename stopping_t, typename read_t>
std::vector<uint8_t> read_fmp4_window(const r_utils::r_socket_base& conn, const stopping_t& stopping, int64_t start_ms, int64_t end_ms,
                                      int64_t now_ms, bool passthrough, r_fmp4_window& w, const read_t& read)
{
    w = clamp_fmp4_window(start_ms, end_ms, now_ms);
    if(fmp4_should_stop(conn, stopping()))
        R_THROW(("fMP4 request abandoned before the storage read: client gone or server stopping."));
    auto buffer = read(r_fmp4_read{w.start_ms, w.end_ms, FMP4_MAX_GOP_BYTES, (passthrough && w.clamped && !w.live) ? end_ms : 0});
    if(fmp4_should_stop(conn, stopping()))
        R_THROW(("fMP4 request abandoned after the storage read: client gone or server stopping."));
    return buffer;
}

// through_end (emit the final partial GOP) after clamping. A window cut short mid-recording is not at the end of the
// segment, so it stops before its last key frame as usual; but with no second key frame in everything asked for, this
// is the segment's tail, and holding it back would lose it.
inline bool fmp4_through_end(bool requested, const r_fmp4_window& w, size_t video_key_frames)
{
    return requested && (!w.clamped || w.live || video_key_frames < 2);
}

}

#endif
