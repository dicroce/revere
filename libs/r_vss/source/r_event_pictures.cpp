#include "r_vss/r_event_pictures.h"
#include "r_vss/r_thumb_maker.h"
#include "r_vss/r_query.h"
#include "r_utils/r_file.h"
#include "r_utils/r_logger.h"
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <climits>
#include <cmath>
#include <cstring>

using namespace r_vss;
using namespace r_storage;
using namespace r_utils;
using namespace std;

namespace
{
const uint16_t CONTENT_MIN = 16;

bool _row_black(const uint8_t* rgb, uint16_t size, int row)
{
    const uint8_t* p = rgb + (size_t)row * size * 3;
    for(size_t i = 0; i < (size_t)size * 3; ++i)
        if(p[i])
            return false;
    return true;
}

bool _column_black(const uint8_t* rgb, uint16_t size, int column, int row_from, int row_to)
{
    for(int row = row_from; row < row_to; ++row)
    {
        const uint8_t* p = rgb + ((size_t)row * size + column) * 3;
        if(p[0] || p[1] || p[2])
            return false;
    }
    return true;
}

void _add_class(string& classes, const string& class_name)
{
    if(class_name.empty())
        return;
    size_t at = 0;
    while(at <= classes.size())
    {
        auto comma = classes.find(',', at);
        if(comma == string::npos)
            comma = classes.size();
        if(classes.compare(at, comma - at, class_name) == 0)
            return;
        at = comma + 1;
    }
    if(!classes.empty())
        classes += ",";
    classes += class_name;
}
}

bool r_vss::letterbox_content(const uint8_t* rgb, size_t bytes, uint16_t size, uint16_t& x, uint16_t& y, uint16_t& w, uint16_t& h)
{
    if(rgb == nullptr || size < CONTENT_MIN || bytes < (size_t)size * size * 3)
        return false;
    int top = 0;
    while(top < size && _row_black(rgb, size, top))
        ++top;
    if(top == size)
        return false;
    int bottom = 0;
    while(_row_black(rgb, size, size - 1 - bottom))
        ++bottom;
    // The bars are the same above and below: the smaller count is the bar, and a longer one is the picture's own dark.
    const int bar_y = min(top, bottom);
    const int rows = size - 2 * bar_y;
    int left = 0;
    while(left < size && _column_black(rgb, size, left, bar_y, bar_y + rows))
        ++left;
    int right = 0;
    while(right < size - left && _column_black(rgb, size, size - 1 - right, bar_y, bar_y + rows))
        ++right;
    const int bar_x = min(left, right);
    const int columns = size - 2 * bar_x;
    if(rows < CONTENT_MIN || columns < CONTENT_MIN)
        return false;
    x = (uint16_t)bar_x;
    y = (uint16_t)bar_y;
    w = (uint16_t)columns;
    h = (uint16_t)rows;
    return true;
}

vector<uint8_t> r_vss::rgb_to_webp(const uint8_t* rgb, uint16_t w, uint16_t h)
{
    // The encoder takes planar YUV 4:2:0, of even sizes.
    const int ew = w & ~1, eh = h & ~1;
    if(rgb == nullptr || ew == 0 || eh == 0)
        return {};
    try
    {
        const cv::Mat picture(h, w, CV_8UC3, const_cast<uint8_t*>(rgb));
        cv::Mat yuv;
        cv::cvtColor(picture(cv::Rect(0, 0, ew, eh)), yuv, cv::COLOR_RGB2YUV_I420);
        if(!yuv.isContinuous())
            yuv = yuv.clone();
        return yuv420_to_webp(yuv.data, (size_t)yuv.total() * yuv.elemSize(), (uint16_t)ew, (uint16_t)eh,
                              THUMB_EVENT_WEBP_QUALITY, THUMB_WEBP_EFFORT);
    }
    catch(const exception&)
    {
        return {};
    }
}

