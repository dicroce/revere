#ifndef __r_vss_r_ts_discipline_h
#define __r_vss_r_ts_discipline_h

#include "r_utils/r_macro.h"
#include "r_utils/3rdparty/json/json.h"
#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

namespace r_vss
{

// Keeps one camera's recorded timeline on the wall clock.
//
// A frame is stored at stream start + its pts: the wall clock when the stream
// connected, plus the camera's own elapsed time since. Nothing ties the two
// clocks together after that, so a camera whose clock runs a little fast or
// slow carries the recording away from real time for as long as the stream
// stays up: one camera measured 1.2 s an hour, 90 s ahead after three days.
// Events, alerts and playback are all found by that time.
//
// This steers the timeline back: it returns a correction, in ms, to add to
// stream start + pts, and moves it slowly so frame spacing stays the camera's.
// No threads and no clock: the caller passes each video frame's uncorrected
// time and the wall clock when it arrived. Audio adds the same correction
// (correction_ms()), so sound and picture stay as far apart as the camera
// sent them.
//
// The measure: error = corrected time - arrival. A frame can't arrive before
// it was captured, only later (network jitter, a stall), so the highest error
// in each WINDOW_MS is the one from the frame that was delayed least, and that
// is what the correction follows. Each window it takes out error * window /
// TAU_MS, up to a limit. A window only closes when a frame arrives, so after a
// stall it can be any length; it counts as two at most, since nothing more was
// learned in it than in a short one.
//
// The two directions aren't equally sure:
//  - Stored time ahead of arrival can only be the camera's clock running
//    fast, because a frame can't arrive before it was captured. That is taken
//    out at up to MAX_SLEW_PPM of the window: 0.5%, one frame in two hundred,
//    which no viewer sees.
//  - Stored time behind arrival is either a slow camera clock or frames that
//    reached us late: revere behind on this camera, a Wi-Fi stall, a TCP
//    backlog. So the timeline is moved later by at most MAX_LATE_SLEW_PPM of
//    the window, 60 ms a minute. That is three times the worst camera clock
//    measured (1.2 s an hour, about 330 ppm), but a backlog seconds deep
//    moves the timeline only that much for as long as it lasts, and it is
//    taken back out at the faster rate once frames arrive on time.
//  - While the caller says frames are backed up (its lag watchdog sees them
//    arriving behind live), a window doesn't move the timeline later at all.
//    Moving it earlier is still allowed.
//
// A camera clock that jumps isn't steered out, it is re-anchored at once, at
// that frame: pts stepping back more than JUMP_MS (a stream restart, a clock
// set back), or forward more than JUMP_MS further than the wall clock moved
// since the frame before (a clock set forward; a stall can't do that, its
// frames come with the wall clock ahead of them). The frame is stored at its
// arrival time, or 1 ms after the frame before it if that is later.
//
// How far the correction has moved since the anchor (the first frame, or the
// last jump) is how far the camera's clock has drifted from ours: drift_ms(),
// negative when it runs fast. It is reported on /cameras, and drift_warning()
// is true at the frame where it first reaches DRIFT_WARN_MS either way, and at
// each further DRIFT_WARN_MS. 10 s: a camera
// clock within spec (50 ppm, about 4 s a day) takes more than two days to get
// there, the worst one measured (1.2 s an hour) about eight hours. And 10 s is
// how far the detection pass looks for a stored frame (STORED_MAX_GAP_MS): a
// recorder without this correction, or one where it couldn't keep up, would
// show an event's video from the wrong moment by then. The recording stays
// right, but check that such a camera takes its time from the internet (NTP).
class r_ts_discipline
{
public:
    enum
    {
        WINDOW_MS = 2000,
        TAU_MS = 30000,
        MAX_SLEW_PPM = 5000,
        MAX_LATE_SLEW_PPM = 1000,
        JUMP_MS = 5000,
        DRIFT_WARN_MS = 10000
    };

