#include "test_r_network_access.h"
#include "r_vss/r_network_access.h"
#include "r_http/r_client_request.h"
#include "r_http/r_client_response.h"
#include "r_utils/r_ssl_socket.h"
#include "r_utils/r_exception.h"
#include <atomic>
#include <chrono>
#include <string>
#include <thread>

using namespace r_vss;
using namespace r_http;
using namespace r_utils;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_network_access);

namespace
{

shared_ptr<r_ssl_server_config> _certificate()
{
    static auto cfg = [](){
        auto pems = r_ssl_server_config::generate_self_signed("revere-ut");
        return make_shared<r_ssl_server_config>(pems.first, pems.second);
    }();
    return cfg;
}

void _hello(r_network_access::server_type& server)
{
    server.add_route(METHOD_GET, "/hello", [](const r_network_access::server_type&, r_ssl_server_socket&, const r_server_request&) {
        r_server_response response;
        response.set_body(string("hello"));
        return response;
    });
}

// Whether a request to host is answered.
bool _answers(const string& host, int port)
{
    try
    {
        r_ssl_socket sok(false);
        sok.connect(host, port);
        r_client_request request(host, port);
        request.set_uri("/hello");
        request.write_request(sok);
        r_client_response response;
        response.read_response(sok);
        return response.is_success() && response.get_body_as_string().value() == "hello";
    }
    catch(...)
    {
        return false;
    }
}

// The first request may come before the server's thread accepts: try for a while.
bool _answers_soon(const string& host, int port)
{
    for(int i = 0; i < 40; ++i)
    {
        if(_answers(host, port))
            return true;
        this_thread::sleep_for(chrono::milliseconds(50));
    }
    return false;
}

bool _reaches(r_network_access& access, network_access_state state, int wait_ms = 10000)
{
    for(int waited = 0; waited < wait_ms; waited += 20)
    {
        if(access.status().state == state)
            return true;
        this_thread::sleep_for(chrono::milliseconds(20));
    }
    return false;
}

// Another loopback address stands in for the network: a listener on 127.0.0.1 doesn't have it, one on every interface
// does, and nothing leaves this computer. Only Linux gives every computer 127.0.0.2; elsewhere the computer's own
// address is used, and without a network there's nothing to ask.
string _other_address()
{
#ifdef IS_LINUX
    return "127.0.0.2";
#else
    return network_access_address();
#endif
}

bool _from_outside(int port, bool expected)
{
    auto address = _other_address();
    if(address.empty())
        return expected;
    return expected ? _answers_soon(address, port) : _answers(address, port);
}

r_networking::r_adapter_info _adapter(const string& name, const string& ip, bool is_virtual = false)
{
    r_networking::r_adapter_info a;
    a.name = name;
    a.ipv4_addr = ip;
    a.ipv4_netmask = "255.255.255.0";
    a.is_virtual = is_virtual;
    return a;
}

}

void test_r_network_access::test_starts_as_asked()
{
    for(bool on : {false, true})
    {
        int port = RTF_NEXT_PORT();
        r_network_access access(port, _certificate, _hello);
        access.start(on);
        auto s = access.status();
        RTF_ASSERT(s.wanted == on);
        RTF_ASSERT(s.state == (on ? network_access_state::on : network_access_state::off));
        RTF_ASSERT(s.problem == network_access_problem::none);
        RTF_ASSERT(_answers_soon("127.0.0.1", port));
        RTF_ASSERT(_from_outside(port, on) == on);
    }
}

void test_r_network_access::test_switches_while_running()
{
    int port = RTF_NEXT_PORT();
    r_network_access access(port, _certificate, _hello);
    access.start(false);
    RTF_ASSERT(_answers_soon("127.0.0.1", port));

    for(int i = 0; i < 3; ++i)
    {
        access.set(true);
        RTF_ASSERT(_reaches(access, network_access_state::on));
        RTF_ASSERT(_answers_soon("127.0.0.1", port));
        RTF_ASSERT(_from_outside(port, true));

        access.set(false);
        RTF_ASSERT(_reaches(access, network_access_state::off));
        RTF_ASSERT(_answers_soon("127.0.0.1", port));
        RTF_ASSERT(!_from_outside(port, false));
    }
}

// Another computer that is still connected loses its connection when access is switched off.
void test_r_network_access::test_off_ends_open_connections()
{
    int port = RTF_NEXT_PORT();
    atomic<bool> in_handler {false}, saw_the_end {false};
    r_network_access access(port, _certificate, [&](r_network_access::server_type& server) {
        server.add_route(METHOD_GET, "/hello", [&](const r_network_access::server_type&, r_ssl_server_socket& conn, const r_server_request&) {
            in_handler = true;
            // As a long download does: goes on until its connection ends.
            for(int i = 0; i < 500 && !conn.peer_closed(); ++i)
                this_thread::sleep_for(chrono::milliseconds(20));
            saw_the_end = conn.peer_closed();
            return r_server_response();
        });
    });
    access.start(true);
    this_thread::sleep_for(chrono::milliseconds(100));

    r_ssl_socket sok(false);
    sok.connect("127.0.0.1", port);
    r_client_request request("127.0.0.1", port);
    request.set_uri("/hello");
    request.write_request(sok);
    for(int i = 0; i < 100 && !in_handler; ++i)
        this_thread::sleep_for(chrono::milliseconds(20));
    RTF_ASSERT(in_handler);

    access.set(false);
    RTF_ASSERT(_reaches(access, network_access_state::off, 5000));
    RTF_ASSERT(saw_the_end);
}

