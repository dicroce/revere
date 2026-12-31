
#ifndef r_utils_r_socket_h
#define r_utils_r_socket_h

#include "r_utils/interfaces/r_socket_base.h"
#include "r_utils/r_socket_address.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_nullable.h"

#ifdef IS_WINDOWS

    #include <WinSock2.h>
    #include <ws2tcpip.h>
    #include <Iphlpapi.h>

    using sock_t = SOCKET;
    static constexpr sock_t kInvalidSock = INVALID_SOCKET;

    #define SOCKET_SHUT_FLAGS SD_BOTH
    #define SOCKET_SHUT_SEND_FLAGS SD_SEND
    #define SOCKET_SHUT_RECV_FLAGS SD_RECEIVE

#ifdef min
#undef min
#endif
#ifdef max
#undef max
#endif

#else

    #include <sys/types.h>
    #include <sys/socket.h>
    #include <sys/time.h>
    #include <netinet/in.h>
    #include <netdb.h>
    #include <unistd.h>
    #include <arpa/inet.h>

    using sock_t = int;
    static constexpr sock_t kInvalidSock = -1;

    #define SOCKET_SHUT_FLAGS SHUT_RDWR
    #define SOCKET_SHUT_SEND_FLAGS SHUT_WR
    #define SOCKET_SHUT_RECV_FLAGS SHUT_RD

#endif

#include <memory>
#include <map>
#include <mutex>
#include <vector>
#include <algorithm>
#include <atomic>
#include <string.h>
#include <sys/types.h>

class test_r_utils;

namespace r_utils
{

/// The socket ID returned by get_sok_id() is safe to use for the duration of
/// operations on this object, but callers should not cache the ID across
/// potential close() calls from other threads.
class r_raw_socket : public r_socket_base
{
    friend class ::test_r_utils;

public:
    enum r_raw_socket_defaults
    {
        MAX_BACKLOG = 5
    };

    R_API static void socket_startup();
    R_API static void socket_cleanup();

    R_API r_raw_socket();
    R_API r_raw_socket( r_raw_socket&& obj ) noexcept;
    R_API r_raw_socket( const r_raw_socket& ) = delete;
    R_API virtual ~r_raw_socket() noexcept;

    R_API r_raw_socket& operator = ( r_raw_socket&& obj ) noexcept;
    R_API r_raw_socket& operator = ( const r_raw_socket& ) = delete;

    R_API void create( int af );

    R_API virtual void connect( const std::string& host, int port );
    /// Connect, giving up after timeout_ms (0 = wait as long as the OS does).
    /// A blocking connect() ignores SO_SNDTIMEO on Windows and waits ~21 s for
    /// a host that doesn't answer; this connects non-blocking and waits for
    /// at most timeout_ms instead. Throws r_socket_connect_exception.
    R_API void connect( const std::string& host, int port, uint64_t timeout_ms );
    R_API void listen( int backlog = MAX_BACKLOG );
    /// Throws r_socket_in_use_exception when the port is taken.
    R_API void bind( int port, const std::string& ip = "" );
    R_API r_raw_socket accept();

    /// Returns the underlying socket ID.
    /// Thread-safe: protected by instance mutex.
    R_API sock_t get_sok_id() const;

    /// Returns true if the socket is valid (connected/bound).
    /// Thread-safe: protected by instance mutex.
    R_API virtual bool valid() const;

    R_API virtual int send(const void* buf, size_t len);
    R_API virtual int recv(void* buf, size_t len);

    R_API virtual void close();
    /// Ends the connection from another thread and wakes whoever is waiting on it. Once called, wait_till_recv_wont_block()
    /// answers true at once (until create() makes a new socket), so a reader goes on to recv() and sees the end. On
    /// Windows and macOS the wait looks at that flag between short slices, because the system may not wake it.
    R_API virtual void shutdown() override;

    R_API virtual bool wait_till_recv_wont_block( uint64_t& millis ) const;
    R_API virtual bool wait_till_send_wont_block( uint64_t& millis ) const;

    /// True once the peer has closed the connection (or it has failed), without
    /// blocking and without consuming any data: a request handler can call it
    /// to stop working for a client that has given up.
    R_API bool peer_closed() const;

