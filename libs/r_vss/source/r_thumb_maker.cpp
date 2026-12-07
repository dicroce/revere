#include "r_vss/r_thumb_maker.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_file.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_string_utils.h"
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

uint64_t r_thumb_maker::room_needed(uint64_t strip_bytes)
{
    return strip_bytes + MARGIN_BYTES;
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

double r_thumb_maker::strip_days(bool filled, double span_days, uint64_t file_bytes, double mean_bps, int64_t sampled_ms, int64_t samples)
{
    if(!(span_days > 0.0))
        span_days = 0.0;
    // Writing over its oldest video: what it holds is what it will hold.
    if(filled)
        return span_days > 0.0 ? span_days : 0.0;
    // Not filled yet: the file's size over a bitrate measured long enough to mean something.
    if(sampled_ms < SAMPLE_MS || samples < SAMPLES_MIN || !(mean_bps > 0.0) || file_bytes == 0)
        return 0.0;
    double days = (double)file_bytes / mean_bps / 86400.0;
    if(days > ESTIMATE_MAX_DAYS)
        days = ESTIMATE_MAX_DAYS;
    return days > span_days ? days : span_days;
}

bool r_thumb_maker::wrong_size(uint32_t strip_blocks, double span_days)
{
    if(strip_blocks == 0 || !(span_days > 0.0))
        return false;
    const double right = (double)thumb_blocks_for_days(span_days);
    const double has = (double)strip_blocks;
    return has * RESIZE_FACTOR < right || has > right * RESIZE_FACTOR;
}

string r_thumb_maker::making_path(const string& thumb_path)
{
    return thumb_path + ".new";
}

void r_thumb_maker::_keep_samples(const string& camera_id, const camera_state& st, int64_t now)
{
    if(st.samples <= 0)
        return;
    kept_samples k;
    k.bps_sum = st.bps_sum;
    k.samples = st.samples;
    k.first_ms = st.sample_first_ms;
    k.at_ms = now;
    _kept[camera_id] = k;
}

void r_thumb_maker::release(const string& camera_id)
{
    const int64_t now = _deps.now_ms();
    lock_guard<mutex> g(_state_lock);
    auto it = _cameras.find(camera_id);
    if(it != _cameras.end())
    {
        _keep_samples(camera_id, it->second, now);
        _cameras.erase(it);   // closes its strip
    }
    _let_go.insert(camera_id);
}

bool r_thumb_maker::has_open(const string& camera_id)
{
    lock_guard<mutex> g(_state_lock);
    auto it = _cameras.find(camera_id);
    return it != _cameras.end() && it->second.file != nullptr;
}

double r_thumb_maker::recording_days(const string& camera_id)
{
    lock_guard<mutex> g(_state_lock);
    auto it = _cameras.find(camera_id);
    return it != _cameras.end() && it->second.filled ? it->second.span_days : 0.0;
}

void r_thumb_maker::_watch(camera_state& st, const string& camera_id, int64_t now)
{
    if(now < st.watch_at_ms || !_deps.recording)
        return;
    st.watch_at_ms = now + (now - st.since_ms < WATCH_CLOSELY_MS ? WATCH_MS : SETTLED_WATCH_MS);
    const auto rec = _deps.recording(camera_id);
    st.file_bytes = rec.file_bytes;
    if(rec.oldest_ms <= 0 || rec.newest_ms < rec.oldest_ms)
        return;
    st.span_days = (double)(rec.newest_ms - rec.oldest_ms) / 86400000.0;
    if(st.first_oldest_ms == 0)
        st.first_oldest_ms = rec.oldest_ms;
    else if(rec.oldest_ms > st.first_oldest_ms)
        st.filled = true;
}

bool r_thumb_maker::_make(camera_state& st, const string& camera_id, int64_t now)
{
    const uint32_t blocks = thumb_blocks_for_days(STARTER_DAYS);
    const uint64_t bytes = thumb_file_bytes(blocks);
    uint64_t disk_size = 0, disk_free = 0;
    _deps.disk(st.thumb_path, disk_size, disk_free);
    if(disk_free < room_needed(bytes))
    {
        st.retry_at_ms = now + RECHECK_MS;
        R_LOG_WARNING("thumbnail strips: camera %s: no strip made: it needs %llu MB and the disk has %llu MB free, of which %llu MB "
                      "are kept clear; its thumbnails are read from the recording, and this is looked at again in a day",
                      camera_id.c_str(), (unsigned long long)(bytes >> 20), (unsigned long long)(disk_free >> 20),
                      (unsigned long long)(MARGIN_BYTES >> 20));
        return false;
    }
    // What a strip being made again left when the recorder stopped in the middle of that: the file under its other
    // name, and a catalog or a catalog's journal that had the strip's name before the strip did. (Allocating replaces
    // a catalog it finds, but not a journal, which the new catalog would then be read with.)
    thumb_remove_files(making_path(st.thumb_path));
    thumb_remove_files(st.thumb_path);
    r_thumb_storage_file::allocate(st.thumb_path, blocks);
    R_LOG_INFO("thumbnail strips: camera %s: a strip for %.0f day of pictures to start with, %llu MB", camera_id.c_str(), STARTER_DAYS,
               (unsigned long long)(bytes >> 20));
    return true;
}

void r_thumb_maker::_note_kept(camera_state& st, const string& camera_id, int64_t now, const string& why)
{
    if(why.empty())
    {
        if(st.stalled)
        {
            R_LOG_INFO("thumbnail strips: camera %s: keeps pictures again, after %lld s without",
                       camera_id.c_str(), (long long)((now - st.kept_at_ms) / 1000));
            if(_deps.on_stall)
                _deps.on_stall(camera_id, string());
        }
        st.kept_at_ms = now;
        st.keys_moved = false;
        st.why_not.clear();
        st.stalled = false;
        return;
    }
    if(st.kept_at_ms < 0)
        st.kept_at_ms = now;
    st.why_not = why;
    if(!st.stalled && st.keys_moved && now - st.kept_at_ms >= STALL_MS)
    {
        st.stalled = true;
        R_LOG_WARNING("thumbnail strips: camera %s: no picture kept for %lld s while its stream goes on: %s",
                      camera_id.c_str(), (long long)((now - st.kept_at_ms) / 1000), why.c_str());
        if(_deps.on_stall)
            _deps.on_stall(camera_id, why);
    }
}

bool r_thumb_maker::_resize_begin(camera_state& st, const string& camera_id, int64_t now, int64_t upto_ms, remake& plan)
{
    if(now < st.resize_at_ms)
        return false;
    const double mean = st.samples > 0 ? st.bps_sum / (double)st.samples : 0.0;
    const double days = strip_days(st.filled, st.span_days, st.file_bytes, mean, st.sample_first_ms < 0 ? 0 : now - st.sample_first_ms, st.samples);
    if(!(days > 0.0))
        return false;   // can't be said yet
    const uint32_t has = thumb_blocks_of_file(st.thumb_path);
    // An estimate sizes a strip once, from its starting size: after that only the recording's real span moves it.
    const bool may = st.filled || has == thumb_blocks_for_days(STARTER_DAYS);
    if(!may || !wrong_size(has, days))
    {
        st.resize_at_ms = now + WATCH_MS;
        return false;
    }
    st.resize_at_ms = now + RECHECK_MS;
    plan.days = days;
    plan.blocks = thumb_blocks_for_days(days);
    plan.bytes = thumb_file_bytes(plan.blocks);
    plan.old_bytes = thumb_file_bytes(has);
    uint64_t disk_size = 0, disk_free = 0;
    _deps.disk(st.thumb_path, disk_size, disk_free);
    // The old strip's room comes back first.
    if(disk_free + plan.old_bytes < room_needed(plan.bytes))
    {
        R_LOG_WARNING("thumbnail strips: camera %s: its strip holds %llu MB and its recording's %.1f days need %llu MB, which the disk "
                      "has no room for; it stays as it is, and this is looked at again in a day",
                      camera_id.c_str(), (unsigned long long)(plan.old_bytes >> 20), days, (unsigned long long)(plan.bytes >> 20));
        return false;
    }
    // Its newest pictures go over into the new one.
    plan.carried = read_thumbnails(st.thumb_path, upto_ms - (int64_t)CARRY_MAX * INTERVAL_MS, upto_ms, 0, CARRY_MAX);
    st.file.reset();
    if(!thumb_remove_files(st.thumb_path))
    {
        R_LOG_WARNING("thumbnail strips: camera %s: its strip couldn't be deleted to be made again at %llu MB; looked at again in a day",
                      camera_id.c_str(), (unsigned long long)(plan.bytes >> 20));
        return false;
    }
    return true;
}

string r_thumb_maker::_resize_allocate(const string& camera_id, const string& thumb_path, const remake& plan)
{
    try
    {
        if(_deps.on_making)
            _deps.on_making(camera_id);
        const auto making = making_path(thumb_path);
        if(!thumb_remove_files(making))
            return "what an earlier try left couldn't be deleted";
        r_thumb_storage_file::allocate(making, plan.blocks);
        return string();
    }
    catch(const exception& e)
    {
        return e.what();
    }
}

void r_thumb_maker::_resize_finish(camera_state& st, const string& camera_id, const remake& plan)
{
    if(!thumb_rename_files(making_path(st.thumb_path), st.thumb_path))
        R_THROW(("its new strip couldn't be given its name"));
    st.file = make_unique<r_thumb_storage_file>(st.thumb_path);
    size_t kept = 0;
    for(const auto& p : plan.carried)
        if(st.file->write(p.ts_ms, p.image.data(), p.image.size()))
            ++kept;
    R_LOG_INFO("thumbnail strips: camera %s: %s %.1f days; its strip is made again, %llu MB in place of %llu MB, with its newest %llu pictures",
               camera_id.c_str(), st.filled ? "its recording has filled and holds" : "by its bitrate its recording will hold about", plan.days,
               (unsigned long long)(plan.bytes >> 20), (unsigned long long)(plan.old_bytes >> 20), (unsigned long long)kept);
}

void r_thumb_maker::_drop_carry(camera_state& st)
{
    vector<r_thumbnail>().swap(st.carry);
}

size_t r_thumb_maker::run_once()
{
    const int64_t now = _deps.now_ms();
    size_t written = 0;
    set<string> recording;

    // Before the list is taken: a camera released from here on is in _let_go for all of this pass, and one released
    // before this had already left the recorder's list (or is recording again, and is picked up afresh).
    {
        lock_guard<mutex> g(_state_lock);
        _let_go.clear();
    }

    for(const auto& cam : _deps.cameras())
    {
        recording.insert(cam.camera_id);
        // One camera's work at a time under the lock: a release waits for that much and no more.
        unique_lock<mutex> g(_state_lock);
        if(_let_go.count(cam.camera_id))
            continue;
        auto& st = _cameras[cam.camera_id];
        const auto thumb_path = thumb_file_path(cam.record_file_path);
        if(st.thumb_path != thumb_path)
        {
            // A new camera, or its recording moved: its strip is beside the recording, and nothing is known of it.
            st = camera_state();
            st.thumb_path = thumb_path;
        }
        if(st.since_ms < 0)
        {
            st.since_ms = now;
            // A stream's first seconds (a key frame, and a window that isn't full yet) aren't sampled.
            st.sample_at_ms = now + SAMPLE_EVERY_MS;
            // Back after its stream stopped a little while ago: its samples go on from where they were.
            auto k = _kept.find(cam.camera_id);
            if(k != _kept.end())
            {
                if(now - k->second.at_ms <= SAMPLES_KEEP_MS)
                {
                    st.bps_sum = k->second.bps_sum;
                    st.samples = k->second.samples;
                    // The time it was away isn't time it was sampled.
                    st.sample_first_ms = k->second.first_ms + (now - k->second.at_ms);
                }
                _kept.erase(k);
            }
        }

        // The stream's bitrate, every look that is due: the mean over a long while sizes a new camera's strip.
        if(_deps.bitrate && now >= st.sample_at_ms)
        {
            st.sample_at_ms = now + SAMPLE_EVERY_MS;
            const int64_t bps = _deps.bitrate(cam.camera_id);
            if(bps > 0)
            {
                if(st.sample_first_ms < 0)
                    st.sample_first_ms = now;
                st.bps_sum += (double)bps;
                ++st.samples;
            }
        }

        if(now < st.retry_at_ms)
            continue;

        bool opening = false;
        try
        {
            if(st.last_try_ms >= 0 && now - st.last_try_ms < INTERVAL_MS)
                continue;
            // A camera's first picture is made at its first look. Its later ones are every INTERVAL_MS from a tick of
            // its own, each new camera the next one's: cameras that start together (all of them, at a restart) would
            // otherwise be decoded together every time, one burst of work instead of a steady little.
            if(st.last_try_ms < 0)
                st.last_try_ms = now - (int64_t)(_spread++ % (size_t)(INTERVAL_MS / TICK_MS)) * TICK_MS;
            else
                st.last_try_ms = now;

            auto kf = _deps.key_frame(cam.camera_id);
            if(kf.is_null() || kf.value().data.empty())
                continue;
            // Its files were deleted under it: the open strip is one nobody can read any more. A new one.
            if(st.file && !r_fs::file_exists(thumb_path))
                st.file.reset();
            _watch(st, cam.camera_id, now);
            // No strip yet: one at its starting size, whole, if the disk keeps its margin after it.
            bool made = false;
            if(!r_fs::file_exists(thumb_path))
            {
                if(!_make(st, cam.camera_id, now))
                {
                    _drop_carry(st);
                    continue;
                }
                made = true;
            }
            if(!st.file)
            {
                opening = true;
                st.file = make_unique<r_thumb_storage_file>(thumb_path);
                opening = false;
                st.open_failures = 0;
            }
            if(!st.carry.empty())
            {
                // Pictures of the strip that was deleted to be made again, which then couldn't be: into this new one,
                // which is empty. (Any other strip found here isn't one they belong in.)
                const auto carry = std::move(st.carry);
                _drop_carry(st);
                size_t kept = 0;
                if(made)
                    for(const auto& p : carry)
                        if(st.file->write(p.ts_ms, p.image.data(), p.image.size()))
                            ++kept;
                if(made)
                    R_LOG_INFO("thumbnail strips: camera %s: its new strip has the newest %llu pictures of the one before",
                               cam.camera_id.c_str(), (unsigned long long)kept);
            }
            // The wrong size for what is now known of its recording: made again at the right one.
            remake plan;
            if(_resize_begin(st, cam.camera_id, now, kf.value().ts, plan))
            {
                // Its old strip is closed and gone. Allocating the new one takes the time, so the lock isn't held for
                // it: a release meanwhile returns at once, and the file being made is nobody's but the maker's.
                g.unlock();
                const string why_not = _resize_allocate(cam.camera_id, thumb_path, plan);
                g.lock();
                if(_cameras.find(cam.camera_id) == _cameras.end())
                {
                    // Released meanwhile: its files are the releaser's business now, and `st` is no more.
                    g.unlock();
                    thumb_remove_files(making_path(thumb_path));
                    continue;
                }
                if(!why_not.empty())
                {
                    // The old strip is gone and the new one isn't to be had: the camera starts a new strip when it is
                    // next tried, and the pictures read from the old one wait for that.
                    thumb_remove_files(making_path(thumb_path));
                    st.carry = std::move(plan.carried);
                    R_THROW(("its strip couldn't be made again at its new size (%s)", why_not.c_str()));
                }
                try
                {
                    _resize_finish(st, cam.camera_id, plan);
                }
                catch(...)
                {
                    st.carry = std::move(plan.carried);
                    throw;
                }
            }
            // Whether the stream is still bringing key frames, for a strip that keeps none of them (STALL_MS).
            if(kf.value().ts != st.looked_key_ts)
            {
                if(st.looked_key_ts != 0)
                    st.keys_moved = true;
                st.looked_key_ts = kf.value().ts;
            }
            // The same key frame as last time (a camera that sends one rarely, or one that stopped): nothing new to keep.
            if(kf.value().ts <= st.file->last_ts())
            {
                _note_kept(st, cam.camera_id, now, r_string_utils::format("its key frame is no newer than the strip's newest picture (%lld ms, newest %lld ms)",
                                                                     (long long)kf.value().ts, (long long)st.file->last_ts()));
                continue;
            }
            auto image = _deps.encode(kf.value());
            if(image.empty())
            {
                _note_kept(st, cam.camera_id, now, "its key frame couldn't be made into a picture");
                continue;
            }
            string why;
            if(st.file->write(kf.value().ts, image.data(), image.size(), &why))
            {
                ++written;
                _note_kept(st, cam.camera_id, now, string());
            }
            else
                _note_kept(st, cam.camera_id, now, why);
        }
        catch(const exception& e)
        {
            // A full disk, a strip that can't be opened: this camera waits, the others go on.
            st.file.reset();
            st.retry_at_ms = now + RETRY_AFTER_MS;
            if(opening && ++st.open_failures >= OPEN_FAILURES_MAX)
            {
                // A file left broken (power lost as it was made) never opens: it is deleted, and made again when the
                // camera is next looked at.
                st.open_failures = 0;
                const bool gone = thumb_remove_files(thumb_path);
                R_LOG_WARNING("thumbnail strips: camera %s: its strip couldn't be opened %d times running (%s); %s",
                              cam.camera_id.c_str(), OPEN_FAILURES_MAX, e.what(), gone ? "it is deleted and will be made again" : "and it couldn't be deleted");
            }
            else
                R_LOG_WARNING("thumbnail strips: camera %s: %s; trying again in %lld min", cam.camera_id.c_str(), e.what(),
                              (long long)(RETRY_AFTER_MS / 60000));
        }
    }

    // A camera that stopped recording (removed, disabled): its strip is closed.
    {
        lock_guard<mutex> g(_state_lock);
        for(auto it = _cameras.begin(); it != _cameras.end();)
        {
            if(recording.count(it->first))
            {
                ++it;
                continue;
            }
            _keep_samples(it->first, it->second, now);
            it = _cameras.erase(it);
        }
        for(auto it = _kept.begin(); it != _kept.end();)
            it = now - it->second.at_ms > SAMPLES_KEEP_MS ? _kept.erase(it) : next(it);
    }

    return written;
}
