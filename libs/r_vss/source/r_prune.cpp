
#include "r_vss/r_prune.h"
#include "r_vss/r_ws.h"
#include "r_vss/r_query.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_time_utils.h"

using namespace r_vss;
using namespace r_utils;
using namespace std;
using namespace std::chrono;

static const chrono::minutes PRUNE_CHUNK_SIZE{15};
// How often a camera's older audio is looked over; an audio block takes about an hour to fill.
static const chrono::minutes AUDIO_PRUNE_INTERVAL{10};
// Kept either side of a motion event, as for video.
static const chrono::seconds MOTION_MARGIN{30};

r_prune::r_prune(const std::string& top_dir, r_disco::r_devices& devices, milliseconds motion_retry) :
    _running(false),
    _prune_th(),
    _top_dir(top_dir),
    _devices(devices),
    _cameras(),
    _last_camera_fetch(system_clock::time_point{}),
    _ps(),
    _motion_retry(motion_retry)
{
}

r_prune::~r_prune() noexcept
{
    if(_running)
        stop();
}

void r_prune::start()
{
    if(_running)
        R_THROW(("r_prune already started!"));

    _running = true;

    _prune_th = thread(&r_prune::_entry_point, this);
}

void r_prune::stop()
{
    if(!_running)
        R_THROW(("Cannot stop r_prune if its not running!"));

    _running = false;
    _stop_cv.notify_all();

    _prune_th.join();
}

bool r_prune::hold(const std::string& camera_id, milliseconds wait, const std::function<bool()>& give_up)
{
    const auto until = steady_clock::now() + wait;
    std::unique_lock<std::timed_mutex> working(_work_mutex, std::defer_lock);
    while(!working.try_lock_for(milliseconds(100)))
        if((give_up && give_up()) || steady_clock::now() >= until)
            return false;
    _held.insert(camera_id);
    return true;
}

void r_prune::release(const std::string& camera_id)
{
    std::lock_guard<std::timed_mutex> working(_work_mutex);
    const auto it = _held.find(camera_id);
    if(it != _held.end())
        _held.erase(it);
}

void r_prune::_entry_point()
{
    while(_running)
    {
        {
            std::unique_lock<std::mutex> lock(_stop_mutex);
            _stop_cv.wait_for(lock, std::chrono::seconds(1), [this]{ return !_running.load(); });
        }

        if(!_running)
            break;

        std::lock_guard<std::timed_mutex> working(_work_mutex);
        try
        {
            auto now = system_clock::now();

            // - Periodically, fetch the camera list
            if(now - _last_camera_fetch > seconds(30))
            {
                _last_camera_fetch = now;
                _update_cameras();
            }

            if(!_running) break;

            if(!_cameras.empty() && _held.count(_cameras.front().id) > 0)
            {
                _ps.clear();
                _rotate_cameras();
            }
            else if(!_cameras.empty())
            {
                auto unreadable = _motion_unreadable.find(_cameras.front().id);
                if(_ps.is_null() && unreadable != _motion_unreadable.end() && steady_clock::now() < unreadable->second)
                    _rotate_cameras();
                else if(_ps.is_null())
                {
                    prune_state ps;
                    ps.camera = _cameras.front();

                    // The oldest of either stream: audio from before the oldest video has to be freed too.
                    auto first_ts = query_get_oldest_media_ts(_top_dir, _devices, ps.camera.id);
                    auto retention_cutoff = now - chrono::hours(ps.camera.min_continuous_recording_hours.value());

                    if(first_ts.is_null() || first_ts.value() >= retention_cutoff ||
                       !_prune_audio(ps.camera.id, first_ts.value(), retention_cutoff))
                    {
                        _rotate_cameras();
                    }
                    else
                    {
                        auto it = _prune_hwm.find(ps.camera.id);
                        if(it != _prune_hwm.end())
                            ps.cursor = max(first_ts.value(), it->second - PRUNE_CHUNK_SIZE);
                        else
                            ps.cursor = first_ts.value();

                        _ps = ps;
                    }
                }
                else
                {
                    if(!_running) break;

                    auto current_ps = _ps.value();

                    auto retention_cutoff = now - chrono::hours(current_ps.camera.min_continuous_recording_hours.value());

                    if(current_ps.cursor >= retention_cutoff)
                    {
                        _prune_hwm[current_ps.camera.id] = retention_cutoff;
                        _rotate_cameras();
                        _ps.clear();
                        continue;
                    }

                    auto chunk_end = current_ps.cursor + PRUNE_CHUNK_SIZE;
                    if(chunk_end > retention_cutoff)
                        chunk_end = retention_cutoff;

                    // Not enough remaining range to meaningfully prune - done with this camera
                    if(chunk_end - current_ps.cursor < PRUNE_CHUNK_SIZE / 2)
                    {
                        _prune_hwm[current_ps.camera.id] = retention_cutoff;
                        _rotate_cameras();
                        _ps.clear();
                        continue;
                    }

                    // Don't process chunks whose end would require querying beyond now
                    if(chunk_end + chrono::seconds(30) > now)
                    {
                        _prune_hwm[current_ps.camera.id] = retention_cutoff;
                        _rotate_cameras();
                        _ps.clear();
                        continue;
                    }

                    auto known = _known_motion(current_ps.camera.id, current_ps.cursor - MOTION_MARGIN, chunk_end + MOTION_MARGIN);

                    if(!_running) break;

                    if(known.is_null())
                    {
                        // It goes on from here, not behind it.
                        auto& hwm = _prune_hwm[current_ps.camera.id];
                        hwm = (std::max)(hwm, current_ps.cursor);
                        _rotate_cameras();
                        _ps.clear();
                        continue;
                    }

                    // Whether there was motion before that, nobody knows, so that video is kept until its space is needed.
                    // (A minute more, because the time from which motion is known can move on with the clock.)
                    if(current_ps.cursor < known.value().since + MOTION_MARGIN)
                    {
                        current_ps.cursor = known.value().since + MOTION_MARGIN + chrono::minutes(1);
                        _ps = current_ps;
                        continue;
                    }

                    if(known.value().events.empty())
                    {
                        query_remove_blocks(
                            _top_dir,
                            _devices,
                            current_ps.camera.id,
                            current_ps.cursor,
                            chunk_end
                        );
                    }

                    current_ps.cursor = chunk_end;
                    _ps = current_ps;
                }
            }

        }
        catch(const std::exception& e)
        {
            R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
            printf("Pruning Exception: %s\n", e.what());
        }
    }
}

