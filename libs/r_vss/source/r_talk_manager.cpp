#include "r_vss/r_talk_manager.h"
#include "r_vss/r_backchannel.h"
#include "r_vss/r_talk_audio.h"
#include "r_vss/r_system_plugin.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_md5.h"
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

string secret_hash(const string& s)
{
    r_md5 h;
    h.update((const uint8_t*)s.data(), s.size());
    h.finalize();
    return h.get_as_string();
}

// What a camera's talk capability was found for: asked again when any of it changes. The password only as a hash.
string capability_key(const r_disco::r_camera& c)
{
    return r_disco::camera_kind(c) + "|" + (c.rtsp_url.is_null() ? string() : c.rtsp_url.value()) + "|" +
           (c.rtsp_username.is_null() ? string() : c.rtsp_username.value()) + "|" +
           (c.rtsp_password.is_null() ? string() : secret_hash(c.rtsp_password.value()));
}

struct packet
{
    string codec;
    int rate {0};
    vector<uint8_t> data;
};

}

struct r_talk_manager::talk
{
    uint64_t id {0};
    string camera_id;
    string url, user, password;
    r_talk_manager::options opts;

    mutable mutex lock;
    condition_variable cond;
    deque<packet> queue;
    bool closing {false};
    int ended {0};              // 0, or the R_TALK_ENDED_* reason
    bool open {false};          // backchannel open now
    int sessions {0};
    thread worker;

    // Set when the camera answered without a backchannel: the manager marks it unable.
    bool no_backchannel {false};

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
    uint64_t last_audio = 0, last_keep_alive = 0, last_sent = 0;
    unique_ptr<r_backchannel> bc;
    unique_ptr<r_talk_encoder> enc;
    uint32_t rate = 8000;

    auto close_backchannel = [&]() {
        if(bc)
        {
            bc->stop();
            bc.reset();
            enc.reset();
            lock_guard<mutex> g(lock);
            open = false;
        }
    };

