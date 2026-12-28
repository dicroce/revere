#ifndef r_vss_r_network_watch_h
#define r_vss_r_network_watch_h

#include "r_disco/r_camera.h"
#include "r_utils/r_macro.h"
#include <chrono>
#include <iterator>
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
// Empty when neither is one.
R_API std::string stream_address(const r_disco::r_camera& camera);

// What the watch compares for a camera whose stream comes from `address`: this computer's own address on the way there
// (empty with no way), so an adapter the camera isn't reached over (a container's or a virtual machine's network, a
// phone plugged in) is no change. With no address to look up, all of the computer's network addresses
// (r_network_signature).
R_API std::string way_to(const std::string& address);

// A watch for each camera with a stream. When the way to a camera has changed (Wi-Fi to Ethernet, a new address), its
// RTSP session rides a connection the camera may no longer be able to answer on, so the keeper ends it cleanly
// (TEARDOWN, sockets closed) and connects again, instead of waiting for it to go quiet. The other cameras' sessions stay.
class r_camera_network_watches
{
public:
    using clock = r_network_watch::clock;

    // The keeper's pass: marks each stream dead whose camera's way has changed (its own teardown and reconnect follow, in
    // the keeper's loop). Returns how many. `address` (a callable: a stream to its camera's address) and `way` (an address
    // to this computer's own on the way there) are called only when a check is due.
    template <class Streams, class Address, class Way>
    size_t drop_changed(clock::time_point now, Streams& streams, Address address, Way way)
    {
        if(_started && now - _checked < r_network_watch::CHECK_EVERY)
            return 0;
        _started = true;
        _checked = now;

        // A camera with no stream has no session to end: its next one starts over the way there is then.
        for(auto it = _cameras.begin(); it != _cameras.end();)
            it = (streams.find(it->first) == streams.end()) ? _cameras.erase(it) : std::next(it);

        size_t n = 0;
        for(auto& s : streams)
        {
            const std::string to = address(*s.second);
            auto& camera = _cameras[s.first];
            // A camera that moved to another address: its stream was made again for that.
            if(camera.address != to)
                camera = _camera {to, {}};
            if(camera.watch.poll(now, [&](){ return way(to); }))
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
        std::string address;
        r_network_watch watch;
    };
    bool _started {false};
    clock::time_point _checked {};
    std::map<std::string, _camera> _cameras;
};

}

#endif
