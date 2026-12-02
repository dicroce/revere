#include "r_vss/r_restart_backoff.h"

using namespace r_vss;
using namespace std;
using namespace std::chrono;

void r_restart_backoff::ended(bool received_video, bool answered, milliseconds streamed_for, clock::time_point now, const string& config)
{
    // New settings: what failed before says nothing about these.
    if(config != _config)
    {
        _unanswered = 0;
        _stuck = 0;
        _short_sessions = 0;
    }
    _config = config;

    if(received_video)
    {
        _unanswered = 0;
        _stuck = 0;
        if(streamed_for >= LONG_SESSION)
            _short_sessions = 0;
        else
            ++_short_sessions;
        // At once, then 2 s, 4 s, 8 s, ... up to SHORT_SESSION_MAX_WAIT.
        _wait = (_short_sessions <= 1) ? seconds(0) : (std::min)(SHORT_SESSION_MAX_WAIT, seconds(1LL << (std::min)(_short_sessions - 1, 6)));
        _next_start = now + _wait;
        return;
    }

    // Each kind of failure counts on its own: a camera that was unreachable and then answers without video
    // starts its "answered" ladder from the top, not from where the unreachable stretch left off.
    if(!answered)
    {
        if(++_unanswered == 1)
            _first_unanswered = now;
        if(now - _first_unanswered < UNANSWERED_QUICK_WINDOW)
            _wait = _unanswered == 1 ? seconds(1) : _unanswered == 2 ? seconds(2) : _unanswered == 3 ? seconds(4) : seconds(5);
        else
            _wait = seconds(120);
    }
    else
    {
        ++_stuck;
        _wait = _stuck == 1 ? seconds(5) : _stuck == 2 ? seconds(20) : _stuck == 3 ? seconds(60) : seconds(120);
    }
    _next_start = now + _wait;
}
