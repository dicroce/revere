#include "r_vss/r_ts_discipline.h"
#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace r_vss;
using namespace std;

int64_t r_ts_discipline::video_frame(int64_t raw_ts_ms, int64_t now_ms, bool backed_up)
{
    _jumped = false;
    _drift_warning = false;

    if(!_started)
    {
        _started = true;
        _window_start_ms = now_ms;
        _anchored_at.store(now_ms, std::memory_order_relaxed);
    }
    else
    {
        int64_t pts_step = raw_ts_ms - _last_raw_ms;
        int64_t wall_step = now_ms - _last_now_ms;
        if(pts_step < -JUMP_MS || pts_step - wall_step > JUMP_MS)
        {
            // The camera's clock jumped: store this frame at its arrival, but
            // never at or before the frame stored last.
            int64_t at = (std::max)(now_ms, _last_out_ms + 1);
            _correction = (double)(at - raw_ts_ms);
            _window_start_ms = now_ms;
            _window_has_error = false;
            _window_backed_up = false;
            _jumps.fetch_add(1, std::memory_order_relaxed);
            _anchored_at.store(now_ms, std::memory_order_relaxed);
            _anchor_correction = _correction;
            _drift_warned = 0;
            _jumped = true;
        }
    }

    double error = (double)raw_ts_ms + _correction - (double)now_ms;
    if(!_window_has_error || error > _window_max_error)
    {
        _window_max_error = error;
        _window_has_error = true;
    }

    if(backed_up)
        _window_backed_up = true;

    int64_t window = now_ms - _window_start_ms;
    if(window >= WINDOW_MS)
    {
        double step = _window_max_error * (double)window / (double)TAU_MS;
        // A long window is a stall: no frames, so nothing more was learned
        // than in a short one, and it earns no more slew.
        double counted = (double)(std::min)(window, (int64_t)(2 * WINDOW_MS));
        // step > 0 moves the timeline earlier (the camera's clock is fast,
        // certain); step < 0 moves it later (a slow clock, or frames that
        // came late), so it's slower, and not at all while backed up.
        double earlier = counted * (double)MAX_SLEW_PPM / 1000000.0;
        double later = _window_backed_up ? 0.0 : counted * (double)MAX_LATE_SLEW_PPM / 1000000.0;
        step = (std::max)(-later, (std::min)(earlier, step));
        _correction -= step;
        _window_start_ms = now_ms;
        _window_has_error = false;
        _window_backed_up = false;
    }

    int64_t correction = (int64_t)std::llround(_correction);
    _published.store(correction, std::memory_order_relaxed);

    // The drift since the anchor, and a warning at each new multiple of
    // DRIFT_WARN_MS of it.
    int64_t drift = (int64_t)std::llround(_correction - _anchor_correction);
    _drift.store(drift, std::memory_order_relaxed);
    int64_t steps = (drift < 0 ? -drift : drift) / DRIFT_WARN_MS;
    if(steps > _drift_warned)
    {
        _drift_warned = steps;
        _drift_warning = true;
    }

    _last_raw_ms = raw_ts_ms;
    _last_now_ms = now_ms;
    _last_out_ms = raw_ts_ms + correction;

    return correction;
}

void r_sound_place::picture(int64_t ts_ms, int64_t steady_ms)
{
    lock_guard<mutex> g(_lock);
    if(_has_picture)
        _quiet_ms += (std::max)((int64_t)0, (std::min)(steady_ms - _picture_steady_ms, (int64_t)HOP_MS));
    _has_picture = true;
    _picture_ts_ms = ts_ms;
    _picture_steady_ms = steady_ms;
}

