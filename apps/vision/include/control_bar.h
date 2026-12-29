
#ifndef __vision_control_bar_h
#define __vision_control_bar_h

#include <map>
#include <functional>
#include <mutex>
#include <string>
#include <cstdint>
#include <algorithm>
#include <chrono>
#include "r_utils/r_time_utils.h"
#include "timerange.h"
#include "segment.h"
#include "motion_event.h"
#include "analytics_event.h"
#include "error_handling.h"
#include "r_utils/r_nullable.h"

namespace vision
{

enum control_bar_button_type
{
    CONTROL_BAR_BUTTON_LIVE,
    CONTROL_BAR_BUTTON_PLAY,
    CONTROL_BAR_BUTTON_PAUSE
};

enum export_state
{
    EXPORT_STATE_NONE,
    EXPORT_STATE_CONFIGURING,
    EXPORT_STATE_STARTED,
    EXPORT_STATE_IN_PROGRESS,
    EXPORT_STATE_FINISHED_SUCCESS,
    EXPORT_STATE_FINISHED_ERROR
};

struct control_bar_state
{
    bool has_audio {false};
    float volume_gain {0.0f};
    bool denoise {false};
    int playhead_pos {1000};
    // The pane this bar belongs to follows live video, or is about to: set every frame from pipeline_host::follows_live().
    // The playhead at the right edge doesn't say so by itself, a recording can bring it there too.
    bool follows_live {true};
    // When the recorded picture on the pane is from: set every frame from pipeline_host::old_picture_time(), null when
    // there is none. The playhead can stand somewhere else: in a gap, or at the edge of a range moved with < and >.
    r_utils::r_nullable<std::chrono::system_clock::time_point> old_picture;
    uint16_t playhead_x {4};
    uint16_t playhead_width {3};
    bool dragging {false};
    std::chrono::steady_clock::time_point last_slider_callback_time {};
    uint16_t timerange_minutes {20};
    timerange tr;
    std::vector<segment> segments;
    std::vector<motion_event> motion_events;
    std::vector<analytics_event> analytics_events;
    bool entered {false};
    bool need_update_data {true};
    export_state exp_state {EXPORT_STATE_NONE};
    std::chrono::system_clock::time_point export_start_time;
    std::string export_id;
    int export_percent_complete {0};
    r_utils::r_nullable<std::chrono::system_clock::time_point> scrollback_limit;

    // Set by the Snap button (and the S key); the main loop saves the selected
    // tile's frame and clears it.
    bool snapshot_requested {false};

