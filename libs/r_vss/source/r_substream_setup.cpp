#include "r_vss/r_substream_setup.h"
#include "r_vss/r_substream_recorder.h"
#include "r_disco/r_substream.h"
#include "r_utils/r_logger.h"
#include <utility>
#include <vector>

using namespace r_vss;
using namespace r_disco;
using namespace r_utils;
using namespace std;

namespace
{

substream_change_plan _refused(const char* code)
{
    substream_change_plan plan;
    plan.ok = false;
    plan.code = code;
    return plan;
}

// Stored only once it differs from the main stream an unset camera records from, as the camera's properties do.
bool _store_record_from(r_camera& camera, const string& value)
{
    const string now = record_from_sub(camera) ? "sub" : "main";
    if(value == "main" && camera.record_from.is_null())
        return false;
    camera.record_from.set_value(value);
    return now != value;
}

}

substream_change_plan r_vss::plan_substream_change(const r_camera& camera, const substream_change& change, bool busy)
{
    const bool has_mode = !change.sub_mode.is_null();
    const bool has_from = !change.record_from.is_null();
    if(!has_mode && !has_from)
        return _refused("invalid");
    if(has_mode && change.sub_mode.value() != "on" && change.sub_mode.value() != "off")
        return _refused("invalid");
    if(has_from && !valid_record_from(change.record_from.value()))
        return _refused("invalid");

    const bool off = has_mode && change.sub_mode.value() == "off";
    const bool from_sub = has_from && change.record_from.value() == "sub";
    // A camera can't record from a stream that is being turned off.
    if(off && from_sub)
        return _refused("invalid");
    if(busy)
        return _refused("busy");

    substream_change_plan plan;
    if(off)
    {
        plan.turn_off = true;
        if(has_from || record_from_sub(camera))
            plan.record_from.set_value("main");
        return plan;
    }

    const bool on = (has_mode && change.sub_mode.value() == "on") || from_sub;
    if(on && !substream_usable(camera))
    {
        // Only a camera Revere can ask (found by ONVIF, at an address) has profiles to look through.
        if(camera.xaddrs.is_null() || camera.ipv4.is_null())
            return _refused("no_substream");
        plan.set_up = true;
    }
    if(has_from)
        plan.record_from = change.record_from;
    return plan;
}

bool r_vss::apply_substream_change(r_camera& camera, const substream_change_plan& plan)
{
    if(!plan.ok)
        return false;

    bool changed = false;
    if(plan.turn_off && substream_on(camera))
    {
        camera.sub_mode.set_value("off");
        changed = true;
    }
    // "sub" waits for a setup to find a stream that works.
    if(!plan.record_from.is_null() && !(plan.set_up && plan.record_from.value() == "sub"))
        changed = _store_record_from(camera, plan.record_from.value()) || changed;
    return changed;
}

void r_vss::finish_substream_setup(r_camera& camera, const r_camera& probed, const substream_change_plan& plan)
{
    substream_copy(probed, camera);
    if(substream_usable(camera) && !plan.record_from.is_null() && plan.record_from.value() == "sub")
        _store_record_from(camera, "sub");
}

r_camera r_vss::substream_pending_view(const r_camera& camera, const substream_change_plan& plan)
{
    auto view = camera;
    view.sub_mode.set_value("on");
    view.sub_status.set_value("pending");
    if(!plan.record_from.is_null())
        view.record_from = plan.record_from;
    return view;
}

r_substream_setups::r_substream_setups(const substream_setup_hooks& hooks) :
    _hooks(hooks)
{
}

r_substream_setups::~r_substream_setups() noexcept
{
    stop();
}

void r_substream_setups::_reap()
{
    for(auto i = _setups.begin(); i != _setups.end();)
    {
        if(i->second.done)
        {
            if(i->second.worker.joinable())
                i->second.worker.join();
            i = _setups.erase(i);
        }
        else ++i;
    }
}

void r_substream_setups::_release(const string& camera_id)
{
    lock_guard<mutex> g(_m);
    auto found = _setups.find(camera_id);
    if(found != _setups.end() && !found->second.worker.joinable())
        _setups.erase(found);
}