int64_t r_sound_place::sound(int64_t ts_ms, int64_t now_ms, int64_t steady_ms)
{
    lock_guard<mutex> g(_lock);
    _placed = false;
    const bool after_quiet = _quiet_ms >= FAR_MS;
    _quiet_ms = 0;
    if(_has_picture)
    {
        // Where the picture has got to by now: its newest frame's time, and what has passed since that arrived.
        const int64_t picture_ms = _picture_ts_ms + (std::max)((int64_t)0, steady_ms - _picture_steady_ms);
        const int64_t latest = (std::max)(now_ms, picture_ms) + BACK_MS;
        int64_t earliest = _picture_ts_ms - (after_quiet ? FAR_MS : STALE_MS);
        int64_t place = picture_ms;
        // Not further back than the storage goes along with, unless our own clock went back: that step is the storage's.
        const int64_t back = _last_ms - BACK_MS;
        if(back <= latest)
        {
            earliest = (std::max)(earliest, back);
            place = (std::max)(place, back);
        }

        const auto fits = [&](int64_t at) { return at <= latest && at >= earliest; };
        const auto off = [&](int64_t at) { return at > picture_ms ? at - picture_ms : picture_ms - at; };
        const int64_t kept = ts_ms + _shift_ms;
        // Its own time is right again, after a clock jump, once the picture's correction has followed: the kept time doesn't
        // fit any more, or the own one is the nearer of two that fit. Nearer has to stay so for AGAIN_MS, though. Sound that
        // waited while nothing came (a stall, a recorder that was held up) arrives late and in one go, the picture has moved
        // on since it was made, and for those packets the own time of a clock that runs fast looks like the right one.
        const bool nearer = fits(ts_ms) && fits(kept) && off(ts_ms) < off(kept);
        if(!nearer)
            _nearer_since_ms = INT64_MIN;
        else if(_nearer_since_ms == INT64_MIN)
            _nearer_since_ms = steady_ms;
        if(fits(ts_ms) && (!fits(kept) || (nearer && steady_ms - _nearer_since_ms >= AGAIN_MS)))
        {
            _shift_ms = 0;
            _nearer_since_ms = INT64_MIN;
        }
        else if(!fits(kept))
        {
            _shift_ms = place - ts_ms;
            _placed = true;
        }
    }

    const int64_t at = ts_ms + _shift_ms;
    _last_ms = at >= _last_ms - BACK_MS ? (std::max)(_last_ms, at) : at;
    return _shift_ms;
}

bool r_sound_watch::picture(int64_t steady_ms)
{
    lock_guard<mutex> g(_lock);
    if(!_started)
    {
        _started = true;
        _last_ms = steady_ms;
    }
    if(_away || steady_ms - _last_ms < AWAY_MS)
        return false;
    _away = true;
    _broke_off = _heard && _last_ms - _steady_since_ms >= STEADY_MS;
    return true;
}

int64_t r_sound_watch::sound(int64_t steady_ms)
{
    lock_guard<mutex> g(_lock);
    const int64_t away_ms = _away ? steady_ms - _last_ms : 0;
    if(!_heard || steady_ms - _last_ms > PAUSE_MS)
        _steady_since_ms = steady_ms;
    _heard = true;
    _started = true;
    _away = false;
    _last_ms = steady_ms;
    return away_ms;
}

string r_vss::drift_message(int64_t drift_ms, int64_t over_ms)
{
    const double secs = (double)(drift_ms < 0 ? -drift_ms : drift_ms) / 1000.0;
    const double hours = (double)(over_ms > 0 ? over_ms : 0) / 3600000.0;
    char buf[256];
    if(hours >= 0.1)
        snprintf(buf, sizeof(buf), "the camera's clock is %.1f s %s of ours after %.1f h (about %.1f s an hour); "
                 "the recording is kept on our clock; check that the camera takes its time from the internet (NTP)",
                 secs, drift_ms < 0 ? "fast" : "slow", hours, secs / hours);
    else
        snprintf(buf, sizeof(buf), "the camera's clock is %.1f s %s of ours; "
                 "the recording is kept on our clock; check that the camera takes its time from the internet (NTP)",
                 secs, drift_ms < 0 ? "fast" : "slow");
    return buf;
}

nlohmann::json r_vss::recording_clock_json(bool receiving_video, int64_t drift_ms, int64_t anchored_at_ms, int jumps)
{
    if(!receiving_video || anchored_at_ms <= 0)
        return nullptr;
    return {{"drift_ms", drift_ms}, {"since_ms", anchored_at_ms}, {"jumps", jumps}};
}
