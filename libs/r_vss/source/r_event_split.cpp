#include "r_vss/r_event_split.h"
#include "r_vss/r_tier_outputs.h"
#include <algorithm>
#include <numeric>

using namespace r_vss;
using namespace std;

vector<r_event_part> r_vss::split_event(int64_t start_ms,
                                        int64_t end_ms,
                                        const vector<r_split_detection>& detections,
                                        int64_t join_gap_ms,
                                        int64_t roll_ms)
{
    // The sightings of reported classes, in time order.
    vector<size_t> sightings;
    for(size_t i = 0; i < detections.size(); ++i)
        if(reported_class(detections[i].class_name))
            sightings.push_back(i);
    stable_sort(sightings.begin(), sightings.end(), [&](size_t a, size_t b) { return detections[a].ts < detections[b].ts; });

    if(sightings.empty())
    {
        r_event_part whole;
        whole.start_ms = start_ms;
        whole.end_ms = end_ms;
        whole.detections.resize(detections.size());
        iota(whole.detections.begin(), whole.detections.end(), (size_t)0);
        return {whole};
    }

    // Cut where two sightings are more than join_gap_ms apart.
    vector<r_event_part> parts;
    vector<pair<int64_t, int64_t>> seen; // each part's first and last sighting
    for(auto i : sightings)
    {
        const int64_t ts = detections[i].ts;
        if(parts.empty() || ts - seen.back().second > join_gap_ms)
        {
            parts.emplace_back();
            seen.push_back({ts, ts});
        }
        parts.back().detections.push_back(i);
        seen.back().second = ts;
    }

    // Bounds: a long stretch of motion before the first sighting or after the last is trimmed to roll_ms.
    for(size_t p = 0; p < parts.size(); ++p)
    {
        const int64_t first = seen[p].first, last = seen[p].second;
        const bool first_part = p == 0, last_part = p + 1 == parts.size();
        int64_t s = (first_part && first - start_ms <= join_gap_ms) ? start_ms : first - roll_ms;
        int64_t e = (last_part && end_ms - last <= join_gap_ms) ? end_ms : last + roll_ms;
        s = max(start_ms, min(s, first));
        e = min(end_ms, max(e, last));
        parts[p].start_ms = min(s, e);
        parts[p].end_ms = max(s, e);
    }

    // Other classes: with the part whose bounds hold them, or the nearest.
    vector<bool> placed(detections.size(), false);
    for(auto i : sightings)
        placed[i] = true;
    for(size_t i = 0; i < detections.size(); ++i)
    {
        if(placed[i])
            continue;
        const int64_t ts = detections[i].ts;
        size_t best = 0;
        int64_t best_distance = INT64_MAX;
        for(size_t p = 0; p < parts.size(); ++p)
        {
            const int64_t d = ts < parts[p].start_ms ? parts[p].start_ms - ts : ts > parts[p].end_ms ? ts - parts[p].end_ms : 0;
            if(d < best_distance)
            {
                best = p;
                best_distance = d;
            }
        }
        parts[best].detections.push_back(i);
    }
    for(auto& part : parts)
        sort(part.detections.begin(), part.detections.end());

    return parts;
}

vector<r_event_chain> r_vss::chain_parts(const r_event_chain& piece,
                                         int64_t piece_start_ms,
                                         int64_t piece_end_ms,
                                         const vector<r_event_part>& parts,
                                         bool* carried_on)
{
    vector<r_event_chain> out;
    for(size_t p = 0; p < parts.size(); ++p)
    {
        if(p == 0 && parts[p].start_ms <= piece_start_ms)
            out.push_back(piece);
        else
            out.push_back({parts[p].start_ms, 0});
    }
    if(carried_on)
        *carried_on = !parts.empty() && parts.back().end_ms >= piece_end_ms;
    return out;
}