void test_r_network_access::test_port_taken_then_free()
{
    int port = RTF_NEXT_PORT();
    auto holder = make_unique<r_socket>();
    holder->bind(port);
    holder->listen();

    r_network_access access(port, _certificate, _hello);
    access.start(true);
    auto s = access.status();
    RTF_ASSERT(s.wanted);
    RTF_ASSERT(s.state == network_access_state::failed);
    RTF_ASSERT(s.problem == network_access_problem::port_in_use);

    // Asking again tries again, and says so meanwhile.
    access.set(true);
    RTF_ASSERT(access.status().state == network_access_state::changing);
    // The port comes free while it waits.
    this_thread::sleep_for(chrono::milliseconds(300));
    holder.reset();
    RTF_ASSERT(_reaches(access, network_access_state::on));
    RTF_ASSERT(access.status().problem == network_access_problem::none);
    RTF_ASSERT(_answers_soon("127.0.0.1", port));
}

void test_r_network_access::test_no_certificate_then_one()
{
    int port = RTF_NEXT_PORT();
    atomic<bool> have {false};
    r_network_access access(port, [&]() -> shared_ptr<r_ssl_server_config> {
        if(!have)
            R_THROW(("No certificate."));
        return _certificate();
    }, _hello);
    access.start(true);
    RTF_ASSERT(access.status().state == network_access_state::failed);
    RTF_ASSERT(access.status().problem == network_access_problem::no_encryption);

    have = true;
    access.set(true);
    RTF_ASSERT(_reaches(access, network_access_state::on));
    RTF_ASSERT(_answers_soon("127.0.0.1", port));
}

// Nothing can connect from elsewhere then, so it's off and not a failure.
void test_r_network_access::test_off_is_off_without_a_listener()
{
    r_network_access access(RTF_NEXT_PORT(), []() { return shared_ptr<r_ssl_server_config>(); }, _hello);
    access.start(false);
    RTF_ASSERT(access.status().state == network_access_state::off);
    RTF_ASSERT(access.status().problem == network_access_problem::none);

    access.set(true);
    RTF_ASSERT(_reaches(access, network_access_state::failed));
    access.set(false);
    RTF_ASSERT(_reaches(access, network_access_state::off));
    RTF_ASSERT(access.status().problem == network_access_problem::none);
}

void test_r_network_access::test_last_wish_counts()
{
    int port = RTF_NEXT_PORT();
    r_network_access access(port, _certificate, _hello);
    access.start(false);
    for(int i = 0; i < 20; ++i)
        access.set(i % 2 == 0);
    RTF_ASSERT(!access.status().wanted);
    RTF_ASSERT(_reaches(access, network_access_state::off));
    // And it stays so: no earlier wish is still under way.
    this_thread::sleep_for(chrono::milliseconds(300));
    RTF_ASSERT(access.status().state == network_access_state::off);
    RTF_ASSERT(_answers_soon("127.0.0.1", port));
    RTF_ASSERT(!_from_outside(port, false));
}

void test_r_network_access::test_stop_while_waiting_for_the_port()
{
    int port = RTF_NEXT_PORT();
    r_socket holder;
    holder.bind(port);
    holder.listen();
    r_network_access access(port, _certificate, _hello);
    access.start(true);
    access.set(true);
    this_thread::sleep_for(chrono::milliseconds(100));

    auto from = chrono::steady_clock::now();
    access.stop();
    access.stop();
    RTF_ASSERT(chrono::steady_clock::now() - from < chrono::seconds(2));
    // Nothing starts it again.
    access.set(false);
    access.set(true);
}

void test_r_network_access::test_address()
{
    auto lan = _adapter("enp5s0", "192.168.1.24");
    auto wifi = _adapter("wlan0", "192.168.1.77");
    auto vpn = _adapter("tun0", "10.8.0.2");
    auto docker = _adapter("docker0", "172.17.0.1", true);

    // The one the default route uses, wherever it is in the list.
    RTF_ASSERT(network_access_address_of("192.168.1.77", {lan, wifi}) == "192.168.1.77");
    // A VPN has the default route: the network's own address all the same.
    RTF_ASSERT(network_access_address_of("10.8.0.2", {vpn, docker, lan}) == "192.168.1.24");
    // No route out, as in a network without a router.
    RTF_ASSERT(network_access_address_of("", {docker, lan, wifi}) == "192.168.1.24");
    RTF_ASSERT(network_access_address_of("", {}) == "");
    // Only the route is known, or only a virtual switch that carries the network (Hyper-V): better than nothing.
    RTF_ASSERT(network_access_address_of("192.168.1.24", {_adapter("vEthernet (LAN)", "192.168.1.24")}) == "192.168.1.24");
}
