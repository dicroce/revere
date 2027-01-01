
#include "test_r_ts_discipline.h"
#include "r_vss/r_ts_discipline.h"
#include "r_vss/r_lag_watchdog.h"
#include "r_storage/r_storage_file.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

using namespace r_vss;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_ts_discipline);

typedef r_ts_discipline D;

static const int64_t SEC = 1000;
static const int64_t MIN = 60 * SEC;
static const int64_t HOUR = 60 * MIN;

namespace
{

// A simulated camera stream. Real time advances one frame interval per frame;
// the camera's clock advances the same times `clock_rate` (1.0004 = 400 ppm
// fast). A frame arrives when it was captured plus `delay_ms` (a backlog) plus
// up to `jitter_ms` of network jitter that doesn't accumulate. As the recorder
// does, the first frame's time is the wall clock when it arrived, and a lag
// watchdog says when frames are backed up (`watch_lag` false leaves it out).
struct stream
{
    D d;
    r_lag_watchdog lag;
    bool watch_lag {true};
    double wall {1795000000000.0};   // capture time of the next frame
    double cam {0};                  // camera clock (pts), ms
    double interval {1000.0 / 30};
    double clock_rate {1.0};
    double delay_ms {0};
    int64_t jitter_ms {0};
    uint32_t rng {12345};

    bool anchored {false};
    int64_t stream_start {0};
    int64_t last_arrival {0};
    int64_t last_stored {0};
    int64_t last_raw {0};
    bool have_last {false};
    bool went_back {false};          // a frame was stored at or before the one before it
    int64_t worst_spacing_error {0}; // most a frame's spacing differed from the camera's, ms
    int64_t worst_error {0};         // furthest a frame was stored from when it arrived
    int64_t last_capture_error {0};  // last frame's stored time - when it was captured
    int64_t worst_capture_error {0}; // furthest a frame was stored from when it was captured
    double capture_error_sum {0};
    int64_t frames {0};
    int64_t first_arrival {0};
    std::vector<int64_t> drift_warnings;   // the drift at each frame that warned

    // Sends one frame; returns how far from its arrival it was stored (+ = ahead of the wall clock).
    int64_t frame(bool track = true)
    {
        int64_t jitter = 0;
        if(jitter_ms > 0)
        {
            rng = rng * 1664525u + 1013904223u;
            jitter = (int64_t)((rng >> 8) % (uint32_t)(jitter_ms + 1));
        }
        int64_t arrival = (int64_t)(wall + delay_ms) + jitter;
        if(arrival < last_arrival)
            arrival = last_arrival;   // TCP delivers in order
        last_arrival = arrival;

        int64_t pts = (int64_t)cam;
        if(!anchored)
        {
            stream_start = arrival - pts;
            anchored = true;
        }
        int64_t raw = stream_start + pts;
        bool backed_up = false;
        if(watch_lag)
        {
            lag.frame(pts, arrival);
            backed_up = lag.lag_ms() > r_lag_watchdog::LAG_MS;
        }
        int64_t stored = raw + d.video_frame(raw, arrival, backed_up);
        if(first_arrival == 0)
            first_arrival = arrival;
        if(d.drift_warning())
            drift_warnings.push_back(d.drift_ms());

        if(have_last && !d.jumped())
        {
            if(stored <= last_stored)
                went_back = true;
            int64_t spacing_error = llabs((stored - last_stored) - (raw - last_raw));
            if(spacing_error > worst_spacing_error)
                worst_spacing_error = spacing_error;
        }
        have_last = true;
        last_stored = stored;
        last_raw = raw;

        int64_t error = stored - arrival;
        if(track && llabs(error) > worst_error)
            worst_error = llabs(error);
        last_capture_error = stored - (int64_t)wall;
        if(track)
        {
            worst_capture_error = (std::max)(worst_capture_error, (int64_t)llabs(last_capture_error));
            capture_error_sum += (double)last_capture_error;
            ++frames;
        }

        wall += interval;
        cam += interval * clock_rate;
        return error;
    }

    int64_t run(int64_t ms, bool track = true)
    {
        int64_t error = 0;
        for(double end = wall + (double)ms; wall < end;)
            error = frame(track);
        return error;
    }
};

}

// The camera this was written for: its clock gains 1.2 s an hour, and the
// recording was 90 s ahead after three days. Corrected, it never leaves the
// wall clock.
void test_r_ts_discipline::test_fast_camera_clock()
{
    stream s;
    s.clock_rate = 1.0 + 400e-6;
    int64_t error = s.run(72 * HOUR);
    RTF_ASSERT(llabs(error) < 50);
    RTF_ASSERT(s.worst_error < 50);
    RTF_ASSERT(!s.went_back);
    RTF_ASSERT(s.d.jumps() == 0);

    // What it took out: three days at 400 ppm.
    RTF_ASSERT(s.d.correction_ms() < -100 * SEC);
}

void test_r_ts_discipline::test_slow_camera_clock()
{
    stream s;
    s.clock_rate = 1.0 - 400e-6;
    int64_t error = s.run(72 * HOUR);
    RTF_ASSERT(llabs(error) < 50);
    RTF_ASSERT(s.worst_error < 50);
    RTF_ASSERT(!s.went_back);

    // A bad one: 0.08% slow, 2.9 s an hour, still inside what the timeline
    // may be moved later by (0.1%).
    stream t;
    t.clock_rate = 1.0 - 800e-6;
    t.run(24 * HOUR);
    RTF_ASSERT(t.worst_error < 150);
    RTF_ASSERT(t.worst_capture_error < 150);
}

// Jitter delays frames and never brings one early. The correction follows the
// least delayed frames, so it settles inside the jitter and stays there.
void test_r_ts_discipline::test_jitter()
{
    stream s;
    s.jitter_ms = 80;
    s.run(10 * MIN, false);
    int64_t settled = s.d.correction_ms();
    RTF_ASSERT(llabs(settled) <= 85);

    int64_t lo = settled, hi = settled;
    for(int i = 0; i < 30 * 60 * 60; ++i)
    {
        s.frame();
        lo = (std::min)(lo, s.d.correction_ms());
        hi = (std::max)(hi, s.d.correction_ms());
    }
    RTF_ASSERT(hi - lo <= 10);
    RTF_ASSERT(!s.went_back);

    // Stored at capture time, give or take: the least delayed frames are the
    // ones that tell when frames were captured.
    RTF_ASSERT(llabs((int64_t)(s.capture_error_sum / (double)s.frames)) < 10);
}

