#include "r_vss/r_talk_manager.h"
#include "r_vss/r_backchannel.h"
#include "r_vss/r_talk_audio.h"
#include "r_vss/r_talk_stats.h"
#include "r_vss/r_talk_pacer.h"
#include "r_vss/r_system_plugin.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_md5.h"
#include <algorithm>
#include <chrono>
#include <deque>

using namespace std;
using namespace r_utils;
using namespace r_vss;

namespace
{

uint64_t now_ms()
{
    return (uint64_t)chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now().time_since_epoch()).count();
}

// How often a talk's stats are logged while its backchannel is open (and once more when it ends).
const uint64_t STATS_EVERY_MS = 5000;

// How long close() and stop() let a talk tear its backchannel down before interrupting it: a little over
// r_backchannel::stop()'s 1 s wait for the TEARDOWN's answer.
const uint64_t FINISH_GRACE_MS = 1500;

string secret_hash(const string& s)
{
    r_md5 h;
    h.update((const uint8_t*)s.data(), s.size());
    h.finalize();
    return h.get_as_string();
}

// What a camera's talk capability was found for: asked again when any of it changes (another address, login, model or
// firmware: re-interrogated, moved, swapped or updated). Not its kind: a speaker is the hardware's. The password only
// as a hash; stored encrypted all the same (r_devices), as it's made of the login.
string capability_key(const r_disco::r_camera& c)
{
    return (c.rtsp_url.is_null() ? string() : c.rtsp_url.value()) + "|" +
           (c.rtsp_username.is_null() ? string() : c.rtsp_username.value()) + "|" +
           (c.rtsp_password.is_null() ? string() : secret_hash(c.rtsp_password.value())) + "|" +
           (c.model.is_null() ? string() : c.model.value()) + "|" +
           (c.firmware_version.is_null() ? string() : c.firmware_version.value());
}

struct packet
{
    string codec;
    int rate {0};
    vector<uint8_t> data;
    uint64_t queued_ms {0};     // when it was pushed: how long it waited shows how far the talk is behind
};

}

struct r_talk_manager::talk
{
    uint64_t id {0};
    string camera_id;
    string url, user, password;
    string key;                 // capability_key() of the camera at open(): a backchannel opens only while it's the same
    r_talk_manager::camera_lookup lookup;
    r_talk_manager::options opts;

    mutable mutex lock;
    condition_variable cond;
    deque<packet> queue;
    bool closing {false};
    int ended {0};              // 0, or the R_TALK_ENDED_* reason
    bool open {false};          // backchannel open now
    int sessions {0};
    r_backchannel* active {nullptr};    // the backchannel now, for close() to interrupt
    bool opening {false};               // active is still in DESCRIBE, SETUP or PLAY
    bool finished {false};              // run() is done
    condition_variable done;
    thread worker;

    // Set when the camera answered without a backchannel: the manager marks it unable.
    bool no_backchannel {false};

    r_talk_stats stats;         // under lock

    void run();
    void end(int reason)
    {
        lock_guard<mutex> g(lock);
        if(!ended)
            ended = reason;
    }
};

