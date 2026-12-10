#ifndef __r_vss_r_video_range_h
#define __r_vss_r_video_range_h

#include <chrono>

namespace r_vss
{

// The longest stretch of time one GET /video answer may cover. The answer is built whole in memory, and more than
// once on the way out, so a request for hours of video would take gigabytes for one reply. Callers that want more
// ask in pieces: the cloud plugin, the route's one caller in practice, asks for 30 seconds at most.
constexpr std::chrono::seconds VIDEO_RANGE_MAX {300};

// True when [start, end] is longer than that. A range that ends before it starts is not this check's to refuse.
inline bool video_range_too_long(std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end)
{
    return end > start && (end - start) > VIDEO_RANGE_MAX;
}

}

#endif