// Frame spacing stays the camera's: the correction moves at most 0.5%, so
// across one 2 s window a frame's spacing changes by 10 ms at most.
void test_r_ts_discipline::test_frame_spacing()
{
    stream s;
    s.clock_rate = 1.0 + 2000e-6;
    s.jitter_ms = 40;
    s.run(2 * HOUR);
    RTF_ASSERT(s.worst_spacing_error <= 11);
    RTF_ASSERT(!s.went_back);
}

namespace
{

// Nothing for 8 s, then the backlog arrives at once. Returns how far the
// correction moved, and leaves the stream live again.
int64_t stall_then_backlog(stream& s)
{
    s.run(5 * MIN);
    int64_t before = s.d.correction_ms();

    // Captured over the next 8 s, all delivered when the link comes back.
    double stall_end = s.wall + 8.0 * SEC;
    int64_t most_moved = 0;
    while(s.wall < stall_end)
    {
        s.delay_ms = stall_end - s.wall;
        s.frame(false);
        most_moved = (std::max)(most_moved, (int64_t)llabs(s.d.correction_ms() - before));
    }
    s.delay_ms = 0;
    for(int i = 0; i < 30 * 30; ++i)
    {
        s.frame(false);
        most_moved = (std::max)(most_moved, (int64_t)llabs(s.d.correction_ms() - before));
    }
    return most_moved;
}

}

// A Wi-Fi stall. The frames are late, not the camera's clock wrong, so the
// timeline barely moves and is back once the stream is live again. With the
// lag watchdog saying they're backed up, it doesn't move at all; without it,
// the 8 s window counts as two, at 0.1%.
void test_r_ts_discipline::test_stall_then_backlog()
{
    stream s;
    int64_t moved = stall_then_backlog(s);
    RTF_ASSERT(moved <= 1);
    RTF_ASSERT(s.d.jumps() == 0);
    RTF_ASSERT(!s.went_back);
    int64_t error = s.run(3 * MIN, false);
    RTF_ASSERT(llabs(error) <= 10);

    stream t;
    t.watch_lag = false;
    moved = stall_then_backlog(t);
    RTF_ASSERT(moved <= 10);
    RTF_ASSERT(t.d.jumps() == 0);
    RTF_ASSERT(!t.went_back);
    error = t.run(3 * MIN, false);
    RTF_ASSERT(llabs(error) <= 10);
}

// On connect a camera sends what it has buffered at once: a second of frames
// in a few ms. The first of them is stored at its arrival, so the live frames
// after them start a second ahead of the wall clock; that is steered out.
void test_r_ts_discipline::test_connect_burst()
{
    stream s;
    s.delay_ms = 1000;
    for(int i = 0; i < 30; ++i)
    {
        s.frame(false);
        s.delay_ms -= s.interval;   // each buffered frame is 33 ms newer and arrives with the others
    }
    s.delay_ms = 0;
    int64_t at_first = s.frame(false);
    RTF_ASSERT(at_first > 900);

    int64_t error = s.run(5 * MIN, false);
    RTF_ASSERT(llabs(error) < 50);
    RTF_ASSERT(!s.went_back);
    RTF_ASSERT(s.d.jumps() == 0);
}

// The camera's clock is set back three hours mid-stream (seen in the field as
// a silent pts jump with no reconnect). The frame is stored at its arrival and
// the timeline carries on from there.
void test_r_ts_discipline::test_clock_jumps_back()
{
    stream s;
    s.run(5 * MIN);
    s.cam -= 3.0 * HOUR;
    int64_t error = s.frame();
    RTF_ASSERT(s.d.jumped());
    RTF_ASSERT(s.d.jumps() == 1);
    RTF_ASSERT(llabs(error) <= 1);
    RTF_ASSERT(s.d.correction_ms() > 3 * HOUR - SEC);

    s.frame();
    RTF_ASSERT(!s.d.jumped());
    error = s.run(10 * MIN);
    RTF_ASSERT(llabs(error) < 50);
    RTF_ASSERT(s.worst_error < 50);
    RTF_ASSERT(!s.went_back);
    RTF_ASSERT(s.d.jumps() == 1);
}

// Set forward an hour: without the re-anchor the recording would sit an hour
// in the future, where no query looks.
void test_r_ts_discipline::test_clock_jumps_forward()
{
    stream s;
    s.run(5 * MIN);
    int64_t stored_before = s.last_stored;
    s.cam += 1.0 * HOUR;
    int64_t error = s.frame();
    RTF_ASSERT(s.d.jumped());
    RTF_ASSERT(llabs(error) <= 1);
    RTF_ASSERT(s.last_stored > stored_before);

    error = s.run(10 * MIN);
    RTF_ASSERT(llabs(error) < 50);
    RTF_ASSERT(s.worst_error < 50);
    RTF_ASSERT(!s.went_back);
    RTF_ASSERT(s.d.jumps() == 1);
}

// Audio is stored with the correction the last video frame got.
void test_r_ts_discipline::test_audio_correction()
{
    D d;
    RTF_ASSERT(d.correction_ms() == 0);

    stream s;
    s.clock_rate = 1.0 + 2000e-6;
    for(int i = 0; i < 30 * 60 * 10; ++i)
    {
        s.frame();
        RTF_ASSERT(s.last_stored - s.last_raw == s.d.correction_ms());
    }
    RTF_ASSERT(s.d.correction_ms() < -500);
}