    // One video frame: raw_ts_ms = stream start + pts, now_ms = the wall clock
    // at arrival, backed_up = frames are reaching us behind live, so this one's
    // lateness says nothing about the camera's clock. Returns the correction
    // to add to raw_ts_ms. One thread.
    R_API int64_t video_frame(int64_t raw_ts_ms, int64_t now_ms, bool backed_up = false);

    // The correction as of the last video frame. Any thread.
    R_API int64_t correction_ms() const { return _published.load(std::memory_order_relaxed); }

    // How many times the camera's clock jumped and the timeline was re-anchored. Any thread.
    R_API int jumps() const { return _jumps.load(std::memory_order_relaxed); }

    // The wall clock (ms since the epoch) the drift has been building up
    // from: the first frame's arrival, or the last jump's. 0 before the first
    // frame. Any thread.
    R_API int64_t anchored_at_ms() const { return _anchored_at.load(std::memory_order_relaxed); }

    // How far the camera's clock has drifted from ours since then, in ms:
    // the correction less what it was at the anchor. Negative: the camera's
    // clock runs fast. Any thread.
    R_API int64_t drift_ms() const { return _drift.load(std::memory_order_relaxed); }

    // True when the last video_frame() re-anchored.
    R_API bool jumped() const { return _jumped; }

    // True when the last video_frame() took the correction to a new multiple
    // of DRIFT_WARN_MS since the anchor: the caller logs it.
    R_API bool drift_warning() const { return _drift_warning; }

private:
    bool _started {false};
    double _correction {0.0};
    std::atomic<int64_t> _published {0};
    int64_t _last_raw_ms {0};
    int64_t _last_now_ms {0};
    int64_t _last_out_ms {0};
    int64_t _window_start_ms {0};
    double _window_max_error {0.0};
    bool _window_has_error {false};
    bool _window_backed_up {false};
    std::atomic<int> _jumps {0};
    std::atomic<int64_t> _anchored_at {0};
    double _anchor_correction {0.0};
    std::atomic<int64_t> _drift {0};
    bool _jumped {false};
    int64_t _drift_warned {0};   // multiples of DRIFT_WARN_MS warned of since the anchor
    bool _drift_warning {false};
};

// Where a camera's sound belongs, when the sound's own time can't say.
//
// Sound is stored at stream start + its pts + the picture's correction (r_ts_discipline). That holds for sound that
// runs all the time. A camera that sends sound only while there is some breaks it in two ways: the first packet of a
// connection gets pts 0 however late it comes, so everything after it would be stored too early by the whole wait; and
// the RTP clock is 32 bits wide, so after more than half its range without a packet (12 hours at 48 kHz, 37 at 16 kHz,
// 75 at 8 kHz) every pts is absurd. A camera clock that jumps can do the same to one packet or to all that follow.
//
// So the sound keeps its own time as long as that can be right, to the millisecond, and is placed at the picture's
// time only when it can't. "Can be right" is a range, not a point, because sound and picture both reach us late at
// times, and not always together:
//  - not later than BACK_MS after the wall clock, or after where the picture has got to if that's ahead of it (a camera
//    may send its first seconds faster than real time);
//  - not earlier than FAR_MS before the newest picture's time, whatever the wall clock says: when that was set back, the
//    picture's timeline stays ahead of it for hours. This only counts after FAR_MS of pictures without sound: sound that
//    came all along and is late has been held up here, and is right as it is. Past STALE_MS it isn't that any more,
//    whatever came before.
//  - not further back than BACK_MS from the last sound.
// A camera whose sound clock runs faster than its picture's leaves that range every few hours or days. Its sound is then
// moved back once, by BACK_MS at most, and the storage squeezes the packets that overlap.
// Sound that was moved gets its own time back when that fits again and the moved one doesn't, or when both fit and its own
// has been the nearer one for AGAIN_MS. Not at once: after a stall the packets that waited come in late, and against where
// the picture is by then, the own time of a clock that runs fast looks right. What takes longer than AGAIN_MS to come in,
// or comes in two goes further apart than that, can still lose its place that way, until it is moved back again.
//
// Pictures without sound are counted by the pictures, HOP_MS at most for each: when nothing comes at all (a network
// that stalls, a recorder that was suspended) that is no quiet, and what arrives afterwards keeps its time.
//
// No clocks: the caller passes them. The wall clock is what the timeline follows; how long ago the last picture came is
// measured by the steady one, since the wall clock can be set, and the picture's timeline doesn't jump along with it.
// Pictures and sound come on two threads.
class r_sound_place
{
public:
    enum
    {
        FAR_MS = 5000,
        STALE_MS = 60000,
        HOP_MS = 1000,
        // How far ahead the sound may get, and the furthest it is ever moved back. Less than what the storage takes for a
        // clock jump (r_storage_file, 5 s): it would undo the step and keep the sound where it was.
        BACK_MS = 4000,
        // How long the sound's own time has to have been nearer to the picture than the time it was moved to, before it is
        // taken again. Longer than what waited through a stall usually takes to come in.
        AGAIN_MS = 5000
    };