void r_substream_setups::wait()
{
    // The workers take _m to finish, so they are joined outside it.
    vector<thread> workers;
    {
        lock_guard<mutex> g(_m);
        for(auto& s : _setups)
        {
            if(s.second.worker.joinable())
                workers.push_back(std::move(s.second.worker));
        }
    }
    for(auto& w : workers)
        w.join();
    lock_guard<mutex> g(_m);
    _reap();
}

void r_substream_setups::stop()
{
    {
        lock_guard<mutex> g(_m);
        _stopped = true;
    }
    wait();
}

bool r_substream_setups::busy(const string& camera_id) const
{
    lock_guard<mutex> g(_m);
    auto found = _setups.find(camera_id);
    return found != _setups.end() && !found->second.done;
}

r_camera r_substream_setups::view(const r_camera& camera) const
{
    lock_guard<mutex> g(_m);
    auto found = _setups.find(camera.id);
    if(found == _setups.end() || found->second.done || !found->second.pending)
        return camera;
    return substream_pending_view(camera, found->second.plan);
}

substream_change_plan r_substream_setups::request(const string& camera_id, const substream_change& change)
{
    // What can't be asked of any camera is said first, whatever the camera is doing.
    auto unasked = plan_substream_change(r_camera(), change, true);
    if(unasked.code == "invalid")
        return unasked;

    // The camera is claimed before it is read, so what is planned and stored here is never from before a setup that
    // finished meanwhile. The hooks are called with _m released.
    {
        lock_guard<mutex> g(_m);
        _reap();
        if(_stopped || _setups.count(camera_id) != 0)
            return _refused("busy");
        _setups[camera_id];
    }

    substream_change_plan plan;
    r_camera camera;
    try
    {
        auto maybe_camera = _hooks.get_camera(camera_id);
        plan = maybe_camera.is_null() ? _refused("no_camera") : plan_substream_change(maybe_camera.value(), change, false);
        if(!plan.ok)
        {
            _release(camera_id);
            return plan;
        }
        camera = maybe_camera.value();

        if(plan.set_up)
        {
            lock_guard<mutex> g(_m);
            auto& s = _setups[camera_id];
            s.plan = plan;
            s.pending = true;
        }

        if(apply_substream_change(camera, plan))
        {
            _hooks.save_camera(camera);
            _hooks.changed(camera_id);
        }
    }
    catch(...)
    {
        _release(camera_id);
        throw;
    }

    lock_guard<mutex> g(_m);
    auto found = _setups.find(camera_id);
    if(found == _setups.end())
        return plan;
    if(plan.set_up && !_stopped)
        found->second.worker = thread(&r_substream_setups::_run, this, camera_id, camera, plan);
    else
        _setups.erase(found);
    return plan;
}

void r_substream_setups::_run(const string& camera_id, r_camera camera, const substream_change_plan& plan)
{
    // `camera` is the worker's own copy: what the search finds is put on it, then onto the camera as stored by then.
    try
    {
        _hooks.find(camera);
    }
    catch(const exception& e)
    {
        R_LOG_INFO("substream: not looked for on %s: %s", camera_id.c_str(), e.what());
        substream_clear(camera, "couldn't ask the camera");
    }
    catch(...)
    {
        substream_clear(camera, "couldn't ask the camera");
    }

    bool stopped = false;
    {
        lock_guard<mutex> g(_m);
        stopped = _stopped;
    }

    // A recorder that is stopping saves nothing and starts nothing again: the camera stays as it was, and can be
    // asked again. (One that began to save just before stop() is waited for there, while its hooks still answer.)
    try
    {
        auto stored = stopped ? r_nullable<r_camera>() : _hooks.get_camera(camera_id);
        // A camera removed meanwhile has nothing to save to.
        if(!stored.is_null())
        {
            auto now = stored.value();
            finish_substream_setup(now, camera, plan);
            _hooks.save_camera(now);
            _hooks.changed(camera_id);
            R_LOG_INFO("substream: set up for %s from elsewhere: %s", camera_id.c_str(),
                       now.sub_status.is_null() ? "" : now.sub_status.value().c_str());
        }
    }
    catch(const exception& e)
    {
        R_LOG_ERROR("substream: the setup for %s wasn't saved: %s", camera_id.c_str(), e.what());
    }
    catch(...)
    {
        R_LOG_ERROR("substream: the setup for %s wasn't saved", camera_id.c_str());
    }

    lock_guard<mutex> g(_m);
    auto found = _setups.find(camera_id);
    if(found != _setups.end())
        found->second.done = true;
}