namespace
{

// Frames that reach us `late_ms` behind live: ramped in over `ramp_ms`, held
// for `hold_ms`, then drained over `drain_ms`. Returns the furthest any frame
// was stored from when it was captured.
int64_t late_frames(stream& s, double late_ms, int64_t ramp_ms, int64_t hold_ms, int64_t drain_ms)
{
    int64_t worst = 0;
    double start = s.wall;
    double held = start + (double)ramp_ms;
    double draining = held + (double)hold_ms;
    double end = draining + (double)drain_ms;
    while(s.wall < end)
    {
        if(s.wall < held)
            s.delay_ms = late_ms * (s.wall - start) / (double)ramp_ms;
        else if(s.wall < draining)
            s.delay_ms = late_ms;
        else
            s.delay_ms = late_ms * (end - s.wall) / (double)drain_ms;
        s.frame(false);
        worst = (std::max)(worst, (int64_t)llabs(s.last_capture_error));
    }
    s.delay_ms = 0;
    return worst;
}

}

// Frames 5 s late for a minute, with nothing saying they're backed up. The
// camera's clock is fine, so the timeline should stay at capture time; it
// may move later by 60 ms a minute at most, and comes back after.
void test_r_ts_discipline::test_late_frames_capped()
{
    stream s;
    s.watch_lag = false;
    s.run(5 * MIN);
    int64_t worst = late_frames(s, 5.0 * SEC, 2 * SEC, 1 * MIN, 5 * SEC);
    // 68 s of late frames at 60 ms a minute, and a frame of rounding.
    RTF_ASSERT(worst <= 70);
    RTF_ASSERT(worst > 20);
    RTF_ASSERT(s.d.jumps() == 0);
    RTF_ASSERT(!s.went_back);

    s.run(2 * MIN);
    RTF_ASSERT(llabs(s.last_capture_error) <= 10);
    RTF_ASSERT(!s.went_back);

    // Twenty minutes 20 s behind: 1.2 s at most, out again within minutes.
    stream t;
    t.watch_lag = false;
    t.run(5 * MIN);
    worst = late_frames(t, 20.0 * SEC, 1 * MIN, 20 * MIN, 30 * SEC);
    RTF_ASSERT(worst <= 1300);
    t.run(10 * MIN);
    RTF_ASSERT(llabs(t.last_capture_error) <= 10);
    RTF_ASSERT(!t.went_back);
}

// The same, with the lag watchdog saying frames are backed up, as the recorder
// does: the timeline doesn't follow them later at all.
void test_r_ts_discipline::test_late_frames_while_backed_up()
{
    stream s;
    s.run(5 * MIN);
    int64_t worst = late_frames(s, 5.0 * SEC, 2 * SEC, 1 * MIN, 5 * SEC);
    RTF_ASSERT(worst <= 10);

    stream t;
    t.run(5 * MIN);
    worst = late_frames(t, 20.0 * SEC, 1 * MIN, 20 * MIN, 30 * SEC);
    RTF_ASSERT(worst <= 10);
    t.run(5 * MIN);
    RTF_ASSERT(llabs(t.last_capture_error) <= 10);
    RTF_ASSERT(!t.went_back);
    RTF_ASSERT(t.d.jumps() == 0);
}

// Backed up doesn't stop the timeline moving earlier: stored time ahead of
// arrival can only be the camera's clock, however late the frames are.
void test_r_ts_discipline::test_earlier_while_backed_up()
{
    D d;
    const int64_t t0 = 1795000000000;
    // Each frame's stored time is 1 s ahead of its arrival.
    for(int64_t ms = 0; ms <= 60 * SEC; ms += 33)
        d.video_frame(t0 + ms + SEC, t0 + ms, true);
    // A minute at 0.5%: 300 ms taken out.
    RTF_ASSERT(d.correction_ms() <= -250);

    // And the other way, frames 1 s behind: not moved later at all.
    D e;
    for(int64_t ms = 0; ms <= 60 * SEC; ms += 33)
        e.video_frame(t0 + ms - SEC, t0 + ms, true);
    RTF_ASSERT(e.correction_ms() == 0);
}

// How the window carries the backed-up flag, and a long window's slew, on
// frames that are all 1 s late (stored time 1 s behind arrival).
void test_r_ts_discipline::test_backed_up_window()
{
    const int64_t t0 = 1795000000000;
    const int64_t frame = 33;

    // Any backed-up frame holds its window: here only the first frame of each
    // window is flagged (the watchdog's view can change inside a window).
    D d;
    int64_t ms = 0;
    for(; ms <= 60 * SEC; ms += frame)
        d.video_frame(t0 + ms - SEC, t0 + ms, ms % D::WINDOW_MS < frame);
    RTF_ASSERT(d.correction_ms() == 0);

    // Once nothing is flagged, it follows again: a minute at 0.1%, 60 ms.
    for(int64_t end = ms + 60 * SEC; ms <= end; ms += frame)
        d.video_frame(t0 + ms - SEC, t0 + ms, false);
    RTF_ASSERT(d.correction_ms() >= 50);
    RTF_ASSERT(d.correction_ms() <= 62);

    // A window stretched by 20 s with no frames earns no more than two.
    int64_t before = d.correction_ms();
    ms += 20 * SEC;
    d.video_frame(t0 + ms - SEC, t0 + ms, false);
    RTF_ASSERT(d.correction_ms() - before <= 5);
}

// The drift is how far the camera's clock has moved from ours since the
// stream started: 400 ppm fast is 1.44 s an hour, reported negative.
void test_r_ts_discipline::test_drift_reported()
{
    stream s;
    s.clock_rate = 1.0 + 400e-6;
    RTF_ASSERT(s.d.anchored_at_ms() == 0);
    s.run(10 * HOUR);
    RTF_ASSERT(s.d.anchored_at_ms() == s.first_arrival);
    RTF_ASSERT(llabs(s.d.drift_ms() + 14400) < 200);
    RTF_ASSERT(s.d.drift_ms() == s.d.correction_ms());   // no jump: the correction is all drift

    stream t;
    t.clock_rate = 1.0 - 400e-6;
    t.run(10 * HOUR);
    RTF_ASSERT(llabs(t.d.drift_ms() - 14400) < 200);

    stream g;
    g.run(10 * HOUR);
    RTF_ASSERT(llabs(g.d.drift_ms()) < 100);
}

