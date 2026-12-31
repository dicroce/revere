#ifndef r_vss_r_network_access_h
#define r_vss_r_network_access_h

#include "r_http/r_web_server.h"
#include "r_utils/r_ssl_server_socket.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_macro.h"
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace r_vss
{

enum class network_access_state
{
    off,        // only this computer can connect
    changing,   // being switched on or off
    on,         // other computers can connect
    failed      // wanted, but it couldn't start (see the problem)
};

enum class network_access_problem
{
    none,
    port_in_use,     // another program has the port
    port_not_allowed, // Windows: another program has it for itself alone, or the system keeps it back
    no_encryption,   // there's no usable certificate
    other
};

struct network_access_status
{
    bool wanted {false};
    network_access_state state {network_access_state::off};
    network_access_problem problem {network_access_problem::none};
};

// The HTTPS listener, and whether other computers can reach it: on, it listens on every network interface; off, on
// loopback only. A listening socket can't change its address, so switching replaces the server, which takes effect at
// once: switching off also ends the connections other computers have open. The plain HTTP listener isn't touched.
class r_network_access final
{
public:
    typedef r_http::r_web_server<r_utils::r_ssl_server_socket> server_type;
    // The certificate to serve with. Throws when there is none; asked again on each attempt.
    typedef std::function<std::shared_ptr<r_utils::r_ssl_server_config>()> tls_cb;
    // Gives a new server its routes and checks, before it starts.
    typedef std::function<void(server_type&)> setup_cb;

    R_API r_network_access(int port, tls_cb tls, setup_cb setup);
    R_API ~r_network_access() noexcept;

    r_network_access(const r_network_access&) = delete;
    r_network_access& operator=(const r_network_access&) = delete;

    // Starts listening, on the caller's thread: when it returns, status() says how that went. Call it once.
    R_API void start(bool on);

    // Switches in the background; status() is "changing" until it's done. The last wish counts. Asking again for what
    // is already so does nothing, except that one that failed is tried again.
    R_API void set(bool on);

    R_API network_access_status status() const;

    // Ends the listener and its connections. Nothing starts it again.
    R_API void stop() noexcept;

    // How long a switch waits for the port: the system can take a moment to give it back.
    static constexpr std::chrono::milliseconds REBIND_WAIT {5000};
    static constexpr std::chrono::milliseconds REBIND_INTERVAL {250};

private:
    void _entry_point();
    // One attempt to listen. Never throws.
    network_access_problem _listen(bool on);
    void _done(bool on, network_access_problem problem);
    // Under _lock.
    bool _settled() const;

    int _port;
    tls_cb _tls;
    setup_cb _setup;
    // Used by start() and stop() while there's no thread, and by the thread otherwise.
    std::unique_ptr<server_type> _server;

    mutable std::mutex _lock;
    std::condition_variable _cond;
    network_access_status _status;
    bool _pending {false};
    bool _stop {false};
    std::thread _th;
};

// The address other computers on the network use for this one: the one it reaches its router from, or the first of its
// network adapters. Left out are virtual adapters, VPNs and tunnels. Empty with no network.
R_API std::string network_access_address();

// The same from what the system says: route_ip is the address the default route sends from (empty for none).
R_API std::string network_access_address_of(const std::string& route_ip, const std::vector<r_utils::r_networking::r_adapter_info>& adapters);

}

#endif