void r_talk_manager::talk::run()
{
    const uint64_t started = now_ms();
    uint64_t last_audio = 0, last_keep_alive = 0, last_sent = 0, last_stats = 0;
    bool heard = false;     // any audio in this talk yet
    auto log_stats = [&](bool of_total) {
        string line;
        {
            lock_guard<mutex> g(lock);
            line = stats.line(of_total);
        }
        R_LOG_INFO("talk[%s]: talk %llu %s: %s", camera_id.c_str(), (unsigned long long)id, of_total ? "in all" : "last 5 s", line.c_str());
    };
    unique_ptr<r_backchannel> bc;
    unique_ptr<r_talk_encoder> enc;
    // Paces what goes to the camera: one payload every packet time (r_talk_pacer).
    unique_ptr<r_talk_pacer> pacer;
    uint32_t rate = 8000;
    // close() interrupts the backchannel: what that throws isn't the camera's doing.
    auto is_closing = [&]() {
        lock_guard<mutex> g(lock);
        return closing;
    };

    auto close_backchannel = [&]() {
        if(bc)
        {
            // Still interruptible while it tears down, then out of close()'s reach before it's freed.
            bc->stop();
            {
                lock_guard<mutex> g(lock);
                active = nullptr;
                opening = false;
                open = false;
            }
            bc.reset();
            enc.reset();
            pacer.reset();
        }
    };

    // Opens the backchannel, to the camera as it is now: false when the talk is over (the camera can't be reached, has
    // no backchannel, or is gone, moved or given another login since the talk opened: what's at the old address may be
    // another device; or the talk was closed meanwhile). At the talk's start, so the first words go out at once
    // rather than waiting on DESCRIBE, SETUP and PLAY (about 0.7 s, more than the pacer holds); and again on audio
    // after it closed idle.
    auto open_backchannel = [&]() -> bool {
        r_nullable<r_disco::r_camera> current;
        try { current = lookup(camera_id); } catch(...) {}
        if(current.is_null() || capability_key(current.value()) != key)
        {
            R_LOG_INFO("talk[%s]: the camera was removed or changed, so the talk ended", camera_id.c_str());
            end(R_TALK_ENDED_CAMERA_UNREACHABLE);
            return false;
        }
        try
        {
            bc = make_unique<r_backchannel>(url, user, password, opts.io_timeout_ms);
            bool closed = false;
            {
                lock_guard<mutex> g(lock);
                active = bc.get();
                opening = true;
                closed = closing;   // close() came before there was anything to interrupt
            }
            if(closed)
                return false;
            auto track = bc->describe();
            if(track.is_null())
            {
                R_LOG_ERROR("talk[%s]: the camera offers no backchannel we can send", camera_id.c_str());
                {
                    lock_guard<mutex> g(lock);
                    no_backchannel = true;
                    if(!ended)
                        ended = R_TALK_ENDED_ERROR;
                }
                return false;
            }
            bc->start(track.value());
            enc = make_unique<r_talk_encoder>(track.value().codec, track.value().rate, track.value().ptime_ms);
            pacer = make_unique<r_talk_pacer>(track.value().ptime_ms);
            rate = (uint32_t)track.value().rate;
            last_keep_alive = now_ms();
            last_sent = 0;
            last_stats = last_keep_alive;
            lock_guard<mutex> g(lock);
            opening = false;
            open = true;
            ++sessions;
        }
        catch(const std::exception& e)
        {
            if(!is_closing())
                R_LOG_ERROR("talk[%s]: couldn't open the backchannel: %s", camera_id.c_str(), e.what());
            close_backchannel();
            end(R_TALK_ENDED_CAMERA_UNREACHABLE);
            return false;
        }
        R_LOG_INFO("talk[%s]: backchannel open", camera_id.c_str());
        return true;
    };

    // While the backchannel is open: false when the camera was removed, may not be contacted (another device has its
    // address) or has another stream address now. A lookup that fails says nothing.
    auto still_there = [&]() {
        try
        {
            auto current = lookup(camera_id);
            return !current.is_null() && !current.value().rtsp_url.is_null() && current.value().rtsp_url.value() == url;
        }
        catch(...) { return true; }
    };

    // At the talk's end: what was still waiting, so its stats add up (in, and the payloads made).
    auto note_left = [&]() {
        lock_guard<mutex> g(lock);
        stats.left(queue.size(), pacer ? pacer->waiting() : 0);
    };

    // Sends what the pacer says is due now. Throws when the camera's connection fails.
    auto send_due = [&]() {
        while(true)
        {
            const auto t = now_ms();
            auto o = pacer->next((int64_t)t);
            if(o.is_null())
                break;
            // A talk spurt's first payload: the RTP clock moves on by the silence since the last one (it has already
            // moved one payload's worth past it), and the marker says a spurt starts.
            if(o.value().spurt_start && last_sent != 0 && t - last_sent > (uint64_t)pacer->ptime_ms())
                bc->skip((uint32_t)((t - last_sent - pacer->ptime_ms()) * rate / 1000));
            const bool marker = o.value().spurt_start || last_sent == 0;
            bc->send(o.value().payload.data(), o.value().payload.size(), (uint32_t)o.value().payload.size(), marker);
            last_sent = t;
            lock_guard<mutex> g(lock);
            stats.sent(now_ms() - t);
        }
    };

    if(!open_backchannel())
    {
        note_left();
        close_backchannel();
        log_stats(true);
        {
            lock_guard<mutex> g(lock);
            finished = true;
        }
        done.notify_all();
        return;
    }
    last_audio = now_ms();
    uint64_t last_check = last_audio;

    while(true)
    {
        deque<packet> batch;
        {
            unique_lock<mutex> g(lock);
            // Awake for the next payload that's due, at most 200 ms apart.
            int64_t wake_ms = 200;
            if(pacer)
            {
                auto due = pacer->ms_until_due((int64_t)now_ms());
                if(due >= 0)
                    wake_ms = min<int64_t>(wake_ms, due);
            }
            cond.wait_for(g, chrono::milliseconds(wake_ms), [&]() { return closing || !queue.empty(); });
            if(closing || ended)
                break;
            batch.swap(queue);
            const auto taken_at = now_ms();
            for(auto& p : batch)
                stats.taken(taken_at - p.queued_ms);
        }

        auto now = now_ms();
        if(now - started >= opts.max_talk_ms)
        {
            R_LOG_INFO("talk[%s]: the talk reached its %llu s cap", camera_id.c_str(), (unsigned long long)(opts.max_talk_ms / 1000));
            end(R_TALK_ENDED_CAP);
            break;
        }

        if(bc && now - last_check >= opts.camera_check_ms)
        {
            last_check = now;
            if(!still_there())
            {
                R_LOG_INFO("talk[%s]: the camera was removed, moved or is held, so the talk ended", camera_id.c_str());
                // Closed without a TEARDOWN: nothing more goes to that address.
                bc->interrupt();
                end(R_TALK_ENDED_CAMERA_UNREACHABLE);
                break;
            }
        }

        if(!batch.empty())
        {
            last_audio = now;
            heard = true;
            // The first audio since the backchannel closed: open it again.
            if(!bc && !open_backchannel())
                break;

            try
            {
                for(auto& p : batch)
                {
                    if(!enc->push(p.codec, p.rate, p.data.data(), p.data.size()))
                    {
                        lock_guard<mutex> g(lock);
                        stats.undecodable();
                    }
                    for(auto& payload : enc->take())
                    {
                        auto trimmed = pacer->push(std::move(payload), (int64_t)now_ms());
                        lock_guard<mutex> g(lock);
                        stats.made(1);
                        if(trimmed)
                            stats.trimmed(trimmed);
                    }
                }
            }
            catch(const std::exception& e)
            {
                if(!is_closing())
                    R_LOG_ERROR("talk[%s]: lost the backchannel: %s", camera_id.c_str(), e.what());
                close_backchannel();
                end(R_TALK_ENDED_CAMERA_UNREACHABLE);
                break;
            }
        }

        // What is due goes out on the pacer's clock, whether audio came this time or not.
        if(bc && pacer)
        {
            try
            {
                send_due();
            }
            catch(const std::exception& e)
            {
                if(!is_closing())
                    R_LOG_ERROR("talk[%s]: lost the backchannel: %s", camera_id.c_str(), e.what());
                close_backchannel();
                end(R_TALK_ENDED_CAMERA_UNREACHABLE);
                break;
            }
        }

        now = now_ms();
        if(bc && now - last_stats >= STATS_EVERY_MS)
        {
            log_stats(false);
            last_stats = now;
        }
        const uint64_t idle_close = heard ? opts.idle_close_ms : min(opts.first_idle_close_ms, opts.idle_close_ms);
        if(bc && now - last_audio >= idle_close)
        {
            R_LOG_INFO("talk[%s]: no audio for %llu s, backchannel closed", camera_id.c_str(), (unsigned long long)(idle_close / 1000));
            close_backchannel();
        }
        else if(bc && now - last_keep_alive >= (uint64_t)bc->session_timeout_s() * 1000 / 2)
        {
            try
            {
                bc->keep_alive();
                last_keep_alive = now;
            }
            catch(const std::exception& e)
            {
                if(!is_closing())
                    R_LOG_ERROR("talk[%s]: lost the backchannel: %s", camera_id.c_str(), e.what());
                close_backchannel();
                end(R_TALK_ENDED_CAMERA_UNREACHABLE);
                break;
            }
        }
    }
    note_left();
    close_backchannel();
    log_stats(true);
    {
        lock_guard<mutex> g(lock);
        finished = true;
    }
    done.notify_all();
}