// One warning as the drift reaches each 10 s, either way: three days at
// 400 ppm is about 104 s, ten warnings, never two for the same 10 s.
void test_r_ts_discipline::test_drift_warnings()
{
    stream s;
    s.clock_rate = 1.0 + 400e-6;
    s.run(72 * HOUR);
    RTF_ASSERT(s.drift_warnings.size() == 10);
    for(size_t i = 0; i < s.drift_warnings.size(); ++i)
    {
        int64_t at = -s.drift_warnings[i];
        RTF_ASSERT(at >= (int64_t)(i + 1) * D::DRIFT_WARN_MS && at < (int64_t)(i + 1) * D::DRIFT_WARN_MS + 100);
    }

    stream t;
    t.clock_rate = 1.0 - 400e-6;
    t.run(8 * HOUR);
    RTF_ASSERT(t.drift_warnings.size() == 1);
    RTF_ASSERT(t.drift_warnings[0] >= D::DRIFT_WARN_MS);

    // A good clock: none.
    stream g;
    g.jitter_ms = 40;
    g.run(24 * HOUR);
    RTF_ASSERT(g.drift_warnings.empty());
}

// A jump re-anchors: what it was set to isn't drift, the drift starts again
// from there, and the warnings with it.
void test_r_ts_discipline::test_drift_after_jump()
{
    stream s;
    s.clock_rate = 1.0 + 400e-6;
    s.run(8 * HOUR);
    RTF_ASSERT(s.drift_warnings.size() == 1);
    s.cam -= 3.0 * HOUR;
    s.frame();
    RTF_ASSERT(s.d.jumped());
    RTF_ASSERT(!s.d.drift_warning());
    RTF_ASSERT(s.d.anchored_at_ms() == s.last_arrival);
    RTF_ASSERT(llabs(s.d.drift_ms()) <= 1);
    RTF_ASSERT(s.d.correction_ms() > 3 * HOUR - 20 * SEC);

    s.run(8 * HOUR);
    RTF_ASSERT(llabs(s.d.drift_ms() + 11520) < 200);
    RTF_ASSERT(s.drift_warnings.size() == 2);
    RTF_ASSERT(-s.drift_warnings[1] >= D::DRIFT_WARN_MS && -s.drift_warnings[1] < D::DRIFT_WARN_MS + 100);
}

void test_r_ts_discipline::test_drift_message()
{
    RTF_ASSERT(drift_message(-10000, (int64_t)(8.3 * HOUR)) ==
               "the camera's clock is 10.0 s fast of ours after 8.3 h (about 1.2 s an hour); "
               "the recording is kept on our clock; check that the camera takes its time from the internet (NTP)");
    RTF_ASSERT(drift_message(20500, 10 * HOUR) ==
               "the camera's clock is 20.5 s slow of ours after 10.0 h (about 2.0 s an hour); "
               "the recording is kept on our clock; check that the camera takes its time from the internet (NTP)");
    // Too soon for a rate.
    RTF_ASSERT(drift_message(-10000, 2 * MIN) ==
               "the camera's clock is 10.0 s fast of ours; "
               "the recording is kept on our clock; check that the camera takes its time from the internet (NTP)");
}

void test_r_ts_discipline::test_recording_clock_json()
{
    auto j = recording_clock_json(true, -90000, 1795000000000, 2);
    RTF_ASSERT(j.is_object());
    RTF_ASSERT(j["drift_ms"].get<int64_t>() == -90000);
    RTF_ASSERT(j["since_ms"].get<int64_t>() == 1795000000000);
    RTF_ASSERT(j["jumps"].get<int>() == 2);
    RTF_ASSERT(recording_clock_json(false, -90000, 1795000000000, 2).is_null());
    RTF_ASSERT(recording_clock_json(true, 0, 0, 0).is_null());
}

namespace
{

// A camera with sound, as the recorder sees it: a picture every 100 ms, a sound packet every 20 ms, each stored at
// stream start + pts + the picture's correction, the sound also moved by what r_sound_place says.
struct av_stream
{
    D d;
    r_sound_place p;
    int64_t now {1795000000000};
    int64_t clock_set {0};         // by how much our own clock was set, all in all: the steady one doesn't go along
    int64_t start {1795000000000};
    int64_t v_pts {0};
    int64_t a_pts {0};
    int moved {0};                 // times the sound was placed anew
    int64_t shift {0};
    int64_t worst_sound {0};       // furthest a sound packet was stored from the wall clock
    int64_t stored_sound {0};
    int64_t v_late {0};            // the picture's time behind the wall clock
    double a_fast {0};             // the sound clock's ms gained per ms
    double a_gained {0};
    std::function<int64_t(int64_t)> store;   // the real storage: the time it gives a sound packet
    int64_t undone {0};            // by how much it differs from ours

    void picture()
    {
        const int64_t raw = start + v_pts;
        p.picture(raw + d.video_frame(raw, now) - v_late, now - clock_set);
    }
    void sound()
    {
        const int64_t ts = start + a_pts + (int64_t)a_gained + d.correction_ms();
        shift = p.sound(ts, now, now - clock_set);
        moved += p.placed() ? 1 : 0;
        stored_sound = ts + shift;
        worst_sound = (std::max)(worst_sound, (int64_t)llabs(stored_sound - now));
        if(store)
            undone = store(stored_sound) - stored_sound;
    }
    void set_clock(int64_t by) { now += by; clock_set += by; }
    // ms of real time, both clocks of the camera running; what is sent of the two.
    void run(int64_t ms, bool pictures = true, bool sounds = true)
    {
        for(int64_t t = 0; t < ms; t += 20)
        {
            now += 20; v_pts += 20; a_pts += 20; a_gained += 20 * a_fast;
            if(pictures && (now / 20) % 5 == 0)
                picture();
            if(sounds)
                sound();
        }
    }
};

// The pts (ms) the receive buffer gives the first packet after `quiet_ms` without one, the packet before it at
// `last_ms`: the RTP clock is 32 bits, a step of more than half of that counts as one back, and the nanoseconds are unsigned.
int64_t pts_after_quiet(int64_t last_ms, int64_t quiet_ms, int64_t rate)
{
    int64_t ticks = quiet_ms * rate / 1000;
    if((uint32_t)ticks > 0x7fffffffu)
        ticks -= (int64_t)1 << 32;
    return (int64_t)((uint64_t)((last_ms + ticks * 1000 / rate) * 1000000) / 1000000);
}

}

