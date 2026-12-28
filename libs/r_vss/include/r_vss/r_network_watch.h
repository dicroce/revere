#ifndef r_vss_r_network_watch_h
#define r_vss_r_network_watch_h

#include "r_disco/r_camera.h"
#include "r_utils/r_macro.h"
#include <chrono>
#include <map>
#include <string>

namespace r_vss
{

// Has the network changed? Asked on every pass of the stream keeper's loop, which also wakes for each command, so the
// watch does its own timing: it looks at the network no more than once a second (the signature is a system call), and a
// change counts once the new signature has stayed the same for HOLD, since an interface coming up often goes through an
// address or two on the way. The first signature is the starting point, not a change.
class r_network_watch
{
public:
    using clock = std::chrono::steady_clock;

    static constexpr std::chrono::milliseconds CHECK_EVERY {1000};
    static constexpr std::chrono::milliseconds HOLD {3000};

    // True once, when the network has changed and stayed changed. `signature` (a callable returning the string) is called
    // only when a check is due.
    template <class Signature>
    bool poll(clock::time_point now, Signature signature)
    {
        if(_started && now - _checked < CHECK_EVERY)
            return false;
        _checked = now;
        const std::string sig = signature();
        if(!_started)
        {
            _started = true;
            _settled = sig;
            return false;
        }
        if(sig == _settled)
        {
            _has_pending = false;
            return false;
        }
        if(!_has_pending || sig != _pending)
        {
            _pending = sig;
            _has_pending = true;
            _pending_since = now;
            return false;
        }
        if(now - _pending_since < HOLD)
            return false;
        _settled = sig;
        _has_pending = false;
        return true;
    }

private:
    bool _started {false};
    clock::time_point _checked {};
    std::string _settled;
    bool _has_pending {false};
    std::string _pending;
    clock::time_point _pending_since {};
};

// The IPv4 address a camera's stream comes from: the one in its RTSP URL, or its stored one when the URL has a host name.
// Empty when neither is one that way_to can look up.
R_API std::string stream_address(const r_disco::r_camera& camera);

// This computer's own address that a new session with a camera at `address` would use; empty with no way there. With no
// address to look up, all it may use, separated by commas: those of the computer's networks (r_network_signature_of's,
// without VPNs and virtual machines).
R_API std::string way_to(const std::string& address);

// Whether one of the addresses in a way_to() answer is still this computer's.
R_API bool any_still_here(const std::string& way);

// A watch for each camera's stream, on this computer's own address its RTSP session was made from. Once that address is
// gone (Wi-Fi to Ethernet, a new lease) the camera can't answer the session any more, so the keeper ends it cleanly
// (TEARDOWN, sockets closed) and connects again, instead of waiting for it to go quiet.
//
// When in doubt, a recording is left alone. While video comes, another way to the camera (a VPN that takes over the route,
// a second adapter) is no reason to end the session: Windows and macOS keep an open connection on the adapter that has its
// address, and one that does break is found by its missing video (r_recording_context::dead()). A stream that has no video
// yet has nothing to lose, and any change of the way ends it, so that a camera is back soon after an outage.
class r_camera_network_watches
{
public:
    using clock = r_network_watch::clock;

    // A stream is about to be made for this camera. `way` is way_to, or a test's own.
    template <class Way>
    void starting(clock::time_point now, const std::string& id, const std::string& address, Way way)
    {
        _cameras[id] = _camera(now, address, way(address));
    }

    // The keeper's pass: marks each stream dead whose session can't go on (its own teardown and reconnect follow, in the
    // keeper's loop). Returns how many. `way` and `still_here` (way_to and any_still_here) are called only when a check is
    // due, `way` once for each address.
    template <class Streams, class Way, class Still_here>
    size_t drop_changed(clock::time_point now, Streams& streams, Way way, Still_here still_here)
    {
        if(_started && now - _checked < r_network_watch::CHECK_EVERY)
            return 0;
        _started = true;
        _checked = now;

        std::map<std::string, std::string> ways;
        size_t n = 0;
        for(auto& s : streams)
        {
            auto found = _cameras.find(s.first);
            if(found == _cameras.end())
                continue;
            auto& camera = found->second;
            auto looked_up = ways.find(camera.address);
            if(looked_up == ways.end())
                looked_up = ways.emplace(camera.address, way(camera.address)).first;
            auto to = looked_up->second;
            if(s.second->receiving_video())
            {
                // Its way came up just after the stream was made.
                if(camera.from.empty())
                    camera = _camera(now, camera.address, to);
                if(to != camera.from && still_here(camera.from))
                    to = camera.from;
            }
            if(camera.watch.poll(now, [&](){ return to; }))
            {
                s.second->drop();
                ++n;
            }
        }
        return n;
    }

private:
    struct _camera
    {
        _camera() = default;
        _camera(clock::time_point now, const std::string& a, const std::string& f) : address(a), from(f)
        {
            watch.poll(now, [&](){ return from; });     // the starting point
        }
        std::string address;        // the camera's
        std::string from;           // this computer's own, as the stream was made
        r_network_watch watch;
    };
    bool _started {false};
    clock::time_point _checked {};
    std::map<std::string, _camera> _cameras;        // one that has no stream now is looked at again when it starts
};

}

#endif