r_talk_manager::r_talk_manager(camera_lookup lookup, camera_list list) :
    r_talk_manager(std::move(lookup), std::move(list), options())
{
}

r_talk_manager::r_talk_manager(camera_lookup lookup, camera_list list, const options& opts) :
    _lookup(std::move(lookup)),
    _list(std::move(list)),
    _opts(opts)
{
}

void r_talk_manager::set_store(capability_load load, capability_save save)
{
    lock_guard<mutex> pass(_probe_lock);
    _load = std::move(load);
    _save = std::move(save);
    _stored_loaded = false;
}

r_talk_manager::~r_talk_manager() noexcept
{
    stop();
}

void r_talk_manager::start()
{
    lock_guard<mutex> g(_lock);
    if(_running)
        return;
    _running = true;
    _probe_thread = thread(&r_talk_manager::_probe_entry, this);
}

void r_talk_manager::stop() noexcept
{
    {
        lock_guard<mutex> g(_lock);
        _running = false;
        _stopping = true;
        if(_probing)
            _probing->interrupt();
    }
    _probe_cond.notify_all();
    if(_probe_thread.joinable())
        _probe_thread.join();
    // All asked at once, then waited for together: stopping takes about as long as the slowest talk, not their sum.
    vector<shared_ptr<talk>> ending;
    {
        lock_guard<mutex> g(_lock);
        for(auto& t : _talks)
            ending.push_back(t.second);
        _talks.clear();
        _talk_by_camera.clear();
    }
    for(auto& t : ending)
        _ask_to_finish(*t);
    auto deadline = chrono::steady_clock::now() + chrono::milliseconds(FINISH_GRACE_MS);
    for(auto& t : ending)
    {
        _wait_finished(*t, deadline);
        R_LOG_INFO("talk[%s]: talk %llu closed", t->camera_id.c_str(), (unsigned long long)t->id);
    }
}

