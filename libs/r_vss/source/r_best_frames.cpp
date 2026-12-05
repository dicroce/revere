#include "r_vss/r_best_frames.h"
#include "r_vss/r_camera_stats.h"
#include "r_vss/r_event_split.h"
#include "r_utils/3rdparty/json/json.h"
#include <algorithm>
#include <set>

using namespace r_vss;
using namespace std;

double r_vss::detection_score(const r_detection& d)
{
    // Boxes are in the 640 x 640 letterbox; as shares of it, so the score is the same wherever the box is counted.
    const double w = ((double)d.x2 - (double)d.x1) / 640.0;
    const double h = ((double)d.y2 - (double)d.y1) / 640.0;
    const double area = w * h;
    const double confidence = d.confidence;
    return area > 0.0 ? area * confidence : confidence;
}

double r_vss::frame_score(const vector<r_detection>& finds)
{
    double best = 0.0;
    for(const auto& d : finds)
        best = max(best, detection_score(d));
    return best;
}

double r_vss::frame_confidence(const vector<r_detection>& finds)
{
    double best = 0.0;
    for(const auto& d : finds)
        best = max(best, (double)d.confidence);
    return best;
}

map<string, double> r_vss::frame_kinds(const vector<r_detection>& finds)
{
    map<string, double> kinds;
    for(const auto& d : finds)
    {
        const string g = detection_group(d.class_name);
        if(g != "person" && g != "vehicle" && g != "animal")
            continue;
        auto it = kinds.find(g);
        if(it == kinds.end())
            kinds[g] = d.confidence;
        else
            it->second = max(it->second, (double)d.confidence);
    }
    return kinds;
}

bool r_vss::hero_frame_time(const vector<r_detection>& finds, int64_t& ts_ms)
{
    // As those who read an event's record choose its hero: the first find more confident than every one before it,
    // a find with no confidence counting 0.
    double peak = -1.0;
    for(const auto& d : finds)
    {
        if((double)d.confidence > peak)
        {
            peak = (double)d.confidence;
            ts_ms = d.ts;
        }
    }
    return !finds.empty();
}

vector<int64_t> r_vss::best_frame_times(const vector<r_detection>& finds, size_t max)
{
    struct scored { int64_t ts; double score; size_t at; };
    vector<scored> ranked;
    ranked.reserve(finds.size());
    for(size_t i = 0; i < finds.size(); ++i)
        ranked.push_back({finds[i].ts, detection_score(finds[i]), i});
    stable_sort(ranked.begin(), ranked.end(), [](const scored& a, const scored& b) {
        return a.score != b.score ? a.score > b.score : a.at < b.at;
    });
    vector<int64_t> times;
    set<int64_t> seen;
    // The hero is always one of them, and the first.
    int64_t hero = 0;
    if(max > 0 && hero_frame_time(finds, hero))
    {
        times.push_back(hero);
        seen.insert(hero);
    }
    for(const auto& s : ranked)
    {
        if(times.size() >= max)
            break;
        if(seen.insert(s.ts).second)
            times.push_back(s.ts);
    }
    return times;
}

int r_vss::best_frames_post(bool local_token, const string& body, size_t max, size_t& per_event)
{
    if(!local_token)
        return 403;
    auto j = nlohmann::json::parse(body, nullptr, false);
    if(!j.is_object() || !j.contains("per_event") || !j["per_event"].is_number_unsigned() ||
       j["per_event"].get<uint64_t>() > max)
        return 400;
    per_event = (size_t)j["per_event"].get<uint64_t>();
    return 200;
}

r_best_frame_keeper::r_best_frame_keeper(r_best_frame_deps deps) :
    _deps(std::move(deps))
{
}

void r_best_frame_keeper::set(size_t per_event)
{
    lock_guard<mutex> g(_lock);
    _per_event = per_event;
    if(per_event == 0)
    {
        _held.clear();
        _runs.clear();
    }
}

size_t r_best_frame_keeper::per_event() const
{
    lock_guard<mutex> g(_lock);
    return _per_event;
}

bool r_best_frame_keeper::_would_hold(const vector<held_frame>& frames, double score, double confidence, const map<string, double>& kinds, int run) const
{
    if(frames.size() < _per_event * HELD_FACTOR)
        return true;
    // The surest frame of a kind in its run so far is held: it may be all an event of that kind has.
    for(const auto& k : kinds)
    {
        bool surest = true;
        for(const auto& f : frames)
        {
            if(f.run != run)
                continue;
            auto it = f.kinds.find(k.first);
            if(it != f.kinds.end() && it->second >= k.second)
                surest = false;
        }
        if(surest)
            return true;
    }
    bool most_confident = confidence > 0.0;
    for(const auto& f : frames)
    {
        if(f.score < score)
            return true;
        if(f.confidence >= confidence)
            most_confident = false;
    }
    return most_confident;
}

vector<bool> r_best_frame_keeper::_protected(const vector<held_frame>& frames)
{
    vector<bool> kept(frames.size(), false);
    const size_t hero = _most_confident(frames);
    if(hero < frames.size())
        kept[hero] = true;
    map<pair<int, string>, size_t> surest;
    for(size_t i = 0; i < frames.size(); ++i)
    {
        for(const auto& k : frames[i].kinds)
        {
            const auto key = make_pair(frames[i].run, k.first);
            auto it = surest.find(key);
            if(it == surest.end() || k.second > frames[it->second].kinds.at(k.first))
                surest[key] = i;
        }
    }
    for(const auto& s : surest)
        kept[s.second] = true;
    return kept;
}