void test_r_ts_discipline::test_sound_of_a_normal_camera_is_untouched()
{
    // Sound that comes all along keeps its time, to the millisecond.
    av_stream s;
    s.run(30 * MIN);
    RTF_ASSERT(s.moved == 0 && s.shift == 0);
    // Also when it's a few seconds off the picture, either way: that's the camera's doing.
    for(int64_t off : {-4 * SEC, 4 * SEC})
    {
        av_stream t;
        t.a_pts = off;
        t.run(10 * MIN);
        RTF_ASSERT(t.moved == 0 && t.shift == 0);
    }
    // Its first seconds sent faster than real time: 20 s in half a second, both ahead of the wall clock.
    av_stream b;
    for(int i = 0; i < 1000; ++i)
    {
        b.now += (i % 2); b.v_pts += 20; b.a_pts += 20;
        if(i % 5 == 0)
            b.picture();
        b.sound();
        RTF_ASSERT(b.moved == 0);
    }
    // A pause of an hour with the clock running on, as it should.
    s.run(1 * HOUR, true, false);
    s.run(1 * MIN);
    RTF_ASSERT(s.moved == 0 && s.shift == 0);
}

void test_r_ts_discipline::test_first_sound_late()
{
    // The first packet of a connection gets pts 0, however late it comes.
    for(int64_t wait : {6 * SEC, 10 * MIN, 30 * HOUR})
    {
        av_stream s;
        s.run(wait, true, false);
        s.a_pts = -20;
        s.run(1 * MIN);
        RTF_ASSERT(s.moved == 1);
        RTF_ASSERT(s.worst_sound <= 100);
        // Quiet again and back: the clock runs on, so it stays as it was placed.
        const auto shift = s.shift;
        s.run(20 * MIN, true, false);
        s.run(1 * MIN);
        RTF_ASSERT(s.moved == 1 && s.shift == shift && s.worst_sound <= 100);
    }
    // While the picture pauses: placed where the picture would be by now, not where it stopped.
    av_stream q;
    q.run(1 * MIN, true, false);
    q.run(4 * SEC, false, false);
    q.a_pts = -20;
    q.run(1 * SEC, false, true);
    RTF_ASSERT(q.moved == 1 && q.worst_sound <= 100);
    // Within FAR_MS as before.
    av_stream s;
    s.run(3 * SEC, true, false);
    s.a_pts = -20;
    s.run(1 * MIN);
    RTF_ASSERT(s.moved == 0 && s.shift == 0);
}

void test_r_ts_discipline::test_sound_after_a_very_long_quiet()
{
    // What the receive buffer does, checked against what it gave in a try: 13 hours at 48 kHz.
    RTF_ASSERT(pts_after_quiet(80, 1 * HOUR, 48000) == 80 + 1 * HOUR);
    RTF_ASSERT(pts_after_quiet(80, 13 * HOUR, 48000) > 18446000000000);

    for(int64_t rate : {48000, 16000, 8000})
        for(double part : {0.45, 0.55, 0.95})      // of the 32 bits
        {
            const int64_t quiet = (int64_t)(part * 4294967296.0 / (double)rate) * SEC;
            av_stream s;
            s.run(1 * MIN);
            const int64_t last = s.a_pts;
            // Nearly all of the quiet in one step, its last minute picture by picture.
            s.now += quiet - 1 * MIN; s.v_pts += quiet - 1 * MIN;
            s.run(1 * MIN, true, false);
            s.a_pts = pts_after_quiet(last, quiet, rate) - 20;
            s.worst_sound = 0;
            s.run(1 * MIN);
            RTF_ASSERT(s.moved == (part > 0.5 ? 1 : 0));
            RTF_ASSERT(s.worst_sound <= 100);
        }
}

void test_r_ts_discipline::test_sound_whose_clock_stood_still()
{
    // A camera that doesn't count the quiet: its sound goes on where it stopped.
    av_stream s;
    s.run(1 * MIN);
    for(int i = 1; i <= 5; ++i)
    {
        const int64_t last = s.a_pts;
        s.run(2 * MIN, true, false);
        s.a_pts = last;
        s.run(10 * SEC);
        RTF_ASSERT(s.moved == i);
        RTF_ASSERT(s.worst_sound <= 100);
    }
    // With 6 s of quiet its own time is only just wrong. It stays wrong when nothing at all comes for a while.
    av_stream t;
    t.run(1 * MIN);
    t.run(6 * SEC, true, false);
    t.a_pts -= 6 * SEC;
    t.run(1 * MIN);
    const auto shift = t.shift;
    t.now += 10 * SEC; t.v_pts += 10 * SEC; t.a_pts += 10 * SEC;
    t.sound();
    RTF_ASSERT(t.moved == 1 && t.shift == shift && shift >= 5900);
}

void test_r_ts_discipline::test_clock_jumps_back_with_sound()
{
    // The camera's clock goes back 40 minutes. The picture's jump arrives first, or the sound's, or both while it's quiet.
    // Its sound is 300 ms behind its picture.
    for(int which : {0, 1, 2})
    {
        av_stream s;
        s.a_pts = -300;
        s.run(1 * HOUR);
        const int64_t back = 40 * MIN;
        if(which == 2)
            s.run(1 * MIN, true, false);
        (which == 1 ? s.a_pts : s.v_pts) -= back;
        if(which == 2)
            s.run(1 * MIN, true, false);
        else
            s.run(200);
        (which == 1 ? s.v_pts : s.a_pts) -= back;
        s.run(10 * MIN);
        RTF_ASSERT(s.worst_sound <= 500);
        // Once both clocks have jumped, the sound is back on its own time, as far from the picture as the camera sent it.
        // Placed only in between, and not at all if it was quiet then.
        RTF_ASSERT(s.shift == 0 && s.moved == (which == 2 ? 0 : 1));
        // And the one packet after such a jump whose time is absurd (it stands for "before the start", unsigned).
        const int64_t kept = s.a_pts;
        s.a_pts = 18446744039548;
        s.now += 20; s.v_pts += 20;
        s.sound();
        RTF_ASSERT(llabs(s.stored_sound - s.now) <= 200);
        s.a_pts = kept + 20;
        s.run(1 * MIN);
        RTF_ASSERT(s.worst_sound <= 500);
        RTF_ASSERT(s.shift == 0 && s.moved == (which == 2 ? 1 : 2));
    }
}

