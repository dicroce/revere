#include "r_vss/r_person_tracker.h"
#include <algorithm>
#include <cmath>
#include <tuple>

using namespace r_vss;
using namespace std;

namespace
{
float centre_step(const r_box& a, const r_box& b)
{
    const float ax = (a.x1 + a.x2) / 2, ay = (a.y1 + a.y2) / 2;
    const float bx = (b.x1 + b.x2) / 2, by = (b.y1 + b.y2) / 2;
    const float height = max(a.y2 - a.y1, b.y2 - b.y1);
    if (height <= 0)
        return INFINITY;
    return hypot(ax - bx, ay - by) / height;
}
}

void r_person_tracker::event_started(const string& camera_id, bool continues)
{
    lock_guard<mutex> g(_mtx);
    auto& cam = _cameras[camera_id];
    if (continues)
        return;
    cam.tracks.clear();
    cam.seen = 0;
    cam.in_view = 0;
    cam.most = 0;
}

vector<int> r_person_tracker::update(const string& camera_id, int64_t ts, const vector<r_box>& persons)
{
    lock_guard<mutex> g(_mtx);
    auto& cam = _cameras[camera_id];
    cam.tracks.erase(remove_if(cam.tracks.begin(), cam.tracks.end(), [&](const track& t) { return ts - t.last_seen > LOST_AFTER_MS; }),
                     cam.tracks.end());

    vector<int> ids(persons.size(), 0);
    vector<bool> taken(cam.tracks.size(), false);

    // Overlap first, best first; then nearest centre for what's left.
    auto match = [&](auto score_of, auto good, bool higher_better) {
        vector<tuple<float, size_t, size_t>> pairs;   // score, track, person
        for (size_t t = 0; t < cam.tracks.size(); ++t)
            for (size_t p = 0; p < persons.size(); ++p)
                if (!taken[t] && ids[p] == 0)
                {
                    const float s = score_of(cam.tracks[t].box, persons[p]);
                    if (good(s))
                        pairs.emplace_back(s, t, p);
                }
        sort(pairs.begin(), pairs.end(), [&](const auto& a, const auto& b) { return higher_better ? get<0>(a) > get<0>(b) : get<0>(a) < get<0>(b); });
        for (const auto& [s, t, p] : pairs)
            if (!taken[t] && ids[p] == 0)
            {
                taken[t] = true;
                ids[p] = cam.tracks[t].id;
                cam.tracks[t].box = persons[p];
                cam.tracks[t].last_seen = ts;
            }
    };
    match([](const r_box& a, const r_box& b) { return box_iou(a, b); }, [](float s) { return s >= MATCH_IOU; }, true);
    match([](const r_box& a, const r_box& b) { return centre_step(a, b); }, [](float s) { return s <= MAX_STEP; }, false);

    for (size_t p = 0; p < persons.size(); ++p)
        if (ids[p] == 0)
        {
            ids[p] = cam.next_id++;
            cam.tracks.push_back({ids[p], persons[p], ts});
            ++cam.seen;
        }
    cam.in_view = persons.size();
    cam.most = max(cam.most, persons.size());
    return ids;
}

size_t r_person_tracker::in_view(const string& camera_id) const
{
    lock_guard<mutex> g(_mtx);
    auto it = _cameras.find(camera_id);
    return it == _cameras.end() ? 0 : it->second.in_view;
}

bool r_person_tracker::tracking(const string& camera_id, int64_t ts) const
{
    lock_guard<mutex> g(_mtx);
    auto it = _cameras.find(camera_id);
    if (it == _cameras.end())
        return false;
    for (const auto& t : it->second.tracks)
        if (ts - t.last_seen <= LOST_AFTER_MS)
            return true;
    return false;
}

size_t r_person_tracker::people_seen(const string& camera_id) const
{
    lock_guard<mutex> g(_mtx);
    auto it = _cameras.find(camera_id);
    return it == _cameras.end() ? 0 : it->second.seen;
}

size_t r_person_tracker::most_at_once(const string& camera_id) const
{
    lock_guard<mutex> g(_mtx);
    auto it = _cameras.find(camera_id);
    return it == _cameras.end() ? 0 : it->second.most;
}