// A block is only freed when it lies wholly in the span given, and an audio block lasts far longer than the spans the
// pass below works in, so audio gets its own pass over everything older than the cutoff. A block goes when no motion
// falls in it, or when it's older than the oldest video, so there is nothing left to play it with. One holding motion
// is kept, as that motion's video is. False: the camera's motion can't be read, and nothing was freed.
bool r_prune::_prune_audio(const std::string& camera_id, system_clock::time_point oldest, system_clock::time_point cutoff)
{
    auto last = _audio_pruned.find(camera_id);
    if(last != _audio_pruned.end() && steady_clock::now() - last->second < AUDIO_PRUNE_INTERVAL)
        return true;

    auto known = _known_motion(camera_id, oldest, cutoff + MOTION_MARGIN);
    if(known.is_null())
        return false;
    _audio_pruned[camera_id] = steady_clock::now();

    auto remove = [&](system_clock::time_point from, system_clock::time_point to){
        if(from < to)
            query_remove_audio_blocks(_top_dir, _devices, camera_id, from, to);
    };

    auto first_video = query_get_first_ts(_top_dir, _devices, camera_id);
    if(!first_video.is_null())
        remove(oldest, (std::min)(cutoff, first_video.value() - milliseconds(1)));

    // The spans between motion events, from when on motion is known.
    auto from = (std::max)(oldest, known.value().since + MOTION_MARGIN);
    for(auto& event : known.value().events)
    {
        remove(from, (std::min)(cutoff, event.start - MOTION_MARGIN));
        from = (std::max)(from, event.end + MOTION_MARGIN);
    }
    remove(from, cutoff);
    return true;
}

// The camera's motion in that time. Null when it can't be read, which isn't the same as no motion: nothing is freed then,
// and it's tried again later.
r_nullable<known_motion> r_prune::_known_motion(const std::string& camera_id, system_clock::time_point start, system_clock::time_point end)
{
    r_nullable<known_motion> known;
    auto unreadable = _motion_unreadable.find(camera_id);
    try
    {
        known.set_value(query_get_known_motion(_top_dir, _devices, camera_id, start, end));
        if(unreadable != _motion_unreadable.end())
        {
            _motion_unreadable.erase(unreadable);
            R_LOG_INFO("The motion of camera %s can be read again, so its older video without motion is deleted again.", camera_id.c_str());
        }
    }
    catch(const std::exception& e)
    {
        // Said once, however long it lasts.
        if(unreadable == _motion_unreadable.end())
            R_LOG_ERROR("The motion of camera %s can't be read, so none of its older video is deleted until it can: %s", camera_id.c_str(), e.what());
        _motion_unreadable[camera_id] = steady_clock::now() + _motion_retry;
    }
    return known;
}

// Without motion detection there is no telling what has motion, and the switch for this is shown as off.
static bool _prunes(const r_disco::r_camera& c)
{
    return c.do_motion_pruning.value() == true && c.do_motion_detection.value() == true && c.state == "assigned";
}

void r_prune::_update_cameras()
{
    auto cameras = query_get_cameras(_devices);

    // Remove cameras that are no longer eligible (pruning or motion detection disabled, or unassigned)
    for(auto it = _cameras.begin(); it != _cameras.end(); )
    {
        bool still_eligible = false;
        for(auto& c : cameras)
        {
            if(c.id == it->id && _prunes(c))
            {
                *it = c; // refresh in case fields changed
                still_eligible = true;
                break;
            }
        }

        if(!still_eligible)
        {
            if(!_ps.is_null() && _ps.value().camera.id == it->id)
                _ps.clear();
            _prune_hwm.erase(it->id);
            _audio_pruned.erase(it->id);
            _motion_unreadable.erase(it->id);
            it = _cameras.erase(it);
        }
        else ++it;
    }

    // Add newly eligible cameras not yet in the list
    for(auto& c : cameras)
    {
        if(!_prunes(c))
            continue;

        bool found = false;
        for(auto& cc : _cameras)
        {
            if(cc.id == c.id) { found = true; break; }
        }

        if(!found)
            _cameras.push_back(c);
    }
}

void r_prune::_rotate_cameras()
{
    if(_cameras.empty())
        return;

    auto c = _cameras.front();
    _cameras.pop_front();
    _cameras.push_back(c);
}
