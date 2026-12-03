#include "r_vss/r_thumb_maker.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_file.h"
#include <chrono>
#include <set>

using namespace r_vss;
using namespace r_storage;
using namespace r_utils;
using namespace std;

r_thumb_maker::r_thumb_maker(r_thumb_maker_deps deps) :
    _deps(std::move(deps))
{
}

r_thumb_maker::~r_thumb_maker() noexcept
{
    try { stop(); } catch(...) {}
}

uint64_t r_thumb_maker::room_needed(uint64_t strip_bytes, uint64_t disk_size)
{
    const uint64_t share = disk_size / MARGIN_SHARE;
    return strip_bytes + (share > MARGIN_MIN_BYTES ? share : MARGIN_MIN_BYTES);
}

void r_thumb_maker::start()
{
    {
        lock_guard<mutex> g(_lock);
        if(_running)
            return;
        _running = true;
    }
    _thread = thread(&r_thumb_maker::_loop, this);
}

void r_thumb_maker::stop()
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
}

void r_thumb_maker::_loop()
{
    for(;;)
    {
        {
            unique_lock<mutex> g(_lock);
            if(_cv.wait_for(g, chrono::milliseconds(TICK_MS), [this]() { return !_running; }))
                return;
        }
        try
        {
            run_once();
        }
        catch(const exception& e)
        {
            R_LOG_ERROR("thumbnail strips: a pass failed: %s", e.what());
        }
        catch(...)
        {
            R_LOG_ERROR("thumbnail strips: a pass failed");
        }
    }
}

size_t r_thumb_maker::run_once()
{
    const int64_t now = _deps.now_ms();
    size_t written = 0;
    set<string> recording;

    for(const auto& cam : _deps.cameras())
    {
        recording.insert(cam.camera_id);
        auto& st = _cameras[cam.camera_id];
        const auto thumb_path = thumb_file_path(cam.record_file_path);
        if(st.thumb_path != thumb_path)
        {
            // A new camera, or its recording moved: its strip is beside the recording.
            st.file.reset();
            st.thumb_path = thumb_path;
        }
        if(now < st.retry_at_ms)
            continue;

        try
        {
            if(st.last_try_ms >= 0 && now - st.last_try_ms < INTERVAL_MS)
                continue;
            st.last_try_ms = now;

            auto kf = _deps.key_frame(cam.camera_id);
            if(kf.is_null() || kf.value().data.empty())
                continue;
            // Its files were deleted under it (the camera's recordings were cleared, or its retention changed): the open
            // strip is one nobody can read any more. A new one.
            if(st.file && !r_fs::file_exists(thumb_path))
                st.file.reset();
            if(!st.file && !r_fs::file_exists(thumb_path))
            {
                // No strip yet: one the size of the recording's days, whole, if the disk keeps its margin after it.
                const double days = _deps.retention_days ? _deps.retention_days(cam.camera_id) : 0.0;
                if(!(days > 0.0))
                    continue;   // not known yet (no bitrate measured): at the next look
                const uint32_t blocks = thumb_blocks_for_days(days);
                const uint64_t bytes = thumb_file_bytes(blocks);
                uint64_t disk_size = 0, disk_free = 0;
                _deps.disk(thumb_path, disk_size, disk_free);
                if(disk_free < room_needed(bytes, disk_size))
                {
                    st.retry_at_ms = now + RECHECK_MS;
                    R_LOG_WARNING("thumbnail strips: camera %s: no strip made: it needs %llu MB and the disk has %llu MB free, of which %llu MB "
                                  "are kept clear; its thumbnails are read from the recording, and this is looked at again in a day",
                                  cam.camera_id.c_str(), (unsigned long long)(bytes >> 20), (unsigned long long)(disk_free >> 20),
                                  (unsigned long long)((room_needed(bytes, disk_size) - bytes) >> 20));
                    continue;
                }
                r_thumb_storage_file::allocate(thumb_path, blocks);
                R_LOG_INFO("thumbnail strips: camera %s: a strip for %.1f days of pictures, %llu MB", cam.camera_id.c_str(),
                           (double)blocks * THUMB_BLOCK_SIZE / THUMB_BUDGET_BYTES * THUMB_INTERVAL_S / 86400.0, (unsigned long long)(bytes >> 20));
            }
            if(!st.file)
                st.file = make_unique<r_thumb_storage_file>(thumb_path);
            // The same key frame as last time (a camera that sends one rarely, or one that stopped): nothing new to keep.
            if(kf.value().ts <= st.file->last_ts())
                continue;
            auto jpeg = _deps.jpeg(kf.value());
            if(jpeg.empty())
                continue;
            if(st.file->write(kf.value().ts, jpeg.data(), jpeg.size()))
                ++written;
        }
        catch(const exception& e)
        {
            // A full disk, a strip that can't be opened: this camera waits, the others go on.
            st.file.reset();
            st.retry_at_ms = now + RETRY_AFTER_MS;
            R_LOG_WARNING("thumbnail strips: camera %s: %s; trying again in %lld min", cam.camera_id.c_str(), e.what(),
                          (long long)(RETRY_AFTER_MS / 60000));
        }
    }

    // A camera that stopped recording (removed, disabled): its strip is closed.
    for(auto it = _cameras.begin(); it != _cameras.end();)
        it = recording.count(it->first) ? next(it) : _cameras.erase(it);

    return written;
}
