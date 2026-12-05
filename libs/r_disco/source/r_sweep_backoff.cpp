#include "r_disco/r_sweep_backoff.h"
#include <algorithm>

using namespace r_disco;
using namespace std;

bool r_sweep_backoff::due(const vector<string>& missing, int64_t now_ms)
{
    for(auto it = _cameras.begin(); it != _cameras.end();)
        it = (now_ms - it->second.missed_ms > FORGET_MS) ? _cameras.erase(it) : next(it);

    bool sweep = false;
    for(const auto& id : missing)
    {
        auto& s = _cameras[id];
        s.missed_ms = now_ms;
        if(now_ms >= s.next_ms)
            sweep = true;
    }

    // One sweep looks for all of them, so it counts for each.
    if(sweep)
    {
        for(const auto& id : missing)
        {
            auto& s = _cameras[id];
            s.delay_ms = (s.delay_ms == 0) ? (int64_t)FIRST_DELAY_MS : min<int64_t>(s.delay_ms * 2, MAX_DELAY_MS);
            s.next_ms = now_ms + s.delay_ms;
        }
    }
    return sweep;
}
