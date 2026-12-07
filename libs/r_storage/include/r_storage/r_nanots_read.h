#ifndef __r_storage_r_nanots_read_h
#define __r_storage_r_nanots_read_h

#include "nanots.h"
#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace r_storage
{

// A stream's frames from start_ts to end_ts, a segment at a time, oldest segment first.
//
// nanots_reader::read takes the blocks of a span in the order of their place in their own segment (each segment counts
// its blocks from 0), and stops at the first frame past the span's end. A file written by more than one opening (a
// recorder that restarted, a camera's stream started again) has a segment for each, so a span that reaches into a
// newer segment read the newer one's first blocks first, came to a frame past the end, and stopped: the older
// segment's frames in the span were never read. Read one segment's part of the span at a time, they all are.
//
// Segments that overlap in time (a camera's clock set back) are still read wrongly: the blocks of one are among the
// other's, and nanots can stop at a frame past the end in the other's block. Only nanots' own read can put that right
// (taking blocks in time order, not by their place in their segment).
inline void read_in_time_order(nanots_reader& reader,
                               const std::string& stream_tag,
                               int64_t start_ts,
                               int64_t end_ts,
                               const std::function<void(const uint8_t*, size_t, uint32_t, int64_t, int64_t, int64_t, const std::string&)>& callback)
{
    auto segments = reader.query_contiguous_segments(stream_tag, start_ts, NANOTS_SEC_KEY_UNSET, end_ts, INT64_MAX);
    std::stable_sort(segments.begin(), segments.end(), [](const contiguous_segment& a, const contiguous_segment& b) {
        return a.start_timestamp < b.start_timestamp;
    });
    for(const auto& seg : segments)
    {
        const int64_t from = (std::max)(start_ts, seg.start_timestamp);
        // A segment still being written has no end yet (0).
        const int64_t to = seg.end_timestamp == 0 ? end_ts : (std::min)(end_ts, seg.end_timestamp);
        if(to < from)
            continue;
        reader.read(stream_tag, from, NANOTS_SEC_KEY_UNSET, to, INT64_MAX,
            [&](const uint8_t* data, size_t size, uint32_t flags, int64_t ts, int64_t sk, int64_t seq, const std::string& md) {
                if(ts >= from && ts <= to)
                    callback(data, size, flags, ts, sk, seq, md);
            });
    }
}

}

#endif