    R_API std::string get_peer_ip() const;
    R_API std::string get_local_ip() const;

protected:
    std::atomic<sock_t> _sok;
    // shutdown() was called on the socket now held: set there, cleared when a new socket is created, and carried with
    // the socket when it is moved.
    std::atomic<bool> _shut {false};
    r_socket_address _addr;
    std::string _host;
};

class r_socket : public r_socket_base
{
    friend class ::test_r_utils;

public:
    enum r_socket_defaults
    {
        MAX_BACKLOG = 5
    };

    R_API inline r_socket() : _sok(), _ioTimeOut(5000) {}
    R_API inline r_socket( r_socket&& obj ) noexcept :
        _sok( std::move(obj._sok) ),
        _ioTimeOut( std::move(obj._ioTimeOut ))
    {
    }

    R_API r_socket( const r_socket& ) = delete;
    R_API inline virtual ~r_socket() noexcept {}

    R_API inline r_socket& operator = ( r_socket&& obj ) noexcept
    {
        if(valid())
            close();

        _sok = std::move(obj._sok);
        _ioTimeOut = std::move(obj._ioTimeOut);
        return *this;
    }

    R_API r_socket& operator = ( const r_socket& ) = delete;

    R_API void set_io_timeout( uint64_t ioTimeOut ) { _ioTimeOut = ioTimeOut; }
    // As r_ssl_server_socket's; there is no handshake here.
    R_API void set_io_timeout( uint64_t ioTimeOut, uint64_t ) { _ioTimeOut = ioTimeOut; }

    R_API inline void create( int af ) { _sok.create(af); }

    R_API virtual void connect( const std::string& host, int port );
    R_API inline void listen( int backlog = MAX_BACKLOG ) { _sok.listen(backlog); }
    R_API inline void bind( int port, const std::string& ip = "" ) { 
        _sok.bind(port, ip ); 
    }
    R_API inline r_socket accept() { auto r = _sok.accept(); r_socket s; s._sok = std::move(r); return s; }

    R_API inline sock_t get_sok_id() const { return _sok.get_sok_id(); }

    R_API inline virtual bool valid() const { return _sok.valid(); }

    R_API virtual int send( const void* buf, size_t len );

    R_API virtual int recv( void* buf, size_t len );

    R_API inline void close() { _sok.close(); }
    R_API inline void shutdown() override { _sok.shutdown(); }

    R_API inline virtual bool wait_till_recv_wont_block( uint64_t& millis ) const { return _sok.wait_till_recv_wont_block(millis); }
    R_API inline virtual bool wait_till_send_wont_block( uint64_t& millis ) const { return _sok.wait_till_send_wont_block(millis); }
    R_API inline bool peer_closed() const { return _sok.peer_closed(); }