void test_r_ts_discipline::test_picture_pauses_sound_goes_on()
{
    // The picture stays away for 15 s, the sound doesn't: nothing is moved, then or afterwards.
    av_stream s;
    s.run(10 * MIN);
    s.run(15 * SEC, false, true);
    RTF_ASSERT(s.moved == 0);
    s.run(10 * MIN);
    RTF_ASSERT(s.moved == 0 && s.shift == 0);
    // Pictures taken in late here, the sound on time, then the pictures catch up.
    std::vector<int64_t> held;
    for(int i = 0; i < 150; ++i)
    {
        s.now += 100; s.v_pts += 100; s.a_pts += 100;
        held.push_back(s.v_pts);
        s.sound();
    }
    for(auto pts : held)
    {
        s.v_pts = pts;
        s.now += 1; s.a_pts += 1;
        s.picture();
        s.sound();
    }
    RTF_ASSERT(s.moved == 0 && s.shift == 0);
}

void test_r_ts_discipline::test_sound_after_a_stall()
{
    // Nothing comes for 5, 15 or 40 s, then all of it at once, late: nothing is moved.
    for(int64_t stall : {5 * SEC, 15 * SEC, 40 * SEC})
        for(int64_t pictures_ahead : {0 * SEC, 2 * SEC, 40 * SEC})      // how far the pictures are taken in before the sound
        {
            av_stream s;
            s.run(10 * MIN);
            const int64_t v0 = s.v_pts, a0 = s.a_pts;
            s.now += stall;
            int64_t v = 0, a = 0;
            while(a < stall)
            {
                for(; v < (std::min)(stall, a + 100 + pictures_ahead); v += 100)
                {
                    s.v_pts = v0 + v + 100;
                    s.picture();
                }
                for(int i = 0; i < 5; ++i)
                {
                    a += 20;
                    s.a_pts = a0 + a;
                    s.sound();
                }
                s.now += 1;
            }
            RTF_ASSERT(s.moved == 0 && s.shift == 0);
            s.v_pts = v0 + stall; s.a_pts = a0 + stall;
            s.run(10 * MIN);
            RTF_ASSERT(s.moved == 0 && s.shift == 0);
        }
}

void test_r_ts_discipline::test_moved_sound_after_a_stall()
{
    // A sound clock 2 % fast, moved back twice by now, by 8 s in all. Then nothing comes for 5, 15 or 40 s (a network that
    // stalls, a recorder that is held up) and all of it at once, late. What waited is stored where it was made, like the
    // sound before it: its own time, 8 s ahead, looks right by the clock just then, and that doesn't make it so.
    for(int64_t stall : {5 * SEC, 15 * SEC, 40 * SEC})
        // How far the pictures are taken in before the sound. -1: no picture until all the sound is in.
        for(int64_t pictures_ahead : {-1 * SEC, 0 * SEC, 2 * SEC, 40 * SEC})
            // How long taking in what waited takes: no time, or 3 s on a slow recorder.
            for(int64_t slow : {0 * SEC, 3 * SEC})
            {
                av_stream s;
                s.a_fast = 0.02;
                s.run(7 * MIN);
                RTF_ASSERT(s.moved >= 2 && s.shift <= -8000);
                // How far ahead of where it was made the sound is stored.
                const auto ahead = [&]() { return s.stored_sound - (s.start + s.a_pts + s.d.correction_ms()); };
                RTF_ASSERT(ahead() >= 0 && ahead() <= 4100);
                const auto shift = s.shift;
                const auto moved = s.moved;
                const int64_t v0 = s.v_pts, a0 = s.a_pts, since = s.now;
                const double gained = s.a_gained;
                s.now += stall;
                // 100 ms of it at a time, until the newest is in. The camera goes on meanwhile.
                int64_t v = 0, a = 0;
                while(a < s.now - since)
                {
                    for(; pictures_ahead >= 0 && v < (std::min)(s.now - since, a + 100 + pictures_ahead); v += 100)
                    {
                        s.v_pts = v0 + v + 100;
                        s.picture();
                    }
                    for(int i = 0; i < 5; ++i)
                    {
                        a += 20;
                        s.a_pts = a0 + a;
                        s.a_gained = gained + (double)a * s.a_fast;
                        s.sound();
                        // What the sound's clock gains meanwhile comes on top: 0.8 s in 40.
                        RTF_ASSERT(ahead() >= 0 && ahead() <= 4100 + a / 50 + 20);
                    }
                    s.now += (std::max)((int64_t)1, slow * 100 / stall);
                }
                RTF_ASSERT(s.shift == shift && s.moved == moved);
                for(; v < a; v += 100)
                {
                    s.v_pts = v0 + v + 100;
                    s.picture();
                }
                // And it goes on as before: moved back again when it is 4 s ahead, never further than that.
                s.v_pts = v0 + a; s.a_pts = a0 + a;
                const int64_t limit = 4100 + a / 50 + 20;
                for(int i = 0; i < 10 * 60 * 50; ++i)
                {
                    s.run(20);
                    RTF_ASSERT(ahead() >= -200 && ahead() <= limit);
                }
                RTF_ASSERT(s.moved > moved && s.shift < shift);
            }
}

void test_r_ts_discipline::test_own_time_right_again_has_to_stay_so()
{
    // What the rule above mustn't lose. The camera's clock jumps 4.5 s ahead, the sound's first: the sound is moved back
    // to the picture. Then the picture jumps too, and that is too little for it to be put right, so both are 4.5 s ahead
    // now and the sound's own time is the right one again. It is taken once it has been nearer to the picture for a few
    // seconds without a break, not at the first packet, and stored time never goes back by more than the storage takes.
    av_stream s;
    s.run(10 * MIN);
    s.a_pts += 4500;
    s.run(200);
    RTF_ASSERT(s.moved == 1 && s.shift <= -4400);
    s.v_pts += 4500;
    int64_t last = s.stored_sound, gone_ms = -1;
    for(int64_t t = 20; t <= 30 * SEC; t += 20)
    {
        s.run(20);
        RTF_ASSERT(s.stored_sound >= last - r_sound_place::BACK_MS);
        last = s.stored_sound;
        if(gone_ms < 0 && s.shift == 0)
            gone_ms = t;
    }
    RTF_ASSERT(gone_ms >= 2 * SEC && gone_ms <= 6 * SEC);
    RTF_ASSERT(s.shift == 0 && s.moved == 1);
}

