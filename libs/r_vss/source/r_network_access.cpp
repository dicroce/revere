#include "r_vss/r_network_access.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_logger.h"

using namespace r_vss;
using namespace r_utils;
using namespace std;

namespace
{

// Worth another try in a moment, and the user's to sort out.
bool _port_busy(network_access_problem p)
{
    return p == network_access_problem::port_in_use || p == network_access_problem::port_not_allowed;
}

}

r_network_access::r_network_access(int port, tls_cb tls, setup_cb setup) :
    _port(port),
    _tls(std::move(tls)),
    _setup(std::move(setup))
{
}

r_network_access::~r_network_access() noexcept
{
    stop();
}

void r_network_access::start(bool on)
{
    {
        lock_guard<mutex> g(_lock);
        _status.wanted = on;
        _status.state = network_access_state::changing;
    }
    _done(on, _listen(on));
    _th = thread(&r_network_access::_entry_point, this);
}

void r_network_access::set(bool on)
{
    lock_guard<mutex> g(_lock);
    if(_stop)
        return;
    if(on == _status.wanted && (_pending || _settled()))
        return;
    _status.wanted = on;
    _status.state = network_access_state::changing;
    _status.problem = network_access_problem::none;
    _pending = true;
    _cond.notify_all();
}

network_access_status r_network_access::status() const
{
    lock_guard<mutex> g(_lock);
    return _status;
}

void r_network_access::stop() noexcept
{
    {
        lock_guard<mutex> g(_lock);
        _stop = true;
    }
    _cond.notify_all();
    if(_th.joinable())
        _th.join();
    _server.reset();
}

bool r_network_access::_settled() const
{
    return _status.state != network_access_state::failed;
}

void r_network_access::_entry_point()
{
    unique_lock<mutex> g(_lock);
    while(true)
    {
        _cond.wait(g, [this](){ return _stop || _pending; });
        if(_stop)
            return;
        _pending = false;
        const bool on = _status.wanted;
        g.unlock();

        // First, so that "off" is true for other computers however the rest goes. Waits for the requests under way,
        // whose connections it closes.
        _server.reset();

        const auto give_up = chrono::steady_clock::now() + REBIND_WAIT;
        auto problem = _listen(on);
        g.lock();
        while(_port_busy(problem) && !_stop && !_pending && chrono::steady_clock::now() < give_up)
        {
            _cond.wait_for(g, REBIND_INTERVAL, [this](){ return _stop || _pending; });
            if(_stop || _pending)
                break;
            g.unlock();
            problem = _listen(on);
            g.lock();
        }
        // A newer wish makes this result out of date: the next turn has the one that counts.
        if(_stop || _pending)
            continue;
        g.unlock();
        _done(on, problem);
        g.lock();
    }
}

network_access_problem r_network_access::_listen(bool on)
{
    shared_ptr<r_ssl_server_config> tls;
    try
    {
        tls = _tls();
    }
    catch(const exception& ex)
    {
        R_LOG_ERROR("network access: no certificate, nothing listens on port %d: %s", _port, ex.what());
    }
    if(!tls)
        return network_access_problem::no_encryption;

    try
    {
        auto server = make_unique<server_type>(_port, on ? string() : string("127.0.0.1"));
        server->get_socket().set_config(tls);
        _setup(*server);
        server->bind();
        server->start();
        _server = std::move(server);
        return network_access_problem::none;
    }
    catch(const r_socket_in_use_exception& ex)
    {
        return ex.taken() ? network_access_problem::port_in_use : network_access_problem::port_not_allowed;
    }
    catch(const exception& ex)
    {
        R_LOG_ERROR("network access: couldn't listen on port %d: %s", _port, ex.what());
        return network_access_problem::other;
    }
}

void r_network_access::_done(bool on, network_access_problem problem)
{
    if(_port_busy(problem))
        R_LOG_ERROR("network access: %s port %d; %s", problem == network_access_problem::port_in_use ? "another program has" : "not allowed to use", _port,
                    on ? "other computers can't connect" : "HTTPS isn't available on this computer");
    else if(problem == network_access_problem::none)
        R_LOG_INFO("network access: %s, HTTPS on port %d", on ? "on, all interfaces" : "off, this computer only", _port);

    lock_guard<mutex> g(_lock);
    // Asked for something else meanwhile: that's still to come.
    if(_pending)
        return;
    if(!on)
    {
        // Off is off, whether or not this computer's own HTTPS came back.
        _status.state = network_access_state::off;
        _status.problem = network_access_problem::none;
        return;
    }
    _status.state = problem == network_access_problem::none ? network_access_state::on : network_access_state::failed;
    _status.problem = problem;
}

string r_vss::network_access_address_of(const string& route_ip, const vector<r_networking::r_adapter_info>& adapters)
{
    string first;
    for(auto& a : adapters)
    {
        // Empty for an adapter that isn't one of the computer's own networks (a VPN, a VM's bridge).
        if(r_networking::r_network_signature_of({a}).empty())
            continue;
        if(a.ipv4_addr == route_ip)
            return a.ipv4_addr;
        if(first.empty())
            first = a.ipv4_addr;
    }
    // None that looks like one, though the system sends from this address: a virtual switch can carry the network.
    return first.empty() ? route_ip : first;
}

string r_vss::network_access_address()
{
    try
    {
        // A documentation address (RFC 5737): nothing is sent, the system only picks the route.
        return network_access_address_of(r_networking::r_local_ip_for("192.0.2.1"), r_networking::r_get_adapters());
    }
    catch(const exception& ex)
    {
        R_LOG_WARNING("network access: couldn't read this computer's address: %s", ex.what());
        return string();
    }
}