bool r_event_picture_keeper::keeps(bool first, bool last, bool looked_at, bool found, int64_t ts_ms, int64_t last_kept_ms)
{
    if(first || last || looked_at || found)
        return true;
    return last_kept_ms <= 0 || ts_ms - last_kept_ms >= THIN_MS;
}

uint32_t r_event_picture_keeper::right_blocks(uint32_t blocks, double bytes_a_day, double days)
{
    if(blocks == 0 || !(days > 0.0) || !(bytes_a_day >= 0.0))
        return 0;
    const double bytes = bytes_a_day * HEADROOM * event_picture_days(days);
    const uint32_t least = event_picture_blocks_for_days(days, THUMB_EVENT_PER_DAY_MIN);
    const uint32_t most = event_picture_blocks_for_days(days, THUMB_EVENT_PER_DAY_MAX);
    const double asked = ceil(bytes / (double)THUMB_BLOCK_SIZE);
    uint32_t want = asked >= (double)most ? most : (uint32_t)asked;
    if(want < least)
        want = least;
    if((double)want > (double)blocks * RESIZE_FACTOR || (double)want * RESIZE_FACTOR < (double)blocks)
        return want;
    return 0;
}

r_event_picture_keeper::r_event_picture_keeper(r_event_picture_deps deps) :
    _deps(std::move(deps))
{
}

r_event_picture_keeper::~r_event_picture_keeper() noexcept
{
    try
    {
        stop();
    }
    catch(...)
    {
    }
}

void r_event_picture_keeper::start()
{
    lock_guard<mutex> g(_lock);
    if(_running)
        return;
    _running = true;
    _thread = thread(&r_event_picture_keeper::_loop, this);
}

void r_event_picture_keeper::stop()
{
    {
        lock_guard<mutex> g(_lock);
        if(!_running)
            return;
        _running = false;
    }
    _cv.notify_all();
    if(_thread.joinable())
        _thread.join();
    run_once(true);
    lock_guard<mutex> g(_state_lock);
    _cameras.clear();
}

void r_event_picture_keeper::_loop()
{
    unique_lock<mutex> lk(_lock);
    while(_running)
    {
        _cv.wait_for(lk, chrono::milliseconds(TICK_MS), [this]() { return !_running || !_in.empty(); });
        if(!_running)
            break;
        lk.unlock();
        try
        {
            run_once();
        }
        catch(const exception& e)
        {
            R_LOG_ERROR("event pictures: %s", e.what());
        }
        lk.lock();
    }
}

void r_event_picture_keeper::offer(const string& camera_id, int64_t ts_ms, const vector<uint8_t>& rgb, uint16_t size, r_event_frame frame)
{
    handed f;
    f.camera_id = camera_id;
    f.ts_ms = ts_ms;
    f.frame = frame;
    uint16_t x = 0, y = 0, w = 0, h = 0;
    if(letterbox_content(rgb.data(), rgb.size(), size, x, y, w, h))
    {
        f.w = w;
        f.h = h;
        f.rgb.resize((size_t)w * h * 3);
        for(uint16_t row = 0; row < h; ++row)
            memcpy(&f.rgb[(size_t)row * w * 3], &rgb[((size_t)(y + row) * size + x) * 3], (size_t)w * 3);
    }
    // An end with no picture still ends its event; anything else with none is nothing.
    if(f.rgb.empty() && frame != event_frame_end)
        return;
    {
        lock_guard<mutex> g(_lock);
        if(_in.size() >= QUEUE_MAX)
        {
            ++_dropped;
            if(frame != event_frame_end)
                return;
            f.rgb.clear();
        }
        _in.push_back(std::move(f));
    }
    _cv.notify_one();
}