void test_r_ts_discipline::test_sound_back_after_a_quiet_but_late()
{
    // The recorder is 10 s behind with everything when the sound comes back after a quiet: it is as late as the pictures.
    av_stream s;
    s.run(10 * MIN);
    s.now += 10 * SEC;
    s.run(1 * MIN, true, false);
    s.run(1 * MIN);
    RTF_ASSERT(s.moved == 0 && s.shift == 0);

    // A quiet, then nothing at all for 15 s, then the sound of that time arrives before its pictures do.
    av_stream t;
    t.run(10 * MIN);
    t.run(1 * MIN, true, false);
    const int64_t v0 = t.v_pts;
    t.now += 15 * SEC;
    for(int i = 0; i < 750; ++i)
    {
        t.a_pts += 20;
        t.sound();
    }
    RTF_ASSERT(t.moved == 0);
    for(int i = 1; i <= 150; ++i)
    {
        t.v_pts = v0 + i * 100;
        t.picture();
    }
    t.run(1 * MIN);
    RTF_ASSERT(t.moved == 0 && t.shift == 0);
}

void test_r_ts_discipline::test_storage_goes_along_with_sound_that_is_moved()
{
    // The storage has a rule of its own for a step back: more than 5 s is a clock jump, and it keeps the sound where it was.
    // The recording would then stay ahead of the picture, and of what plugins and viewers get. So through the real storage.
    const char* name = "sound_place.nts";
    auto with_storage = [&](const std::function<void(av_stream&)>& f) {
        r_storage::r_storage_file::allocate(name, 1024 * 1024, 16);
        {
            r_storage::r_storage_file sf(name);
            r_utils::r_nullable<string> params;
            params.set_value(string("sc_audio_rate=8000, sc_audio_channels=1"));
            auto wc = sf.create_write_context("pcmu", params, r_storage::R_STORAGE_MEDIA_TYPE_AUDIO);
            const vector<uint8_t> packet(160, 0x55);
            av_stream s;
            s.store = [&](int64_t ts) { return sf.write_frame(wc, r_storage::R_STORAGE_MEDIA_TYPE_AUDIO, packet.data(), packet.size(), true, ts, 0); };
            f(s);
        }
        // The index too: Revere doesn't make a recording where another's index still is.
        for(const char* f : {name, "sound_place.db", "sound_place.db-shm", "sound_place.db-wal"})
            std::remove(f);
    };

    for(int64_t late : {0, 30, 600, 3000})
    {
        // A sound clock 0.5 % fast: 4 s ahead every 13 minutes. Moved back each time, and the storage goes along.
        with_storage([&](av_stream& s) {
            s.v_late = late;
            s.a_fast = 0.005;
            s.run(45 * MIN);
            RTF_ASSERT(s.moved >= 3 && s.worst_sound <= 4100);
            s.a_fast = 0;
            s.run(10 * SEC);
            RTF_ASSERT(s.undone == 0);
        });
    }
    // 4 % slow: a minute behind after 25 minutes, then moved forward.
    with_storage([&](av_stream& s) {
        s.a_fast = -0.04;
        s.run(26 * MIN);
        RTF_ASSERT(s.moved == 1 && s.undone == 0);
    });
    // The camera's clock jumps, by much and by little, either way, and the picture's jump arrives before the sound's or after.
    for(int64_t jump : {-40 * MIN, -30 * SEC, -8 * SEC, 8 * SEC, 30 * SEC, 40 * MIN})
        for(bool picture_first : {true, false})
            with_storage([&](av_stream& s) {
                s.a_pts = -300;
                s.run(10 * MIN);
                (picture_first ? s.v_pts : s.a_pts) += jump;
                s.run(200);
                (picture_first ? s.a_pts : s.v_pts) += jump;
                s.run(1 * MIN);
                RTF_ASSERT(s.shift == 0 && s.undone == 0);
                RTF_ASSERT(llabs(s.stored_sound - s.now) <= 500);
            });
    // Too little a jump for the picture to be put right: both are then 4.5 s ahead, and the sound is with the picture.
    for(bool picture_first : {true, false})
        with_storage([&](av_stream& s) {
            s.run(10 * MIN);
            (picture_first ? s.v_pts : s.a_pts) += 4500;
            s.run(200);
            (picture_first ? s.a_pts : s.v_pts) += 4500;
            s.run(1 * MIN);
            RTF_ASSERT(s.shift == 0 && s.undone == 0);
        });
    // The sound's clock slips back again and again, each time by less than the storage's limit, all of it by more.
    with_storage([&](av_stream& s) {
        s.run(1 * MIN);
        for(int i = 0; i < 3; ++i)
        {
            s.a_pts -= 3500;
            s.run(40);
        }
        s.run(10 * SEC);
        RTF_ASSERT(s.undone == 0);
    });
}

void test_r_ts_discipline::test_our_own_clock_goes_back()
{
    // By an hour, while it records. The picture isn't stored again over that hour: it goes on where it was and comes
    // back slowly. The sound stays with it, on its own time.
    av_stream s;
    s.run(10 * MIN);
    s.set_clock(-1 * HOUR);
    s.run(5 * MIN);
    RTF_ASSERT(s.moved == 0 && s.shift == 0);
    // And if the picture's time does go back, here by a minute, the sound follows it at once. It doesn't stand still at
    // the newest time given out before, nor is it held there when the clock gets to that time again.
    int64_t now = s.now, last = 0, steady = 1 * HOUR;
    r_sound_place p;
    p.picture(now, steady);
    RTF_ASSERT(p.sound(now, now, steady) == 0);
    now -= 1 * MIN;
    for(int i = 0; i < 6000; ++i)
    {
        now += 20; steady += 20;
        if(i % 5 == 0)
            p.picture(now, steady);
        const int64_t at = now + p.sound(now, now, steady);
        RTF_ASSERT(llabs(at - now) <= 200 && at > last);
        last = at;
    }
}