    R_API inline std::string get_peer_ip() const { return _sok.get_peer_ip(); }
    R_API inline std::string get_local_ip() const { return _sok.get_local_ip(); }

private:
    r_raw_socket _sok;
    uint64_t _ioTimeOut;
};

class r_socket_connect_exception : public r_exception
{
public:
    R_API r_socket_connect_exception(const char* msg, ...);
    R_API virtual ~r_socket_connect_exception() noexcept {}
};

class r_socket_exception : public r_exception
{
public:
    R_API r_socket_exception(const char* msg, ...);
    R_API virtual ~r_socket_exception() noexcept {}
};

// bind() or listen() on a port that can't be had: taken, or on Windows also not allowed (WSAEACCES). That second one means
// another program holds it for itself alone, or Windows keeps the port back (for Hyper-V, WSL or Docker): code() tells which
// of the two errors it was, so nobody blames another program without knowing.
class r_socket_in_use_exception : public r_socket_exception
{
public:
    R_API r_socket_in_use_exception(const std::string& msg, int code) : r_socket_exception("%s", msg.c_str()), _code(code) {}
    R_API virtual ~r_socket_in_use_exception() noexcept {}
    // The system's own error: errno, or WSAGetLastError() on Windows.
    int code() const noexcept { return _code; }
    // Certain that somebody has the port, rather than perhaps only not allowed.
    R_API bool taken() const noexcept;
private:
    int _code;
};

namespace r_networking
{

R_API int r_send(r_socket_base& sok, const void* buf, size_t len, uint64_t millis = 5000);

R_API int r_recv(r_socket_base& sok, void* buf, size_t len, uint64_t millis = 5000);

R_API std::vector<std::string> r_resolve( int type, const std::string& name );

R_API std::vector<uint8_t> r_get_hardware_address(const std::string& ifname);

R_API std::string r_get_device_uuid(const std::string& ifname);

R_API uint16_t r_ntohs(uint16_t x);

R_API uint16_t r_htons(uint16_t x);

R_API uint32_t r_ntohl(uint32_t x);

R_API uint32_t r_htonl(uint32_t x);

R_API uint64_t r_ntohll(uint64_t x);

R_API uint64_t r_htonll(uint64_t x);

struct r_adapter_info
{
    std::string name;          // interface name (e.g., "eth0", "Ethernet")
    std::string ipv4_addr;     // IPv4 address as string
    std::string ipv4_netmask;  // IPv4 netmask as string, e.g. "255.255.255.0" (empty if unknown)
    bool is_virtual = false;   // host-only virtual adapter (WSL, Hyper-V internal, VMware/VirtualBox host-only, docker)
};

// Returns network adapters that are: UP, not loopback, multicast capable, and have an IPv4 address
R_API std::vector<r_adapter_info> r_get_adapters();

// A line that names the computer's usable network addresses (r_get_adapters() without the virtual ones, sorted), so two
// calls differ when an interface came or went or an address changed (Wi-Fi to Ethernet, a new DHCP lease). Empty with
// no network.
R_API std::string r_network_signature();

// The same from a list of adapters. Left out, because a camera's network is never one of them: those r_get_adapters() marks
// virtual, VPN and tunnel links (utun, tun, tap, wg, tailscale, ppp, ipsec, gif, stf), a VM host's bridge (bridge, as on a
// Mac running a VM), awdl and llw, Windows adapters named for a VPN or a virtual switch, and anything with a /32 netmask
// (a point-to-point address). Starting a VPN or a VM must not end every camera's session.
R_API std::string r_network_signature_of(const std::vector<r_adapter_info>& adapters);

// Enumerate the usable host addresses on the IPv4 subnet described by (ipv4_addr,
// netmask), excluding the network and broadcast addresses. Returns an empty vector
// if the inputs are invalid or the host count would exceed max_hosts (so callers
// don't accidentally sweep a huge subnet). Used for unicast ONVIF discovery of
// cameras that don't answer multicast probes.
R_API std::vector<std::string> r_ipv4_subnet_hosts(const std::string& ipv4_addr, const std::string& netmask, size_t max_hosts);

// The IPv4 address of this computer that the OS would send from to reach remote_ip (a UDP connect, which sends
// nothing, picks the route). Empty if remote_ip isn't an IPv4 literal, there's no route, or the answer is the
// wildcard or a loopback address.
R_API std::string r_local_ip_for(const std::string& remote_ip);

// Whether ipv4 is one of this computer's own addresses, on any adapter (a UDP bind, which sends nothing). Also true when
// that can't be told: only text that isn't an IPv4 address, or the system's answer that it isn't one of its own, is a no.
R_API bool r_is_own_ip(const std::string& ipv4);

// A MAC address as "aa:bb:cc:dd:ee:ff" (lower case, colons, two digits each)
// from any common spelling: colons or dashes, either case, single-digit groups
// as macOS's arp prints them ("0:1b:2:..."). Null for anything else, and for
// all-zero or broadcast addresses (an incomplete neighbour entry).
R_API r_nullable<std::string> r_normalize_mac(const std::string& text);

// The MAC address for ipv4 in Linux's /proc/net/arp text (its header line,
// then "IP address  HW type  Flags  HW address  Mask  Device" rows). Null when
// there's no complete entry for it.
R_API r_nullable<std::string> r_parse_proc_net_arp(const std::string& text, const std::string& ipv4);

// The MAC address the OS has for a host on a local network, from its
// neighbour (ARP) table: /proc/net/arp on Linux, the routing table on macOS,
// GetIpNetTable2 on Windows. The table only has hosts it has talked to
// recently, so talk to the host first. Null when there's no entry, or on any
// error; it never throws.
R_API r_nullable<std::string> r_arp_lookup(const std::string& ipv4);

}

}

#endif