void r_talk_manager::_probe_entry()
{
    while(true)
    {
        _probe_once();
        unique_lock<mutex> g(_lock);
        _probe_cond.wait_for(g, chrono::milliseconds(_opts.probe_every_ms), [this]() { return !_running; });
        if(!_running)
            return;
    }
}

void r_talk_manager::probe_now()
{
    _probe_once();
}

void r_talk_manager::_probe_once()
{
    lock_guard<mutex> pass(_probe_lock);
    vector<r_disco::r_camera> cameras;
    try
    {
        cameras = _list();
    }
    catch(const std::exception& e)
    {
        R_LOG_ERROR("talk: couldn't list cameras: %s", e.what());
        return;
    }

    // What was found when each camera was paired, read once (a restart reads it again, and asks nothing it answers).
    if(!_stored_loaded && _load)
    {
        try
        {
            _stored = _load();
            _stored_loaded = true;
        }
        catch(const std::exception& e)
        {
            R_LOG_ERROR("talk: couldn't read the cameras' stored capabilities: %s", e.what());
        }
    }

    map<string, bool> seen;
    for(auto& c : cameras)
    {
        seen[c.id] = true;
        auto key = capability_key(c);
        capability cap;
        {
            lock_guard<mutex> g(_lock);
            if(_stopping)
                return;
            auto found = _capable.find(c.id);
            if(found != _capable.end())
                cap = found->second;
        }
        bool doorbell = r_disco::camera_kind(c) == "doorbell";
        if(c.rtsp_url.is_null() || c.rtsp_url.value().empty())
        {
            lock_guard<mutex> g(_lock);
            _capable[c.id] = {key, 0, 0};
            continue;
        }
        // Known: a clean answer, or one that didn't answer and isn't due to be asked again yet.
        bool known = cap.key == key && (cap.retry_at_ms != 0 ? now_ms() < cap.retry_at_ms : cap.can >= 0);
        if(known)
            continue;

        // Found when it was paired, for the camera as it is now: not asked again.
        auto stored = _stored.find(c.id);
        if(stored != _stored.end() && stored->second.probe_key == key)
        {
            lock_guard<mutex> g(_lock);
            _capable[c.id] = {key, stored->second.can ? 1 : 0, 0};
            continue;
        }

        capability next {key, -1, 0};
        try
        {
            // probe_backchannel(), with the DESCRIBE where stop() can interrupt it.
            r_backchannel b(c.rtsp_url.value(), c.rtsp_username.is_null() ? string() : c.rtsp_username.value(),
                            c.rtsp_password.is_null() ? string() : c.rtsp_password.value(),
                            doorbell ? _opts.io_timeout_ms : (std::min)(_opts.io_timeout_ms, _opts.probe_timeout_ms));
            {
                lock_guard<mutex> g(_lock);
                if(_stopping)
                    return;
                _probing = &b;
            }
            struct unregister
            {
                r_talk_manager* m;
                ~unregister() { lock_guard<mutex> g(m->_lock); m->_probing = nullptr; }
            } done {this};
            auto track = b.describe();
            next.can = track.is_null() ? 0 : 1;
            // A clean answer is kept with the camera; one that didn't answer isn't (asked again, as below).
            r_disco::r_camera_talk found;
            found.can = next.can;
            found.probe_key = key;
            if(!track.is_null())
            {
                found.codec = track.value().codec;
                found.rate = track.value().rate;
            }
            _stored[c.id] = found;
            if(_save)
            {
                try
                {
                    _save(c.id, found);
                }
                catch(const std::exception& e)
                {
                    R_LOG_ERROR("talk[%s]: couldn't store whether it can talk: %s", c.id.c_str(), e.what());
                }
            }
            if(track.is_null())
                R_LOG_INFO("talk[%s]: no backchannel, so it can't talk", c.id.c_str());
            else R_LOG_INFO("talk[%s]: it can talk (backchannel %s/%d)", c.id.c_str(), track.value().codec.c_str(), track.value().rate);
        }
        catch(const std::exception& e)
        {
            if(doorbell)
            {
                next.retry_at_ms = now_ms() + _opts.probe_retry_ms;
                R_LOG_INFO("talk[%s]: couldn't ask whether it can talk (%s); asking again later", c.id.c_str(), e.what());
            }
            else
            {
                // Can't talk for now; asked again later, less often each time (it may be starting after a power cut).
                next.can = 0;
                next.failures = (cap.key == key ? cap.failures : 0) + 1;
                uint64_t wait = 1800000;
                if(!_opts.camera_retry_ms.empty())
                    wait = _opts.camera_retry_ms[(std::min)(next.failures, _opts.camera_retry_ms.size()) - 1];
                next.retry_at_ms = now_ms() + wait;
                R_LOG_INFO("talk[%s]: didn't say whether it can talk (%s), so it can't for now; asking again in %llu s",
                           c.id.c_str(), e.what(), (unsigned long long)(wait / 1000));
            }
        }
        lock_guard<mutex> g(_lock);
        _capable[c.id] = next;
    }

    lock_guard<mutex> g(_lock);
    for(auto i = _capable.begin(); i != _capable.end();)
    {
        if(seen.count(i->first))
            ++i;
        else i = _capable.erase(i);
    }
}