    // Set the number of minutes in the timerange.
    // This is centered around the current playhead position.
    // Get the current playhead position in time, and set the playhead to it after the range is set if it is within the new range.
    void set_timerange_minutes(uint16_t minutes)
    {
        // Input validation
        if (!state_validate::is_valid_timerange_minutes(static_cast<int>(minutes)))
        {
            R_LOG_ERROR("Invalid timerange minutes: %u, keeping current value: %u", minutes, timerange_minutes);
            return;
        }

        // Validate current playhead position before using it
        if (!state_validate::is_valid_playhead_position(playhead_pos))
        {
            R_LOG_ERROR("Invalid playhead position during timerange change: %d", playhead_pos);
            playhead_pos = (std::max)(0, (std::min)(1000, playhead_pos)); // Clamp to valid range
        }

        // Safe division for playhead calculation
        auto playhead_frac_maybe = state_validate::safe_divide(static_cast<double>(playhead_pos), 1000.0);
        if (!playhead_frac_maybe.has_value())
        {
            R_LOG_ERROR("Failed to calculate playhead fraction, using 0.5");
            playhead_frac_maybe = 0.5; // Fallback to middle
        }
        
        auto playhead_entry_frac = playhead_frac_maybe.value();

        // Safe duration calculation
        auto duration_maybe = state_validate::safe_duration_millis(tr.get_start(), tr.get_end());
        if (!duration_maybe.has_value())
        {
            R_LOG_ERROR("Invalid timerange duration, cannot update");
            return;
        }
        
        auto duration_seconds = duration_maybe.value() / 1000;
        auto playhead_offset_seconds = static_cast<int64_t>(playhead_entry_frac * duration_seconds);
        
        // Bounds check the offset
        if (!state_validate::is_safe_addition(0, playhead_offset_seconds))
        {
            R_LOG_ERROR("Playhead offset too large: %lld", playhead_offset_seconds);
            return;
        }

        auto playhead_time = tr.get_start() + std::chrono::seconds(playhead_offset_seconds);
        auto half = minutes / 2;
        timerange_minutes = minutes;

        // Safe range setting
        try 
        {
            if(minutes >= timerange_minutes)
                set_range(playhead_time + std::chrono::minutes(half));
            else
                set_range(playhead_time - std::chrono::minutes(half));
        }
        catch (const std::exception& e)
        {
            R_LOG_ERROR("Failed to set new range: %s", e.what());
            return;
        }

        // Recalculate playhead position safely
        auto new_duration_maybe = state_validate::safe_duration_millis(tr.get_start(), tr.get_end());
        if (!new_duration_maybe.has_value())
        {
            R_LOG_ERROR("Invalid new timerange duration");
            return;
        }
        
        auto new_time_delta_maybe = state_validate::safe_duration_millis(tr.get_start(), playhead_time);
        if (!new_time_delta_maybe.has_value())
        {
            // Playhead is outside new range, set to middle
            playhead_pos = 500;
            return;
        }

        auto new_time_frac_maybe = state_validate::safe_divide(
            static_cast<double>(new_time_delta_maybe.value()),
            static_cast<double>(new_duration_maybe.value())
        );
        
        if (!new_time_frac_maybe.has_value())
        {
            playhead_pos = 500; // Fallback to middle
            return;
        }

        int new_playhead_pos = static_cast<int>(new_time_frac_maybe.value() * 1000);
        
        // Final validation and clamping
        if (state_validate::is_valid_playhead_position(new_playhead_pos))
        {
            playhead_pos = new_playhead_pos;
        }
        else
        {
            playhead_pos = (std::max)(0, (std::min)(1000, new_playhead_pos));
        }
    }

    uint16_t get_timerange_minutes() const
    {
        return timerange_minutes;
    }

    void set_range(const std::chrono::system_clock::time_point& end)
    {
        auto now = std::chrono::system_clock::now();
        if(end > now)
        {
            tr.set_end(now);
            tr.set_start(now - std::chrono::minutes(timerange_minutes));
        }
        else
        {
            tr.set_start(end - std::chrono::minutes(timerange_minutes));
            tr.set_end(end);

        }
        //playhead_pos = 1000;
        need_update_data = true;
    }

    void live()
    {
        set_range(std::chrono::system_clock::now());
        playhead_pos = 1000;  // Ensure playhead goes to the right edge when going live
    }

    bool at_live() const
    {
        return follows_live && playhead_pos >= 1000;
    }

    // The picture on the pane is from t: the playhead goes with it. With live video that's the right edge, also when a
    // recording has caught up with live. A recording takes the range along when it runs off the right edge, and when the
    // bar stood at the right edge while the recording is from before the range. Otherwise someone is looking at a later
    // part of the timeline, and the range stays.
    void follow_picture(const std::chrono::system_clock::time_point& t)
    {
        if(dragging)
            return;
        if(follows_live)
        {
            if(!at_live())
                live();
        }
        else if(tr.time_is_in_range(t))
            playhead_pos = tr.time_to_range(t, 0, 1000);
        else if(t > tr.get_end() || playhead_pos >= 1000)
            follow_playhead(t);
    }

    // The time to show beside the picture: when the picture is from. During a drag it's the place under the mouse, and while
    // an export is set up it's the playhead, where the file will end.
    std::chrono::system_clock::time_point picture_time() const
    {
        return dragging || exp_state == EXPORT_STATE_CONFIGURING || old_picture.is_null() ? playhead_time() : old_picture.value();
    }

    // Playback has moved past the visible range (gap skip, or just reaching the
    // right edge): pan the range so the playhead lands a quarter of the way in
    // and has room to keep moving right.
    void follow_playhead(const std::chrono::system_clock::time_point& t)
    {
        set_range(t + (std::chrono::minutes(timerange_minutes) * 3) / 4);
        if(tr.time_is_in_range(t))
            playhead_pos = (std::max)(0, (std::min)(1000, tr.time_to_range(t, 0, 1000)));
        else
            playhead_pos = 1000;
    }