void r_event_picture_keeper::take(const string& camera_id, int64_t ts_ms, r_event_frame frame, const string& class_name)
{
    if(!_deps.key_frame_picture || frame == event_frame_look)
        return;
    handed f;
    f.camera_id = camera_id;
    f.ts_ms = ts_ms;
    f.at_ms = ts_ms;
    f.frame = frame;
    f.on_purpose = true;
    f.class_name = class_name;
    {
        lock_guard<mutex> g(_lock);
        // An end is always taken up (it ends its event), with no picture when there is no room for more.
        if(_in.size() >= QUEUE_MAX)
        {
            ++_dropped;
            if(frame != event_frame_end)
                return;
            f.on_purpose = false;
        }
        _in.push_back(std::move(f));
    }
    _cv.notify_one();
}

void r_event_picture_keeper::found(const string& camera_id, int64_t ts_ms, const string& class_name)
{
    if(class_name.empty())
        return;
    const int64_t now = _deps.now_ms();
    lock_guard<mutex> g(_state_lock);
    auto& st = _cameras[camera_id];
    waiting_picture* best = nullptr;
    int64_t best_off = 0;
    for(auto& w : st.waiting)
    {
        const int64_t off = w.picture.ts_ms > ts_ms ? w.picture.ts_ms - ts_ms : ts_ms - w.picture.ts_ms;
        if(off > FOUND_NEAR_MS || (best != nullptr && off >= best_off))
            continue;
        best = &w;
        best_off = off;
    }
    if(best != nullptr && best_off == 0)
    {
        _add_class(best->picture.classes, class_name);
        return;
    }
    // Not the frame itself. If that frame was written or passed over already (ts_ms is not after the last written),
    // the nearest waiting one stands for it; if not, its picture may still be on its way: kept for it too.
    if(ts_ms <= st.last_written_ms)
    {
        if(best != nullptr)
            _add_class(best->picture.classes, class_name);
        return;
    }
    if(st.early.size() >= EARLY_MAX)
        st.early.erase(st.early.begin());
    st.early.push_back({ts_ms, class_name, now});
    // And meanwhile the nearest frame that does wait says so too: should the frame itself never come (it was dropped),
    // what was found is still with a picture of that moment.
    if(best != nullptr)
        _add_class(best->picture.classes, class_name);
}

void r_event_picture_keeper::release(const string& camera_id)
{
    lock_guard<mutex> g(_state_lock);
    _cameras.erase(camera_id);   // closes its file
}

bool r_event_picture_keeper::has_open(const string& camera_id)
{
    lock_guard<mutex> g(_state_lock);
    auto it = _cameras.find(camera_id);
    return it != _cameras.end() && it->second.file != nullptr;
}

size_t r_event_picture_keeper::waiting(const string& camera_id)
{
    lock_guard<mutex> g(_state_lock);
    auto it = _cameras.find(camera_id);
    return it == _cameras.end() ? 0 : it->second.waiting.size();
}

size_t r_event_picture_keeper::dropped() const
{
    lock_guard<mutex> g(const_cast<mutex&>(_lock));
    return _dropped;
}