int r_talk_manager::talk_capable(const string& camera_id) const
{
    lock_guard<mutex> g(_lock);
    auto found = _capable.find(camera_id);
    return found == _capable.end() ? -1 : found->second.can;
}

uint64_t r_talk_manager::open(const string& camera_id, int& error)
{
    error = 0;
    r_nullable<r_disco::r_camera> camera;
    try
    {
        camera = _lookup(camera_id);
    }
    catch(const std::exception&)
    {
    }
    if(camera.is_null() || camera.value().rtsp_url.is_null() || camera.value().rtsp_url.value().empty())
    {
        error = R_TALK_UNAVAILABLE;
        return 0;
    }

    shared_ptr<talk> t, replaced;
    {
        lock_guard<mutex> g(_lock);
        auto cap = _capable.find(camera_id);
        if(cap != _capable.end() && cap->second.can == 0)
        {
            error = R_TALK_UNSUPPORTED;
            return 0;
        }
        // A camera that isn't a doorbell talks only once it has said it can.
        if(r_disco::camera_kind(camera.value()) != "doorbell" && (cap == _capable.end() || cap->second.can != 1))
        {
            error = R_TALK_UNSUPPORTED;
            return 0;
        }
        // A talk that ended on its own (the cap, the camera gone) still holds its camera until it's closed: the next
        // open replaces it.
        auto busy = _talk_by_camera.find(camera_id);
        if(busy != _talk_by_camera.end())
        {
            auto old = _talks.find(busy->second);
            bool over = false;
            if(old != _talks.end())
            {
                lock_guard<mutex> tg(old->second->lock);
                over = old->second->ended != 0;
            }
            if(!over)
            {
                error = R_TALK_BUSY;
                return 0;
            }
            // Replaced: closed below, so ended talks a plugin never closes don't pile up. Its id is unknown from now on.
            if(old != _talks.end())
            {
                replaced = old->second;
                _talks.erase(old);
            }
        }
    
        t = make_shared<talk>();
        t->id = _next_id++;
        t->camera_id = camera_id;
        t->url = camera.value().rtsp_url.value();
        t->user = camera.value().rtsp_username.is_null() ? string() : camera.value().rtsp_username.value();
        t->password = camera.value().rtsp_password.is_null() ? string() : camera.value().rtsp_password.value();
        t->key = capability_key(camera.value());
        t->lookup = _lookup;
        t->opts = _opts;
        _talks[t->id] = t;
        _talk_by_camera[camera_id] = t->id;
        t->worker = thread([t]() { t->run(); });
    }
    if(replaced)
    {
        _ask_to_finish(*replaced);
        _wait_finished(*replaced, chrono::steady_clock::now() + chrono::milliseconds(FINISH_GRACE_MS));
    }
    R_LOG_INFO("talk[%s]: talk %llu opened", camera_id.c_str(), (unsigned long long)t->id);
    return t->id;
}