void test_r_ts_discipline::test_our_own_clock_steps_with_sound_that_was_moved()
{
    // Our clock is set forward (a time server answers at last), and a sound packet comes before the next picture. The
    // picture's timeline doesn't jump along, it follows slowly, so the sound mustn't either. 60 s, and as much as the sound
    // had been moved, where its own time looks right by the clock.
    for(int64_t step : {60 * SEC, 12 * SEC})
        for(int64_t ahead : {12 * SEC, -12 * SEC})
        {
            av_stream s;
            s.run(1 * MIN);
            // The sound's clock gets 12 s ahead of the picture's, or behind it, bit by bit, and the sound is moved.
            s.a_fast = (double)ahead / (double)(20 * MIN);
            s.run(20 * MIN);
            s.a_fast = 0;
            if(ahead < 0)
                s.run(10 * SEC, true, false);   // so far behind it is only judged after a quiet
            s.run(1 * MIN);
            const auto shift = s.shift;
            RTF_ASSERT(llabs(shift) >= 7000);
            const auto moved = s.moved;
            // How far the sound is stored from the picture's timeline.
            const int64_t off = s.stored_sound - (s.start + s.v_pts + s.d.correction_ms());
            s.set_clock(step);
            s.now += 20; s.v_pts += 20; s.a_pts += 20;
            s.sound();
            s.run(10 * MIN);
            RTF_ASSERT(s.moved == moved && s.shift == shift);
            const int64_t off_now = s.stored_sound - (s.start + s.v_pts + s.d.correction_ms());
            RTF_ASSERT(llabs(off_now - off) <= 100);
        }
    // Set back by a minute, the picture's timeline is ahead of the clock for hours. A first sound that is 30 s late then,
    // or a sound clock that stood still for 30 s, is still judged by the picture.
    for(bool first : {true, false})
    {
        av_stream b;
        b.run(1 * MIN, true, !first);
        b.set_clock(-60 * SEC);
        const int64_t last = b.a_pts;
        b.run(30 * SEC, true, false);
        b.a_pts = (first ? b.v_pts - 30 * SEC : last) - 20;
        b.run(1 * MIN);
        RTF_ASSERT(b.moved == 1);
        RTF_ASSERT(llabs(b.stored_sound - (b.start + b.v_pts + b.d.correction_ms())) <= 200);
    }
    // The first sound of a connection, late, comes in that moment: placed with the picture, not at the clock.
    av_stream f;
    f.run(10 * MIN, true, false);
    f.set_clock(60 * SEC);
    f.a_pts = 0;
    f.sound();
    RTF_ASSERT(f.moved == 1);
    RTF_ASSERT(llabs(f.stored_sound - (f.start + f.v_pts + f.d.correction_ms())) <= 200);
}

void test_r_ts_discipline::test_sound_that_stays_away_is_noticed_once()
{
    // Said once for each time the sound stays away for ten minutes, and its return with how long that was.
    r_sound_watch w;
    int64_t t = 5 * HOUR;
    int said = 0;
    auto pictures = [&](int64_t ms) { for(int64_t to = t + ms; t < to; t += 100) said += w.picture(t) ? 1 : 0; };
    pictures(r_sound_watch::AWAY_MS - SEC);     // from the first picture on: the sound never came yet
    RTF_ASSERT(said == 0);
    pictures(3 * HOUR);
    RTF_ASSERT(said == 1);
    RTF_ASSERT(w.sound(t) == r_sound_watch::AWAY_MS - SEC + 3 * HOUR);
    RTF_ASSERT(w.sound(t + 20) == 0);
    // Short pauses say nothing, however many.
    for(int i = 0; i < 30; ++i)
    {
        pictures(9 * MIN);
        RTF_ASSERT(w.sound(t) == 0);
    }
    RTF_ASSERT(said == 1);
    // A second time.
    pictures(11 * MIN);
    RTF_ASSERT(said == 2);
    RTF_ASSERT(w.sound(t) == 11 * MIN);
}

void test_r_ts_discipline::test_sound_that_breaks_off_is_worth_one_reconnect()
{
    // A connection as the recorder sees it: sound for a while with a pause after each part, then none for an hour. How
    // often it would be dropped.
    int64_t t = 5 * HOUR;
    auto drops = [&](int64_t sound_ms, int64_t part_ms, int64_t pause_ms) {
        r_sound_watch w;
        int n = 0;
        const int64_t t0 = t;
        for(int64_t end = t0 + sound_ms + 1 * HOUR; t < end; t += 100)
        {
            n += w.picture(t) && w.broke_off() ? 1 : 0;
            if(t - t0 < sound_ms && (t - t0) % (part_ms + pause_ms) < part_ms)
                w.sound(t);
        }
        return n;
    };
    // Ran for more than an hour and stopped: once. The connection after it, quiet or with a little sound: not again.
    RTF_ASSERT(drops(61 * MIN, 61 * MIN, 0) == 1);
    RTF_ASSERT(drops(0, 1, 0) == 0);
    RTF_ASSERT(drops(59 * MIN, 59 * MIN, 0) == 0);
    // Pauses a stream has at times don't count, those of a camera that sends only noise do.
    RTF_ASSERT(drops(3 * HOUR, 10 * MIN, 4 * SEC) == 1);
    RTF_ASSERT(drops(12 * HOUR, 50 * MIN, 6 * SEC) == 0);
    RTF_ASSERT(drops(12 * HOUR, 3 * SEC, 2 * MIN) == 0);
}

void test_r_ts_discipline::test_sound_before_the_first_picture()
{
    // Nothing to compare with yet, so it keeps its time; and that stays so when the pictures come.
    av_stream b;
    for(int i = 0; i < 1000; ++i)
    {
        b.now += (i % 2); b.v_pts += 20; b.a_pts += 20;
        b.sound();
    }
    RTF_ASSERT(b.moved == 0 && b.shift == 0);
    av_stream s;
    s.run(8 * SEC, false, true);
    RTF_ASSERT(s.moved == 0 && s.shift == 0);
    s.run(10 * MIN);
    RTF_ASSERT(s.moved == 0 && s.shift == 0);
}