size_t r_event_picture_keeper::run_once(bool everything)
{
    deque<handed> in;
    {
        lock_guard<mutex> g(_lock);
        in.swap(_in);
    }
    const int64_t now = _deps.now_ms();
    for(auto& f : in)
    {
        // The picture is made with no lock held: it is the one slow part.
        vector<uint8_t> image;
        bool same_key = false;   // made on purpose, of the key frame the last one was made of
        if(f.on_purpose)
        {
            // Only for a camera that is recording: there is no key frame of one that isn't, and nothing of it is kept.
            // Not the key frame the last one was made of: a start and what the camera reports a moment later are
            // often one key frame, decoded once.
            int64_t last_key = 0;
            {
                lock_guard<mutex> g(_state_lock);
                auto it = _cameras.find(f.camera_id);
                if(it != _cameras.end())
                    last_key = it->second.last_key_ms;
            }
            int64_t key_ts = 0;
            try
            {
                if(!_deps.key_frame_picture(f.camera_id, last_key, key_ts, image) || key_ts <= 0)
                    image.clear();
            }
            catch(const exception&)
            {
                image.clear();
                key_ts = 0;
            }
            // The picture's time is its key frame's, whether it was made now or for an earlier moment.
            if(key_ts > 0)
            {
                f.ts_ms = key_ts;
                same_key = image.empty() && key_ts <= last_key;
            }
        }
        else if(!f.rgb.empty())
        {
            try
            {
                image = _deps.encode(f.rgb.data(), f.w, f.h);
            }
            catch(const exception&)
            {
                image.clear();
            }
        }
        // (What a camera reported of a key frame whose picture still waits goes with that picture.)
        if(image.empty() && f.frame != event_frame_end && !same_key)
            continue;
        lock_guard<mutex> g(_state_lock);
        auto& st = _cameras[f.camera_id];
        _take(st, f, std::move(image), now);
    }

    vector<string> ids;
    {
        lock_guard<mutex> g(_state_lock);
        for(const auto& c : _cameras)
            ids.push_back(c.first);
    }
    size_t wrote = 0;
    for(const auto& id : ids)
    {
        lock_guard<mutex> g(_state_lock);
        auto it = _cameras.find(id);
        if(it == _cameras.end())
            continue;
        wrote += _write_due(it->second, id, now, everything);
    }
    return wrote;
}

void r_event_picture_keeper::_take(camera_state& st, const handed& f, vector<uint8_t> image, int64_t now)
{
    const bool has = !image.empty() && f.ts_ms > st.last_written_ms;
    const bool look = f.frame == event_frame_look;

    bool first = false;
    if(!look && (f.frame == event_frame_start || !st.event_open))
    {
        st.event_open = true;
        // A picture made on purpose is of the newest key frame, from a little before the event it is the start of.
        st.event_start_ms = f.frame == event_frame_start ? (f.on_purpose ? f.at_ms : f.ts_ms) : 0;
        first = true;
    }

    if(f.on_purpose && !image.empty() && f.ts_ms > st.last_key_ms)
        st.last_key_ms = f.ts_ms;

    // Oldest first: a looked-at frame may be an older one than the last that came.
    auto at = st.waiting.end();
    while(at != st.waiting.begin() && (at - 1)->picture.ts_ms > f.ts_ms)
        --at;
    const bool same = at != st.waiting.begin() && (at - 1)->picture.ts_ms == f.ts_ms;
    if(has || (same && f.on_purpose))
    {
        if(same)
        {
            // The same frame again (an event cut at its longest ends and starts on one frame; a camera's report a
            // moment after its motion started is of the same key frame).
            auto& w = *(at - 1);
            w.first = w.first || first;
            w.last = w.last || f.frame == event_frame_end;
            w.looked_at = w.looked_at || look;
            if(!f.class_name.empty())
                _add_class(w.picture.classes, f.class_name);
        }
        else
        {
            waiting_picture w;
            w.picture.ts_ms = f.ts_ms;
            w.picture.image = std::move(image);
            w.picture.kind = thumb_motion;
            w.picture.event_start_ms = look ? 0 : st.event_start_ms;
            if(_deps.source_size)
            {
                const auto source = _deps.source_size(f.camera_id);
                w.picture.source_width = source.first;
                w.picture.source_height = source.second;
            }
            w.arrived_ms = now;
            w.due_ms = look ? now + GRACE_MS : INT64_MAX;
            w.first = first;
            w.last = f.frame == event_frame_end;
            w.looked_at = look;
            w.in_open_event = !look;
            for(const auto& e : st.early)
                if(e.ts_ms == f.ts_ms)
                    _add_class(w.picture.classes, e.class_name);
            if(!f.class_name.empty())
                _add_class(w.picture.classes, f.class_name);
            st.waiting.insert(at, std::move(w));
        }
    }

    if(f.frame == event_frame_end)
    {
        // An end that came with no picture: the event's newest frame is its last.
        waiting_picture* newest = nullptr;
        for(auto& w : st.waiting)
        {
            if(!w.in_open_event)
                continue;
            newest = &w;
            w.in_open_event = false;
            w.due_ms = now + GRACE_MS;
        }
        if(newest != nullptr)
            newest->last = true;
        st.event_open = false;
        st.event_start_ms = 0;
    }

    st.early.erase(remove_if(st.early.begin(), st.early.end(), [now](const early_find& e) { return now - e.at_ms > GRACE_MS; }),
                   st.early.end());

    // Too many waiting (a long event of a camera with close key frames): the oldest are written now.
    if(st.waiting.size() > WAITING_MAX)
    {
        size_t over = st.waiting.size() - WAITING_MAX;
        for(auto& w : st.waiting)
        {
            if(over == 0)
                break;
            w.due_ms = now;
            --over;
        }
    }
}