void r_talk_manager::_ask_to_finish(talk& t) noexcept
{
    {
        lock_guard<mutex> g(t.lock);
        t.closing = true;
        // Opening: nothing to tear down yet, so it's cut short at once.
        if(t.active && t.opening)
            t.active->interrupt();
    }
    t.cond.notify_all();
}

void r_talk_manager::_wait_finished(talk& t, chrono::steady_clock::time_point deadline) noexcept
{
    // An open backchannel is torn down (TEARDOWN, so the doorbell leaves talk mode), which takes at most about a
    // second. One still stuck on the camera then (a send it isn't reading) is interrupted.
    {
        unique_lock<mutex> g(t.lock);
        if(!t.done.wait_until(g, deadline, [&]() { return t.finished; }) && t.active)
            t.active->interrupt();
    }
    if(t.worker.joinable())
        t.worker.join();
}

int r_talk_manager::push(uint64_t id, const string& codec, int rate, const uint8_t* data, size_t size)
{
    shared_ptr<talk> t;
    {
        lock_guard<mutex> g(_lock);
        auto found = _talks.find(id);
        if(found == _talks.end())
            return R_TALK_ENDED_CLOSED;
        t = found->second;
    }
    bool unable = false;
    int ended = 0;
    {
        lock_guard<mutex> g(t->lock);
        ended = t->ended;
        unable = t->no_backchannel;
        if(!ended && data && size > 0)
        {
            packet p;
            p.codec = codec;
            p.rate = rate;
            p.data.assign(data, data + size);
            p.queued_ms = now_ms();
            t->queue.push_back(std::move(p));
            t->stats.queued(t->queue.size());
            while(t->queue.size() > _opts.max_queued_packets)
            {
                t->queue.pop_front();
                t->stats.dropped();
            }
        }
    }
    if(unable)
    {
        lock_guard<mutex> g(_lock);
        auto cap = _capable.find(t->camera_id);
        if(cap != _capable.end())
            cap->second.can = 0;
    }
    if(!ended)
        t->cond.notify_one();
    return ended;
}

void r_talk_manager::close(uint64_t id) noexcept
{
    shared_ptr<talk> t;
    {
        lock_guard<mutex> g(_lock);
        auto found = _talks.find(id);
        if(found == _talks.end())
            return;
        t = found->second;
        _talks.erase(found);
        auto c = _talk_by_camera.find(t->camera_id);
        if(c != _talk_by_camera.end() && c->second == id)
            _talk_by_camera.erase(c);
    }
    _ask_to_finish(*t);
    _wait_finished(*t, chrono::steady_clock::now() + chrono::milliseconds(FINISH_GRACE_MS));
    R_LOG_INFO("talk[%s]: talk %llu closed", t->camera_id.c_str(), (unsigned long long)id);
}

bool r_talk_manager::backchannel_open(uint64_t id) const
{
    lock_guard<mutex> g(_lock);
    auto found = _talks.find(id);
    if(found == _talks.end())
        return false;
    lock_guard<mutex> tg(found->second->lock);
    return found->second->open;
}

int r_talk_manager::backchannel_sessions(uint64_t id) const
{
    lock_guard<mutex> g(_lock);
    auto found = _talks.find(id);
    if(found == _talks.end())
        return 0;
    lock_guard<mutex> tg(found->second->lock);
    return found->second->sessions;
}