    // One picture, stored at ts_ms, that arrived at steady_ms.
    R_API void picture(int64_t ts_ms, int64_t steady_ms);

    // One sound packet, which would be stored at ts_ms and arrived at now_ms by the wall clock: the ms to add to that, and
    // to its pts. 0 for sound whose own time can be right and that never had to be placed. Before the first picture there
    // is nothing to go by: as last time.
    R_API int64_t sound(int64_t ts_ms, int64_t now_ms, int64_t steady_ms);

    // True when the last sound() placed it anew: the caller logs it. The sound's thread.
    R_API bool placed() const { return _placed; }

private:
    std::mutex _lock;
    bool _has_picture {false};
    int64_t _picture_ts_ms {0};
    int64_t _picture_steady_ms {0};
    int64_t _quiet_ms {0};      // of pictures since the last sound
    int64_t _shift_ms {0};
    int64_t _last_ms {0};       // the furthest the sound has got, as given out
    int64_t _nearer_since_ms {INT64_MIN};   // steady: since when its own time has been the nearer one; INT64_MIN: it isn't
    bool _placed {false};
};

// Notices when the sound a camera announced stays away for long while its picture goes on, for the log: such a camera stays
// connected (recording_stream_dead), so nothing else tells of it. And whether it looks broken rather than quiet: it ran
// for STEADY_MS without a pause of more than PAUSE_MS, then stopped. A new connection may bring that back, so it is worth
// one. Only one: the next connection has a watch of its own, for which the sound has to run that long again.
// One per connection. No clock: the caller passes the steady one. Pictures and sound come on two threads.
class r_sound_watch
{
public:
    enum { AWAY_MS = 600000, STEADY_MS = 3600000, PAUSE_MS = 5000 };

    // One picture: true when there has been no sound for AWAY_MS, since the last one or since the first picture. Once for
    // each time it stays away.
    R_API bool picture(int64_t steady_ms);

    // After picture() was true: whether the sound had been running all the time until it stopped. The picture's thread.
    R_API bool broke_off() const { return _broke_off; }

    // One sound packet: how long there was none, in ms, if picture() had said so. Otherwise 0.
    R_API int64_t sound(int64_t steady_ms);

private:
    std::mutex _lock;
    bool _started {false};
    bool _away {false};
    bool _heard {false};
    bool _broke_off {false};
    int64_t _last_ms {0};       // the last sound, or the first picture
    int64_t _steady_since_ms {0};   // the first sound since which there was no pause
};

// The warning for a drift of drift_ms over_ms after the anchor: "the camera's
// clock is 10.0 s fast of ours after 8.3 h (about 1.2 s an hour); ...; check
// that the camera takes its time from the internet (NTP)".
R_API std::string drift_message(int64_t drift_ms, int64_t over_ms);

// /cameras' recording_clock: {"drift_ms", "since_ms", "jumps"}, or null while
// the camera isn't recording (or before its first frame).
R_API nlohmann::json recording_clock_json(bool receiving_video, int64_t drift_ms, int64_t anchored_at_ms, int jumps);

}

#endif