size_t r_event_picture_keeper::_write_due(camera_state& st, const string& camera_id, int64_t now, bool everything)
{
    size_t wrote = 0;
    while(!st.waiting.empty())
    {
        const auto& front = st.waiting.front();
        if(!everything && front.due_ms > now && now - front.arrived_ms < HOLD_MAX_MS)
            break;
        waiting_picture w = std::move(st.waiting.front());
        st.waiting.pop_front();
        const bool found = !w.picture.classes.empty();
        if(w.picture.ts_ms <= st.last_written_ms)
            continue;
        if(!keeps(w.first, w.last, w.looked_at, found, w.picture.ts_ms, st.last_kept_ms))
            continue;
        if(!st.file)
        {
            // A camera with no file to write to keeps nothing: the picture is dropped, and decoded if asked for.
            if(now < st.retry_at_ms || !_open(st, camera_id, now))
                continue;
        }
        w.picture.kind = found ? thumb_event : thumb_motion;
        if(st.file->write(w.picture))
        {
            ++wrote;
            st.last_kept_ms = w.picture.ts_ms;
            st.last_written_ms = w.picture.ts_ms;
            st.measured_bytes += w.picture.image.size();
            if(st.measure_since_ms < 0)
                st.measure_since_ms = now;
        }
        else if(w.picture.ts_ms > st.file->last_ts())
        {
            // Not an old picture, and still not taken: the file or its disk is in trouble.
            R_LOG_WARNING("event pictures: camera %s: a picture couldn't be written; its file is left alone for %d minutes",
                          camera_id.c_str(), (int)(RETRY_AFTER_MS / 60000));
            st.file.reset();
            st.retry_at_ms = now + RETRY_AFTER_MS;
        }
    }
    if(wrote > 0 && st.file)
        _resize(st, camera_id, now);
    return wrote;
}