    while(true)
    {
        deque<packet> batch;
        {
            unique_lock<mutex> g(lock);
            auto wake = chrono::milliseconds(200);
            cond.wait_for(g, wake, [&]() { return closing || !queue.empty(); });
            if(closing || ended)
                break;
            batch.swap(queue);
        }

        auto now = now_ms();
        if(now - started >= opts.max_talk_ms)
        {
            R_LOG_INFO("talk[%s]: the talk reached its %llu s cap", camera_id.c_str(), (unsigned long long)(opts.max_talk_ms / 1000));
            end(R_TALK_ENDED_CAP);
            break;
        }

        if(!batch.empty())
        {
            last_audio = now;
            if(!bc)
            {
                // The first audio since the backchannel closed (or ever): open it.
                try
                {
                    auto b = make_unique<r_backchannel>(url, user, password, opts.io_timeout_ms);
                    auto track = b->describe();
                    if(track.is_null())
                    {
                        R_LOG_ERROR("talk[%s]: the camera offers no backchannel we can send", camera_id.c_str());
                        no_backchannel = true;
                        end(R_TALK_ENDED_ERROR);
                        break;
                    }
                    b->start(track.value());
                    enc = make_unique<r_talk_encoder>(track.value().codec, track.value().rate);
                    rate = (uint32_t)track.value().rate;
                    bc = std::move(b);
                    last_keep_alive = now_ms();
                    last_sent = 0;
                    lock_guard<mutex> g(lock);
                    open = true;
                    ++sessions;
                }
                catch(const std::exception& e)
                {
                    R_LOG_ERROR("talk[%s]: couldn't open the backchannel: %s", camera_id.c_str(), e.what());
                    end(R_TALK_ENDED_CAMERA_UNREACHABLE);
                    break;
                }
                R_LOG_INFO("talk[%s]: backchannel open", camera_id.c_str());
            }

            try
            {
                for(auto& p : batch)
                {
                    enc->push(p.codec, p.rate, p.data.data(), p.data.size());
                    for(auto& payload : enc->take())
                    {
                        auto t = now_ms();
                        // After a gap (more than 200 ms with nothing sent), the RTP clock moves on by the time that
                        // passed, and the packet starts a new talk spurt.
                        bool marker = last_sent == 0;
                        if(last_sent != 0 && t - last_sent > 200)
                        {
                            bc->skip((uint32_t)((t - last_sent) * rate / 1000));
                            marker = true;
                        }
                        bc->send(payload.data(), payload.size(), (uint32_t)payload.size(), marker);
                        last_sent = t;
                    }
                }
            }
            catch(const std::exception& e)
            {
                R_LOG_ERROR("talk[%s]: lost the backchannel: %s", camera_id.c_str(), e.what());
                close_backchannel();
                end(R_TALK_ENDED_CAMERA_UNREACHABLE);
                break;
            }
        }

        now = now_ms();
        if(bc && now - last_audio >= opts.idle_close_ms)
        {
            R_LOG_INFO("talk[%s]: no audio for %llu s, backchannel closed", camera_id.c_str(), (unsigned long long)(opts.idle_close_ms / 1000));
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
                R_LOG_ERROR("talk[%s]: lost the backchannel: %s", camera_id.c_str(), e.what());
                close_backchannel();
                end(R_TALK_ENDED_CAMERA_UNREACHABLE);
                break;
            }
        }
    }
    close_backchannel();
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
    vector<uint64_t> ids;
    {
        lock_guard<mutex> g(_lock);
        _running = false;
        _stopping = true;
        for(auto& t : _talks)
            ids.push_back(t.first);
    }
    _probe_cond.notify_all();
    if(_probe_thread.joinable())
        _probe_thread.join();
    for(auto id : ids)
        close(id);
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
        if(r_disco::camera_kind(c) != "doorbell" || c.rtsp_url.is_null() || c.rtsp_url.value().empty())
        {
            lock_guard<mutex> g(_lock);
            _capable[c.id] = {key, 0, 0};
            continue;
        }
        bool known = cap.key == key && (cap.can >= 0 || now_ms() < cap.retry_at_ms);
        if(known)
            continue;

        capability next {key, -1, 0};
        try
        {
            auto track = probe_backchannel(c.rtsp_url.value(), c.rtsp_username.is_null() ? string() : c.rtsp_username.value(),
                                           c.rtsp_password.is_null() ? string() : c.rtsp_password.value(), _opts.io_timeout_ms);
            next.can = track.is_null() ? 0 : 1;
            if(track.is_null())
                R_LOG_INFO("talk[%s]: no backchannel, so it can't talk", c.id.c_str());
            else R_LOG_INFO("talk[%s]: it can talk (backchannel %s/%d)", c.id.c_str(), track.value().codec.c_str(), track.value().rate);
        }
        catch(const std::exception& e)
        {
            next.retry_at_ms = now_ms() + _opts.probe_retry_ms;
            R_LOG_INFO("talk[%s]: couldn't ask whether it can talk (%s); asking again later", c.id.c_str(), e.what());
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

    lock_guard<mutex> g(_lock);
    auto cap = _capable.find(camera_id);
    if(cap != _capable.end() && cap->second.can == 0)
    {
        error = R_TALK_UNSUPPORTED;
        return 0;
    }
    if(r_disco::camera_kind(camera.value()) != "doorbell")
    {
        error = R_TALK_UNSUPPORTED;
        return 0;
    }
    // A talk that ended on its own (the cap, the camera gone) still holds its camera until it's closed: the next
    // open replaces it.
    auto busy = _talk_by_camera.find(camera_id);
    if(busy != _talk_by_camera.end())
    {
        auto t = _talks.find(busy->second);
        bool over = false;
        if(t != _talks.end())
        {
            lock_guard<mutex> tg(t->second->lock);
            over = t->second->ended != 0;
        }
        if(!over)
        {
            error = R_TALK_BUSY;
            return 0;
        }
    }

    auto t = make_shared<talk>();
    t->id = _next_id++;
    t->camera_id = camera_id;
    t->url = camera.value().rtsp_url.value();
    t->user = camera.value().rtsp_username.is_null() ? string() : camera.value().rtsp_username.value();
    t->password = camera.value().rtsp_password.is_null() ? string() : camera.value().rtsp_password.value();
    t->opts = _opts;
    _talks[t->id] = t;
    _talk_by_camera[camera_id] = t->id;
    t->worker = thread([t]() { t->run(); });
    R_LOG_INFO("talk[%s]: talk %llu opened", camera_id.c_str(), (unsigned long long)t->id);
    return t->id;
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
            t->queue.push_back(std::move(p));
            while(t->queue.size() > _opts.max_queued_packets)
                t->queue.pop_front();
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
    {
        lock_guard<mutex> g(t->lock);
        t->closing = true;
    }
    t->cond.notify_all();
    if(t->worker.joinable())
        t->worker.join();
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
