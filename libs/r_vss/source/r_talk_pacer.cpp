#include "r_vss/r_talk_pacer.h"
#include <algorithm>

using namespace r_vss;
using namespace std;

// How far behind its clock the pacer still sends what's due to get back on it.
static const int64_t CATCH_UP_MS = 50;

r_talk_pacer::r_talk_pacer(int ptime_ms, int target_ms, int max_ms) :
    _ptime(max(1, ptime_ms)),
    _target((size_t)max(1, (target_ms + _ptime - 1) / _ptime)),
    _max((size_t)max(1, max_ms / _ptime))
{
    _max = max(_max, _target);
}

size_t r_talk_pacer::push(vector<uint8_t> payload, int64_t now_ms)
{
    if(_q.empty() && !_playing)
        _first_queued = now_ms;
    _q.push_back(std::move(payload));
    size_t dropped = 0;
    if(_q.size() > _max)
    {
        while(_q.size() > _target)
        {
            _q.pop_front();
            ++dropped;
        }
    }
    return dropped;
}

r_utils::r_nullable<r_talk_pacer::out> r_talk_pacer::next(int64_t now_ms)
{
    r_utils::r_nullable<out> result;
    if(_q.empty())
    {
        // Ran dry: the spurt is over once its last payload's time has passed, and the next starts afresh.
        if(_playing && now_ms >= _next_due)
            _playing = false;
        return result;
    }
    bool starting = false;
    if(!_playing)
    {
        if(_q.size() < _target && now_ms - _first_queued < (int64_t)_target * _ptime)
            return result;
        _playing = true;
        _next_due = now_ms;
        starting = true;
    }
    if(now_ms < _next_due)
        return result;
    // A little behind (a wake that came late: Windows' timer ticks about every 15.6 ms, coarser than a 10 ms packet
    // time): what's due goes now, back on schedule. Far behind (the loop stalled): the clock starts again from now,
    // rather than sending a burst to catch up.
    if(now_ms - _next_due > CATCH_UP_MS)
        _next_due = now_ms;
    out o;
    o.payload = std::move(_q.front());
    o.spurt_start = starting;
    _q.pop_front();
    _next_due += _ptime;
    result.set_value(std::move(o));
    return result;
}

int64_t r_talk_pacer::ms_until_due(int64_t now_ms) const
{
    if(_q.empty())
        return _playing ? max<int64_t>(0, _next_due - now_ms) : -1;
    if(!_playing)
    {
        if(_q.size() >= _target)
            return 0;
        return max<int64_t>(0, _first_queued + (int64_t)_target * _ptime - now_ms);
    }
    return max<int64_t>(0, _next_due - now_ms);
}