bool r_event_picture_keeper::_open(camera_state& st, const string& camera_id, int64_t now)
{
    const string recording = _deps.record_file_path(camera_id);
    if(recording.empty())
    {
        st.waiting.clear();
        return false;
    }
    st.path = event_pictures_file_path(recording);
    try
    {
        if(!r_fs::file_exists(st.path))
        {
            double days = _deps.days ? _deps.days(camera_id) : 0.0;
            const bool known = days > 0.0;
            uint64_t disk_size = 0, disk_free = 0;
            _deps.disk(st.path, disk_size, disk_free);
            if(!known)
            {
                // Its recording's days aren't known yet (a recording says so only once it has filled): a file now all
                // the same, or its first events' pictures would be let go. For the most days the disk has room for;
                // _resize puts it right from what the camera writes, by when the days are mostly known.
                days = (double)THUMB_EVENT_MAX_DAYS;
                while(days > 1.0 && disk_free < r_thumb_maker::room_needed(thumb_file_bytes(event_picture_blocks_for_days(days)), disk_size))
                    days -= 1.0;
            }
            const uint32_t blocks = event_picture_blocks_for_days(days);
            const uint64_t bytes = thumb_file_bytes(blocks);
            if(disk_free < r_thumb_maker::room_needed(bytes, disk_size))
            {
                st.retry_at_ms = now + RECHECK_MS;
                R_LOG_WARNING("event pictures: camera %s: no file made: it needs %llu MB and the disk has %llu MB free, of which "
                              "%llu MB are kept clear; its event pictures are decoded from the recording, and this is looked at "
                              "again in a day",
                              camera_id.c_str(), (unsigned long long)(bytes >> 20), (unsigned long long)(disk_free >> 20),
                              (unsigned long long)((r_thumb_maker::room_needed(bytes, disk_size) - bytes) >> 20));
                return false;
            }
            // A catalog or a catalog's journal left under this name would be read as the new file's.
            thumb_remove_files(st.path);
            r_thumb_storage_file::allocate(st.path, blocks);
            R_LOG_INFO("event pictures: camera %s: a file for %.0f days of pictures, %llu MB%s", camera_id.c_str(),
                       event_picture_days(days), (unsigned long long)(bytes >> 20),
                       known ? "" : " (how many days its recording holds isn't known yet: the most there is room for, up to 14)");
        }
        st.file = make_unique<r_thumb_storage_file>(st.path);
    }
    catch(const exception& e)
    {
        st.file.reset();
        st.retry_at_ms = now + RETRY_AFTER_MS;
        R_LOG_WARNING("event pictures: camera %s: its file couldn't be opened (%s); looked at again in %d minutes", camera_id.c_str(),
                      e.what(), (int)(RETRY_AFTER_MS / 60000));
        return false;
    }
    return true;
}

void r_event_picture_keeper::_resize(camera_state& st, const string& camera_id, int64_t now)
{
    if(st.measure_since_ms < 0 || now - st.measure_since_ms < MEASURE_MS)
        return;
    const double measured_days = (double)(now - st.measure_since_ms) / 86400000.0;
    const double bytes_a_day = (double)st.measured_bytes / measured_days;
    st.measure_since_ms = now;
    st.measured_bytes = 0;

    const double days = _deps.days ? _deps.days(camera_id) : 0.0;
    const uint32_t blocks = thumb_blocks_of_file(st.path);
    const uint32_t want = right_blocks(blocks, bytes_a_day, days);
    if(want == 0)
        return;
    const uint64_t bytes = thumb_file_bytes(want);
    const uint64_t old_bytes = thumb_bytes_on_disk(st.path);
    uint64_t disk_size = 0, disk_free = 0;
    _deps.disk(st.path, disk_size, disk_free);
    if(disk_free + old_bytes < r_thumb_maker::room_needed(bytes, disk_size))
    {
        R_LOG_INFO("event pictures: camera %s: its file stays at %llu MB: %llu MB would fit what it writes, and the disk hasn't the room",
                   camera_id.c_str(), (unsigned long long)(old_bytes >> 20), (unsigned long long)(bytes >> 20));
        return;
    }
    st.file.reset();
    try
    {
        if(!thumb_remove_files(st.path))
            R_THROW(("the old file couldn't be deleted"));
        r_thumb_storage_file::allocate(st.path, want);
        st.file = make_unique<r_thumb_storage_file>(st.path);
        R_LOG_INFO("event pictures: camera %s: its file made again at %llu MB (it was %llu MB) for the %.0f MB a day it writes; "
                   "the pictures it held are decoded from the recording when asked for",
                   camera_id.c_str(), (unsigned long long)(bytes >> 20), (unsigned long long)(old_bytes >> 20),
                   bytes_a_day / (1024.0 * 1024.0));
    }
    catch(const exception& e)
    {
        st.file.reset();
        st.retry_at_ms = now + RETRY_AFTER_MS;
        R_LOG_WARNING("event pictures: camera %s: its file couldn't be made again (%s); looked at again in %d minutes", camera_id.c_str(),
                      e.what(), (int)(RETRY_AFTER_MS / 60000));
    }
}