    std::pair<std::chrono::system_clock::time_point, std::chrono::system_clock::time_point> get_range() const
    {
        return tr.get();
    }

    // Move the bar forward in time by the specified duration.
    void forward(const std::chrono::seconds& d)
    {
        auto now = std::chrono::system_clock::now();

        // Remember the current playhead position in time
        auto playhead_entry_frac = playhead_pos / 1000.0;
        auto playhead_time = tr.get_start() + std::chrono::seconds((int)(playhead_entry_frac * std::chrono::duration_cast<std::chrono::seconds>(tr.get_end() - tr.get_start()).count()));

        // Move, but dont move past the current time.
        auto original_end = tr.get_end();
        auto then = original_end + d;
        if(then > now)
        {
            tr.set_end(now);
            tr.set_start(tr.get_start() + (now - original_end));
        }
        else
        {
            tr.set_end(then);
            tr.set_start(tr.get_start() + d);
        }

        // If the old playhead time is outside the new range, move it to the start or end of the range
        if(playhead_time < tr.get_start())
            playhead_time = tr.get_start();
        if(playhead_time > tr.get_end())
            playhead_time = tr.get_end();

        // Set the playhead position to the same time it was before the move
        auto new_time_delta = playhead_time - tr.get_start();
        auto new_time_frac = std::chrono::duration_cast<std::chrono::seconds>(new_time_delta).count() / (double)std::chrono::duration_cast<std::chrono::seconds>(tr.get_end() - tr.get_start()).count();
        playhead_pos = (int)(new_time_frac * 1000);
    }

    // Move the bar backward in time by the specified duration.
    void backward(const std::chrono::seconds& d)
    {
        // Remember the current playhead position in time
        auto playhead_entry_frac = playhead_pos / 1000.0;
        auto playhead_time = tr.get_start() + std::chrono::seconds((int)(playhead_entry_frac * std::chrono::duration_cast<std::chrono::seconds>(tr.get_end() - tr.get_start()).count()));

        tr.set_start(tr.get_start() - d);
        tr.set_end(tr.get_end() - d);

        // Clamp against the oldest recorded data so we don't scroll into the void.
        if(!scrollback_limit.is_null() && tr.get_start() < scrollback_limit.value())
        {
            auto window = tr.get_end() - tr.get_start();
            tr.set_start(scrollback_limit.value());
            tr.set_end(scrollback_limit.value() + window);
        }

        // If the old playhead time is outside the new range, move it to the start or end of the range
        if(playhead_time < tr.get_start())
            playhead_time = tr.get_start();
        if(playhead_time > tr.get_end())
            playhead_time = tr.get_end();

        // Set the playhead position to the same time it was before the move
        auto new_time_delta = playhead_time - tr.get_start();
        auto new_time_frac = std::chrono::duration_cast<std::chrono::seconds>(new_time_delta).count() / (double)std::chrono::duration_cast<std::chrono::seconds>(tr.get_end() - tr.get_start()).count();
        playhead_pos = (int)(new_time_frac * 1000);
    }

    std::chrono::system_clock::time_point playhead_time() const
    {
        auto delta = std::chrono::duration_cast<std::chrono::seconds>(tr.get_end() - tr.get_start()).count();
        return tr.get_start() + std::chrono::seconds((int)(delta * (playhead_pos / 1000.0)));
    }

    std::string playhead_pos_s() const {return _tp_to_s(playhead_time());}

    std::string range_start_s() const {return _tp_to_s(tr.get_start());}

    std::string range_end_s() const {return _tp_to_s(tr.get_end());}

    void set_contents(const std::vector<segment>& segs) {segments = segs;}

    void set_motion_events(const std::vector<motion_event>& events) {motion_events = events;}

    void set_analytics_events(const std::vector<analytics_event>& events) {analytics_events = events;}

private:
    std::string _tp_to_s(const std::chrono::system_clock::time_point& tp) const
    {
        auto t = std::chrono::system_clock::to_time_t(tp);
        char buf[64];
        auto bdt = r_utils::r_time_utils::to_local_tm(t);
        std::strftime(buf, 64, "%b %d, %Y\n%r", &bdt);
        return std::string(buf);
    }
};

}

#endif