size_t r_best_frame_keeper::_most_confident(const vector<held_frame>& frames)
{
    size_t best = frames.size();
    for(size_t i = 0; i < frames.size(); ++i)
        if(frames[i].confidence > 0.0 && (best == frames.size() || frames[i].confidence > frames[best].confidence))
            best = i;
    return best;
}

bool r_best_frame_keeper::looked(const string& camera_id, int64_t ts_ms, double score, const function<vector<uint8_t>()>& picture, double confidence,
                                 const map<string, double>& kinds)
{
    int run = 0;
    {
        lock_guard<mutex> g(_lock);
        if(_per_event == 0 || !picture)
            return false;
        // Its run of sightings: a new one after more than EVENT_JOIN_GAP_MS without one, as split_event cuts events.
        if(!kinds.empty())
        {
            auto& r = _runs[camera_id];
            if(r.any && ts_ms - r.last_ms > EVENT_JOIN_GAP_MS)
                ++r.run;
            if(!r.any || ts_ms > r.last_ms)
                r.last_ms = ts_ms;
            r.any = true;
        }
        run = _runs[camera_id].run;
        auto it = _held.find(camera_id);
        if(it != _held.end())
        {
            // The same frame again: its best score stands, and its picture is not made twice.
            for(auto& f : it->second)
            {
                if(f.ts_ms != ts_ms)
                    continue;
                f.score = max(f.score, score);
                f.confidence = max(f.confidence, confidence);
                for(const auto& k : kinds)
                    f.kinds[k.first] = max(f.kinds.count(k.first) ? f.kinds[k.first] : 0.0, k.second);
                return true;
            }
            if(!_would_hold(it->second, score, confidence, kinds, run))
                return false;
        }
    }

    // The picture is the slow part: made with no lock held.
    vector<uint8_t> jpeg = picture();
    if(jpeg.empty())
        return false;

    lock_guard<mutex> g(_lock);
    if(_per_event == 0)
        return false;
    auto& frames = _held[camera_id];
    if(!_would_hold(frames, score, confidence, kinds, run))
        return false;
    frames.push_back({ts_ms, score, confidence, kinds, std::move(jpeg), run});
    // One too many: the lowest goes, and of two that score the same the later one. Never the most confident frame so
    // far (it may be the event's hero), nor the surest of a kind (it may be all an event of that kind has): when only
    // those are left, all are held.
    if(frames.size() > _per_event * HELD_FACTOR)
    {
        const auto kept = _protected(frames);
        size_t lowest = frames.size();
        for(size_t i = 0; i < frames.size(); ++i)
            if(!kept[i] && (lowest == frames.size() || frames[i].score <= frames[lowest].score))
                lowest = i;
        if(lowest == frames.size())
            return true;
        const bool was_this = lowest == frames.size() - 1;
        frames.erase(frames.begin() + (ptrdiff_t)lowest);
        return !was_this;
    }
    return true;
}

size_t r_best_frame_keeper::ended(const string& camera_id, int64_t start_ms, int64_t end_ms, const vector<r_detection>& record)
{
    return ended(camera_id, {r_best_frame_event{start_ms, end_ms, record}});
}

size_t r_best_frame_keeper::ended(const string& camera_id, const vector<r_best_frame_event>& events)
{
    vector<held_frame> frames;
    size_t per_event = 0;
    {
        lock_guard<mutex> g(_lock);
        per_event = _per_event;
        auto it = _held.find(camera_id);
        if(it != _held.end())
        {
            frames = std::move(it->second);
            _held.erase(it);
        }
        _runs.erase(camera_id);
    }
    if(per_event == 0 || frames.empty() || !_deps.keep)
        return 0;

    size_t kept = 0;
    for(const auto& event : events)
    {
        const int64_t start_ms = event.start_ms, end_ms = event.end_ms;
        const auto& record = event.record;
        if(record.empty())
            continue;
        const auto times = best_frame_times(record, per_event);
        vector<r_best_frame> chosen;
        for(size_t rank = 0; rank < times.size(); ++rank)
        {
            auto held = find_if(frames.begin(), frames.end(), [&](const held_frame& f) { return f.ts_ms == times[rank]; });
            if(held == frames.end())
                continue;
            r_best_frame b;
            b.ts_ms = held->ts_ms;
            b.jpeg = std::move(held->jpeg);
            b.rank = (int)rank;
            b.event_start_ms = start_ms;
            b.event_end_ms = end_ms;
            // What the record says of the frame: its score, and what was found in it.
            for(const auto& d : record)
            {
                if(d.ts != b.ts_ms)
                    continue;
                b.score = max(b.score, detection_score(d));
                if(d.class_name.empty())
                    continue;
                const string listed = "," + b.classes + ",";
                if(listed.find("," + d.class_name + ",") == string::npos)
                    b.classes += (b.classes.empty() ? "" : ",") + d.class_name;
            }
            chosen.push_back(std::move(b));
        }
        sort(chosen.begin(), chosen.end(), [](const r_best_frame& a, const r_best_frame& b) { return a.ts_ms < b.ts_ms; });

        for(const auto& b : chosen)
            if(_deps.keep(camera_id, b))
                ++kept;
    }
    return kept;
}

void r_best_frame_keeper::drop(const string& camera_id)
{
    lock_guard<mutex> g(_lock);
    _held.erase(camera_id);
    _runs.erase(camera_id);
}

size_t r_best_frame_keeper::held(const string& camera_id) const
{
    lock_guard<mutex> g(_lock);
    auto it = _held.find(camera_id);
    return it == _held.end() ? 0 : it->second.size();
}
