
#include "r_utils/r_socket.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_md5.h"
#include <cstring>

#ifdef IS_LINUX
#include <ifaddrs.h>
#include <linux/if.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#endif

#ifdef IS_MACOS
#include <ifaddrs.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <sys/ioctl.h>
#include <sys/time.h>
#endif

#ifndef IS_WINDOWS
#include <fcntl.h>
#include <errno.h>
#include <poll.h>
#endif

using namespace r_utils;
using namespace std;

static const int POLL_NFDS = 1;

#ifndef IS_WINDOWS
// Waits for a socket to be readable or writable. select() cannot: its fd_set holds descriptors below FD_SETSIZE (1024)
// only, and a recorder with a few dozen cameras has more open than that, so FD_SET on a high descriptor wrote past the
// set and smashed the stack. Returns the number of ready sockets (0 on timeout, -1 on error), as select() did.
static int _wait_for_socket(int sok, short events, uint64_t millis)
{
    struct pollfd p;
    p.fd = sok;
    p.events = events;
    p.revents = 0;
    return poll(&p, POLL_NFDS, (int)(millis > 2000000000ULL ? 2000000000ULL : millis));
}
#endif

void r_raw_socket::socket_startup()
{
#ifdef IS_WINDOWS
    WORD wVersionRequested;
    WSADATA wsaData;
    int err;

    wVersionRequested = MAKEWORD( 2, 2 );

    err = WSAStartup( wVersionRequested, &wsaData );
    if ( err != 0 )
        R_STHROW( r_socket_exception, ( "Unable to load WinSock DLL"));

    if ( LOBYTE( wsaData.wVersion ) != 2 ||
         HIBYTE( wsaData.wVersion ) != 2 )
    {
        R_STHROW( r_socket_exception, ( "Unable to load WinSock DLL"));
    }
#endif
}

void r_raw_socket::socket_cleanup()
{
#ifdef WIN32
    WSACleanup();
#endif
}

r_raw_socket::r_raw_socket() :
    _sok( kInvalidSock ),
    _addr( 0 ),
    _host()
{
}

r_raw_socket::r_raw_socket(r_raw_socket&& obj) noexcept
    : _sok(kInvalidSock),
      _addr(0),     // dummy init; will be overwritten
      _host()
{
    // Atomically steal the socket from obj
    const sock_t stolen = obj._sok.exchange(kInvalidSock, std::memory_order_acq_rel);
    _sok.store(stolen, std::memory_order_release);
    _shut.store(obj._shut.exchange(false, std::memory_order_acq_rel), std::memory_order_release);

    _addr = std::move(obj._addr);
    _host = std::move(obj._host);

    // Optional: leave moved-from object in a tidy state
    obj._host = std::string();
}

r_raw_socket::~r_raw_socket() noexcept
{
    if( valid() )
        close();
}

r_raw_socket& r_raw_socket::operator=(r_raw_socket&& obj) noexcept
{
    if (this == &obj)
        return *this;

    if (valid())
        close();

    // Atomically steal the socket from obj
    const sock_t stolen = obj._sok.exchange(kInvalidSock, std::memory_order_acq_rel);
    _sok.store(stolen, std::memory_order_release);
    _shut.store(obj._shut.exchange(false, std::memory_order_acq_rel), std::memory_order_release);

    _addr = std::move(obj._addr);
    _host = std::move(obj._host);
    obj._host = std::string();
    return *this;
}

void r_raw_socket::create( int af )
{
    _sok = (sock_t) ::socket( af, SOCK_STREAM, 0 );
    // A new socket has not been shut down, whatever the one before it went through.
    _shut.store(false, std::memory_order_release);

    if( _sok == kInvalidSock )
        R_STHROW( r_socket_exception, ("Unable to create socket.") );

    int on = 1;
#ifdef IS_WINDOWS
    // On Windows, SO_REUSEADDR lets a second socket bind a port another one is
    // already listening on, so a server could silently share a port that's taken,
    // and r_server_threaded::stop()'s wake-up connect could land on the other
    // listener and never return. SO_EXCLUSIVEADDRUSE refuses the bind instead.
    // (Windows rebinds a port in TIME_WAIT without any option, which is all
    // SO_REUSEADDR is for on POSIX.)
    if( ::setsockopt( (sock_t)_sok, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&on, sizeof(int) ) < 0 )
        R_STHROW( r_socket_exception, ("Unable to configure socket.") );
#else
    if( ::setsockopt( (sock_t)_sok, SOL_SOCKET, SO_REUSEADDR, (const char*)&on, sizeof(int) ) < 0 )
        R_STHROW( r_socket_exception, ("Unable to configure socket.") );
#endif
}

void r_raw_socket::connect( const string& host, int port )
{
    if( !valid() )
        create( r_socket_address::get_address_family(host) );

    _host = host;

    _addr.set_address( host, port );

    int err = ::connect( _sok, _addr.get_sock_addr(), _addr.sock_addr_size());

	if (err < 0)
	{
		if(valid())
			R_STHROW(r_socket_connect_exception, ("Unable to connect to %s:%d.", _host.c_str(), port));
	}
}

static void _set_blocking( sock_t sok, bool blocking )
{
#ifdef IS_WINDOWS
    u_long non_blocking = blocking ? 0 : 1;
    ioctlsocket( sok, FIONBIO, &non_blocking );
#else
    int flags = fcntl( sok, F_GETFL, 0 );
    if( flags >= 0 )
        fcntl( sok, F_SETFL, blocking ? (flags & ~O_NONBLOCK) : (flags | O_NONBLOCK) );
#endif
}

void r_raw_socket::connect( const string& host, int port, uint64_t timeout_ms )
{
    if( timeout_ms == 0 )
    {
        connect( host, port );
        return;
    }

    if( !valid() )
        create( r_socket_address::get_address_family(host) );

    _host = host;

    _addr.set_address( host, port );

    sock_t sok = _sok;
    _set_blocking( sok, false );

    int err = ::connect( sok, _addr.get_sock_addr(), _addr.sock_addr_size() );

    if( err < 0 )
    {
#ifdef IS_WINDOWS
        bool pending = WSAGetLastError() == WSAEWOULDBLOCK;
#else
        bool pending = errno == EINPROGRESS;
#endif
        bool connected = false;
        if( pending )
        {
#ifdef IS_WINDOWS
            // Writable once connected; Windows reports a failed connect as an exception.
            fd_set write_fds, except_fds;
            FD_ZERO( &write_fds );
            FD_ZERO( &except_fds );
            FD_SET( sok, &write_fds );
            FD_SET( sok, &except_fds );

            struct timeval tv;
            tv.tv_sec = (long)(timeout_ms / 1000);
            tv.tv_usec = (long)((timeout_ms % 1000) * 1000);

            int n = select( (int)(sok + 1), NULL, &write_fds, &except_fds, &tv );
            if( n > 0 )
            {
                int so_error = 0;
                socklen_t len = sizeof(so_error);
                if( getsockopt( sok, SOL_SOCKET, SO_ERROR, (char*)&so_error, &len ) == 0 && so_error == 0 &&
                    FD_ISSET( sok, &write_fds ) )
                    connected = true;
            }
#else
            // Writable once connected; a failed connect also wakes the wait, and its error is in SO_ERROR.
            int n = _wait_for_socket( sok, POLLOUT, (uint64_t)timeout_ms );
            if( n > 0 )
            {
                int so_error = 0;
                socklen_t len = sizeof(so_error);
                if( getsockopt( sok, SOL_SOCKET, SO_ERROR, (char*)&so_error, &len ) == 0 && so_error == 0 )
                    connected = true;
            }
#endif
            else if( n == 0 )
            {
                _set_blocking( sok, true );
                if( valid() )
                    R_STHROW( r_socket_connect_exception, ("Timed out connecting to %s:%d.", _host.c_str(), port) );
                return;
            }
        }

        if( !connected )
        {
            _set_blocking( sok, true );
            if( valid() )
                R_STHROW( r_socket_connect_exception, ("Unable to connect to %s:%d.", _host.c_str(), port) );
            return;
        }
    }

    _set_blocking( sok, true );
}

bool r_socket_in_use_exception::taken() const noexcept
{
#ifdef IS_WINDOWS
    return _code == WSAEADDRINUSE;
#else
    return _code == EADDRINUSE;
#endif
}

void r_raw_socket::listen( int backlog )
{
    if( ::listen( _sok, backlog ) < 0 )
    {
#ifdef IS_WINDOWS
        const int e = ::WSAGetLastError();
        const bool in_use = e == WSAEADDRINUSE;
#else
        const int e = errno;
        const bool in_use = e == EADDRINUSE;
#endif
        if( in_use )
            throw r_socket_in_use_exception( "Unable to listen on bound port: it's taken.", e );
        R_STHROW( r_socket_exception, ( "Unable to listen on bound port") );
    }
}

void r_raw_socket::bind( int port, const string& ip )
{
    _addr.set_address( ip, port );

    if( !valid() )
        create( _addr.address_family() );

    if( ::bind( _sok, _addr.get_sock_addr(), _addr.sock_addr_size() ) )
    {
        // Which port, and why: one already taken is the usual case, and says what to look for.
#ifdef IS_WINDOWS
        const int e = ::WSAGetLastError();
        const bool in_use = e == WSAEADDRINUSE || e == WSAEACCES;
        const std::string why = in_use
            ? r_string_utils::format("taken or not allowed, WSA error %d", e) : r_string_utils::format("WSA error %d", e);
#else
        const int e = errno;
        const bool in_use = e == EADDRINUSE;
        const std::string why = strerror(e);
#endif
        const std::string msg = r_string_utils::format("Unable to bind %s port %d (%s).", ip.empty() ? "any address" : ip.c_str(), port, why.c_str());
        if( in_use )
            throw r_socket_in_use_exception( msg, e );
        R_STHROW( r_socket_exception, ( "%s", msg.c_str() ) );
    }
}

r_raw_socket r_raw_socket::accept()
{
    if( _sok == kInvalidSock )
        R_STHROW( r_socket_exception, ( "Unable to accept() on uninitialized socket." ));

    r_raw_socket clientSocket;

    sock_t clientSok = kInvalidSock;
    socklen_t addrLength = _addr.sock_addr_size();

    clientSok = (sock_t)::accept(_sok,
                              _addr.get_sock_addr(),
                              &addrLength );

    // Since the socket can be closed by another thread while we were waiting in accept(),
    // we only throw here if _sok is still a valid fd.
    if( valid() && clientSok == kInvalidSock )
        R_STHROW( r_socket_exception, ( "Unable to accept inbound connection."));

    clientSocket._sok = clientSok;

    return clientSocket;
}

#if !defined MSG_NOSIGNAL
# define MSG_NOSIGNAL 0
#endif

int r_raw_socket::send( const void* buf, size_t len )
{
    return (int)::send(_sok, (char*)buf, (int)len, MSG_NOSIGNAL);
}

int r_raw_socket::recv( void* buf, size_t len )
{
    return (int)::recv(_sok, (char*)buf, (int)len, 0);
}

void r_raw_socket::close()
{
    // Atomically grab the socket and invalidate it
    sock_t s = _sok.exchange(kInvalidSock, std::memory_order_acq_rel);

    // If someone already closed it, nothing to do
    if (s == kInvalidSock)
        return;

    // shutdown() will Wake anyone blocked in select()/send()/recv()
#ifdef IS_WINDOWS
    ::shutdown(s, SD_BOTH);
    int rc = ::closesocket(s);
    if (rc == SOCKET_ERROR) {
        int wsa = ::WSAGetLastError();
        R_LOG_WARNING("closesocket failed, WSA=%d", wsa);
    }
#else
    ::shutdown(s, SHUT_RDWR);
    if (::close(s) < 0) {
        R_LOG_WARNING("close failed, errno=%d", errno);
    }
#endif
}

void r_raw_socket::shutdown()
{
    sock_t s = _sok.load(std::memory_order_acquire);
    if (s == kInvalidSock)
        return;
    // Before the shutdown itself, so a waiter that the shutdown wakes (or that looks between its slices) sees it.
    _shut.store(true, std::memory_order_release);
#ifdef IS_WINDOWS
    ::shutdown(s, SD_BOTH);
#else
    ::shutdown(s, SHUT_RDWR);
#endif
}

sock_t r_raw_socket::get_sok_id() const
{
    return _sok;
}

bool r_raw_socket::valid() const
{
    return (_sok != kInvalidSock) ? true : false;
}

bool r_raw_socket::wait_till_recv_wont_block( uint64_t& millis ) const
{
    // Get socket ID under lock, then release before blocking on select()
    sock_t sok = _sok;
    if(sok == kInvalidSock)
        return false;

    auto before = std::chrono::steady_clock::now();

#if defined(IS_WINDOWS) || defined(IS_MACOS)
    // A thread stopping this one would wait out the whole timeout here. On Windows shutdown() doesn't wake a select().
    // On macOS it does wake a poll(), but not when close() comes right behind it, as in close() above. Wait in slices
    // instead, and answer "won't block" as soon as shutdown() has been called: the caller's recv() then sees the end of
    // the connection, as it does after the wake-up on Linux.
    int fds_with_data = 0;
    uint64_t left = millis;
    for(;;)
    {
        // The socket this wait started on was closed (or the object went on to another one): stop, and don't wait on
        // a handle that may now be someone else's. The check after the loop answers false.
        if(_sok.load(std::memory_order_acquire) != sok)
        {
            fds_with_data = 0;
            break;
        }

        if(_shut.load(std::memory_order_acquire))
        {
            fds_with_data = 1;
            break;
        }

        const uint64_t slice = (left < 100) ? left : 100;
#ifdef IS_WINDOWS
        struct timeval slice_timeout;
        slice_timeout.tv_sec = (uint32_t)(slice / 1000);
        slice_timeout.tv_usec = (uint32_t)((slice % 1000) * 1000);

        fd_set recv_fds;
        FD_ZERO(&recv_fds);
        FD_SET((int)sok, &recv_fds);

        fds_with_data = select((int)(sok + 1), &recv_fds, NULL, NULL, &slice_timeout);
#else
        fds_with_data = _wait_for_socket(sok, POLLIN, slice);
#endif

        if(fds_with_data != 0 || slice >= left)
            break;

        left -= slice;
    }
#else
    auto fds_with_data = _wait_for_socket(sok, POLLIN, millis);
#endif

    auto after = std::chrono::steady_clock::now();

    // Check if socket was closed while we were waiting
    if(_sok == kInvalidSock)
        return false;

    uint64_t elapsed_millis = std::chrono::duration_cast<std::chrono::milliseconds>(after - before).count();

    millis -= (elapsed_millis >= millis) ? millis : elapsed_millis;

    return (fds_with_data > 0) ? true : false;
}

bool r_raw_socket::peer_closed() const
{
    sock_t sok = _sok;
    if(sok == kInvalidSock)
        return true;

    // Readable with nothing to read means the peer sent FIN (or the connection
    // failed). Readable with data (say, a pipelined request) means it's still
    // there; MSG_PEEK leaves that data in place.
    uint64_t millis = 0;
    if(!wait_till_recv_wont_block(millis))
        return false;

    char b;
    auto n = ::recv(sok, &b, 1, MSG_PEEK);
    return n <= 0;
}

bool r_raw_socket::wait_till_send_wont_block( uint64_t& millis ) const
{
    // Get socket ID under lock, then release before blocking on select()
    sock_t sok = _sok;
    if(sok == kInvalidSock)
        return false;

    auto before = std::chrono::steady_clock::now();

#ifdef IS_WINDOWS
    struct timeval send_timeout;
    send_timeout.tv_sec = (uint32_t)(millis / 1000);
    send_timeout.tv_usec = (uint32_t)((millis % 1000) * 1000);

    fd_set send_fds;
    FD_ZERO(&send_fds);
    FD_SET((int)sok, &send_fds);

    auto fds_with_data = select((int)(sok + 1), NULL, &send_fds, NULL, &send_timeout);
#else
    auto fds_with_data = _wait_for_socket(sok, POLLOUT, millis);
#endif

    auto after = std::chrono::steady_clock::now();

    // Check if socket was closed while we were waiting
    if(_sok == kInvalidSock)
        return false;

    uint64_t elapsed_millis = std::chrono::duration_cast<std::chrono::milliseconds>(after - before).count();

    millis -= (elapsed_millis >= millis) ? millis : elapsed_millis;

    return (fds_with_data > 0) ? true : false;
}

string r_raw_socket::get_peer_ip() const
{
    struct sockaddr_storage peer;
    int peerLength = sizeof(peer);

    if ( getpeername(_sok,(sockaddr*)&peer,(socklen_t*)&peerLength) < 0 )
    {
        R_LOG_WARNING("Unable to get peer ip.");
        return string();
    }

    return r_socket_address::address_to_string((sockaddr*)&peer, (socklen_t)peerLength);
}

string r_raw_socket::get_local_ip() const
{
    struct sockaddr_storage local;
    int addrLength = sizeof(local);

    if ( getsockname(_sok, (sockaddr*)&local, (socklen_t*)&addrLength) < 0 )
    {
        R_LOG_WARNING("Unable to get local ip.");
        return "";
    }

    return r_socket_address::address_to_string((sockaddr*)&local, (socklen_t)addrLength);
}

void r_socket::connect( const string& host, int port )
{
    if( !valid() )
        create( r_socket_address::get_address_family(host) );

    timeval connect_timeout;
    connect_timeout.tv_sec = (long)(_ioTimeOut / 1000);
    connect_timeout.tv_usec = (long)((_ioTimeOut % 1000) * 1000);

    if( ::setsockopt( (sock_t)_sok.get_sok_id(), SOL_SOCKET, SO_RCVTIMEO, (const char*)&connect_timeout, sizeof(connect_timeout) ) < 0 )
        R_STHROW( r_socket_exception, ("Unable to configure socket.") );

    if( ::setsockopt( (sock_t)_sok.get_sok_id(), SOL_SOCKET, SO_SNDTIMEO, (const char*)&connect_timeout, sizeof(connect_timeout) ) < 0 )
        R_STHROW( r_socket_exception, ("Unable to configure socket.") );

    // The timeouts above don't cover connect() itself on Windows.
    _sok.connect(host, port, _ioTimeOut);
}

int r_socket::send( const void* buf, size_t len )
{
    return _sok.send(buf, len);
}

int r_socket::recv( void* buf, size_t len )
{
    return _sok.recv(buf, len);
}

r_socket_connect_exception::r_socket_connect_exception(const char* msg, ...) :
    r_exception()
{
    va_list args;
    va_start(args, msg);
    _msg = r_string_utils::format(msg, args);
    va_end(args);
}

r_socket_exception::r_socket_exception(const char* msg, ...) :
    r_exception()
{
    va_list args;
    va_start(args, msg);
    _msg = r_string_utils::format(msg, args);
    va_end(args);
}

int r_utils::r_networking::r_send(r_socket_base& sok, const void* buf, size_t len, uint64_t millis)
{
    int bytesToSend = (int)len;
    const uint8_t* reader = (uint8_t*)buf;

    while(sok.valid() && bytesToSend > 0 && millis > 0)
    {
        if(sok.wait_till_send_wont_block(millis))
        {
            int bytesJustSent = sok.send(reader, bytesToSend);
            if(bytesJustSent <= 0)
            {
                return (int)(len - bytesToSend);
            }
            else
            {
                reader += bytesJustSent;
                bytesToSend -= bytesJustSent;
            }
        }
        else R_STHROW(r_socket_exception, ("send timeout"));
    }
    
    return (int)(len - bytesToSend);
}

int r_utils::r_networking::r_recv(r_socket_base& sok, void* buf, size_t len, uint64_t millis)
{
    int bytesToRecv = (int)len;
    uint8_t* writer = (uint8_t*)buf;

    while(sok.valid() && bytesToRecv > 0 && millis > 0)
    {
        if(sok.wait_till_recv_wont_block(millis))
        {
            int bytesJustRecv = sok.recv(writer, bytesToRecv);
            if(bytesJustRecv <= 0)
            {
                return (int)(len - bytesToRecv);
            }
            else
            {
                writer += bytesJustRecv;
                bytesToRecv -= bytesJustRecv;
            }
        }
        else R_STHROW(r_socket_exception, ("recv timeout"));
    }

    return (int)(len - bytesToRecv);
}

vector<string> r_utils::r_networking::r_resolve( int type, const string& name )
{
    vector<string> addresses;

    struct addrinfo hints, *addrInfo = nullptr;
    memset( &hints, 0, sizeof( hints ) );
    hints.ai_family = AF_UNSPEC;
    hints.ai_flags = AI_CANONNAME;// | AI_NUMERICHOST;

    int err = getaddrinfo( name.c_str(), 0, &hints, &addrInfo );
    if (err)
        R_STHROW( r_socket_exception, ("Failed to resolve address by hostname.") );

    for( struct addrinfo* cur = addrInfo; cur != 0; cur = cur->ai_next )
    {
        // We're only interested in IPv4 and IPv6
        if( (cur->ai_family != AF_INET) && (cur->ai_family != AF_INET6) )
            continue;

        if( cur->ai_addr->sa_family == type )
            addresses.push_back( r_socket_address::address_to_string(cur->ai_addr, (socklen_t)cur->ai_addrlen) );
    }

    freeaddrinfo( addrInfo );

    return addresses;
}

vector<uint8_t> r_utils::r_networking::r_get_hardware_address(
    const string&
#if defined(IS_LINUX) || defined(IS_MACOS)
    ifname
#endif
)
{
    vector<uint8_t> buffer(6);

#ifdef IS_WINDOWS
    // Get the first active network adapter's MAC address
    ULONG bufferSize = 15000;  // Recommended initial size
    vector<uint8_t> adapterInfoBuffer(bufferSize);

    PIP_ADAPTER_INFO pAdapterInfo =
        reinterpret_cast<PIP_ADAPTER_INFO>(adapterInfoBuffer.data());
    DWORD result = GetAdaptersInfo(pAdapterInfo, &bufferSize);

    if (result == ERROR_BUFFER_OVERFLOW)
    {
        adapterInfoBuffer.resize(bufferSize);
        pAdapterInfo =
            reinterpret_cast<PIP_ADAPTER_INFO>(adapterInfoBuffer.data());
        result = GetAdaptersInfo(pAdapterInfo, &bufferSize);
    }

    if (result != NO_ERROR)
        R_THROW(("Unable to query network adapters."));

    // Find the first active adapter with a non-zero MAC
    for (PIP_ADAPTER_INFO pAdapter = pAdapterInfo;
         pAdapter;
         pAdapter = pAdapter->Next)
    {
        // Skip loopback and inactive adapters
        if (pAdapter->Type != MIB_IF_TYPE_LOOPBACK &&
            pAdapter->AddressLength == 6)
        {
            bool isZero = true;
            for (UINT i = 0; i < 6; i++)
            {
                if (pAdapter->Address[i] != 0)
                {
                    isZero = false;
                    break;
                }
            }

            if (!isZero)
            {
                memcpy(buffer.data(), pAdapter->Address, 6);
                return buffer;
            }
        }
    }

    // No valid adapter found -> fall through and throw below
#endif

#ifdef IS_LINUX
    string interface_name = ifname;

    // If no interface specified, find the first active non-loopback interface
    if (interface_name.empty())
    {
        auto adapters = r_get_adapters();
        if (adapters.empty())
            R_THROW(("No active network interfaces found."));
        interface_name = adapters[0].name;
    }

    int fd = socket(PF_INET, SOCK_DGRAM, IPPROTO_IP);
    if (fd < 0)
        R_THROW(("Unable to create datagram socket."));

    struct ifreq s{};
    std::snprintf(s.ifr_name, IFNAMSIZ, "%s", interface_name.c_str());

    if (ioctl(fd, SIOCGIFHWADDR, &s) < 0)
    {
        close(fd);
        R_THROW(("Unable to query MAC address for interface: %s", interface_name.c_str()));
    }

    close(fd);

    memcpy(buffer.data(), &s.ifr_addr.sa_data[0], 6);
    return buffer;
#endif

#ifdef IS_MACOS
    // macOS uses getifaddrs to get MAC address
    struct ifaddrs* iflist = nullptr;
    if (getifaddrs(&iflist) == 0 && iflist)
    {
        for (struct ifaddrs* cur = iflist; cur; cur = cur->ifa_next)
        {
            if (cur->ifa_addr &&
                cur->ifa_addr->sa_family == AF_LINK)
            {
                // If ifname is empty, find first active non-loopback interface
                // Otherwise, match the specific interface name
                if (ifname.empty() ||
                    strcmp(cur->ifa_name, ifname.c_str()) == 0)
                {
                    // Skip loopback interface
                    if (cur->ifa_flags & IFF_LOOPBACK)
                        continue;

                    auto* sdl =
                        reinterpret_cast<struct sockaddr_dl*>(cur->ifa_addr);

                    if (sdl->sdl_alen < 6)
                        continue;

                    unsigned char* mac =
                        reinterpret_cast<unsigned char*>(LLADDR(sdl));

                    // Check if MAC is non-zero
                    bool isZero = true;
                    for (int i = 0; i < 6; i++)
                    {
                        if (mac[i] != 0)
                        {
                            isZero = false;
                            break;
                        }
                    }

                    if (!isZero)
                    {
                        memcpy(buffer.data(), mac, 6);
                        freeifaddrs(iflist);
                        return buffer;
                    }
                }
            }
        }
        freeifaddrs(iflist);
    }
#endif

    R_THROW(("Unable to query MAC address."));
}

string r_utils::r_networking::r_get_device_uuid(const std::string& ifname)
{
    auto hwaddr = r_get_hardware_address(ifname);

    r_md5 h;
    h.update(&hwaddr[0], 6);
    h.finalize();

    vector<uint8_t> buffer(32);
    h.get(&buffer[0]);
    // 6957a8f7-f1ab-4e87-9377-62cea97766f5
    return r_string_utils::format("%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                            buffer[0], buffer[1], buffer[2], buffer[3], buffer[4], buffer[5], buffer[6], buffer[7],
                            buffer[8], buffer[9], buffer[10], buffer[11], buffer[12], buffer[13], buffer[14], buffer[15]);
}

uint16_t r_utils::r_networking::r_ntohs(uint16_t x)
{
    return ntohs(x);
}

uint16_t r_utils::r_networking::r_htons(uint16_t x)
{
    return htons(x);
}

uint32_t r_utils::r_networking::r_ntohl(uint32_t x)
{
    return ntohl(x);
}

uint32_t r_utils::r_networking::r_htonl(uint32_t x)
{
    return htonl(x);
}

uint64_t r_utils::r_networking::r_ntohll(uint64_t x)
{
    return (((uint64_t) ntohl(x & 0xFFFFFFFF)) << 32LL) + ntohl(x >> 32);
}

uint64_t r_utils::r_networking::r_htonll(uint64_t x)
{
    return (((uint64_t) htonl(x & 0xFFFFFFFF)) << 32LL) + htonl(x >> 32);
}

vector<r_networking::r_adapter_info> r_utils::r_networking::r_get_adapters()
{
    vector<r_adapter_info> adapters;

#ifdef IS_WINDOWS
    ULONG bufferSize = 15000;
    vector<uint8_t> buffer(bufferSize);

    PIP_ADAPTER_ADDRESSES pAddresses = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(&buffer[0]);

    // GAA_FLAG_INCLUDE_PREFIX is needed for proper address info; gateways feed is_virtual.
    ULONG flags = GAA_FLAG_INCLUDE_PREFIX | GAA_FLAG_INCLUDE_GATEWAYS;
    DWORD result = GetAdaptersAddresses(AF_INET, flags, nullptr, pAddresses, &bufferSize);

    if (result == ERROR_BUFFER_OVERFLOW)
    {
        buffer.resize(bufferSize);
        pAddresses = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(&buffer[0]);
        result = GetAdaptersAddresses(AF_INET, flags, nullptr, pAddresses, &bufferSize);
    }

    if (result != NO_ERROR)
        return adapters;

    for (PIP_ADAPTER_ADDRESSES pAdapter = pAddresses; pAdapter != nullptr; pAdapter = pAdapter->Next)
    {
        // Check if adapter is UP
        if (pAdapter->OperStatus != IfOperStatusUp)
            continue;

        // Skip loopback
        if (pAdapter->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
            continue;

        // Check for multicast capability (not NoMulticast)
        if (pAdapter->Flags & IP_ADAPTER_NO_MULTICAST)
            continue;

        // A hypervisor adapter with no default gateway is a host-only / NAT network
        // (WSL, Default Switch, VMware VMnet, VirtualBox host-only). A Hyper-V external
        // switch carries the real LAN and has a gateway, so it is not virtual here.
        bool is_virtual = false;
        if (pAdapter->FirstGatewayAddress == nullptr && pAdapter->Description != nullptr)
        {
            std::wstring desc = pAdapter->Description;
            is_virtual = desc.find(L"Hyper-V Virtual") != std::wstring::npos ||
                         desc.find(L"VMware Virtual") != std::wstring::npos ||
                         desc.find(L"VirtualBox") != std::wstring::npos;
        }

        // Look for IPv4 unicast addresses
        for (PIP_ADAPTER_UNICAST_ADDRESS pUnicast = pAdapter->FirstUnicastAddress;
             pUnicast != nullptr;
             pUnicast = pUnicast->Next)
        {
            if (pUnicast->Address.lpSockaddr->sa_family == AF_INET)
            {
                sockaddr_in* sa_in = reinterpret_cast<sockaddr_in*>(pUnicast->Address.lpSockaddr);
                char ipStr[INET_ADDRSTRLEN];
                inet_ntop(AF_INET, &sa_in->sin_addr, ipStr, INET_ADDRSTRLEN);

                r_adapter_info info;
                // Convert wide string adapter name to narrow string
                int len = WideCharToMultiByte(CP_UTF8, 0, pAdapter->FriendlyName, -1, nullptr, 0, nullptr, nullptr);
                if (len > 0)
                {
                    vector<char> nameBuf(len);
                    WideCharToMultiByte(CP_UTF8, 0, pAdapter->FriendlyName, -1, &nameBuf[0], len, nullptr, nullptr);
                    info.name = &nameBuf[0];
                }
                info.ipv4_addr = ipStr;
                info.is_virtual = is_virtual;
                // OnLinkPrefixLength is populated because we pass GAA_FLAG_INCLUDE_PREFIX.
                {
                    ULONG prefix = pUnicast->OnLinkPrefixLength;
                    if (prefix <= 32)
                    {
                        uint32_t mask = (prefix == 0) ? 0 : htonl(0xFFFFFFFFu << (32 - prefix));
                        struct in_addr nm; nm.s_addr = mask;
                        char nmStr[INET_ADDRSTRLEN];
                        if (inet_ntop(AF_INET, &nm, nmStr, INET_ADDRSTRLEN))
                            info.ipv4_netmask = nmStr;
                    }
                }
                adapters.push_back(info);
            }
        }
    }
#endif

#if defined(IS_LINUX) || defined(IS_MACOS)
    struct ifaddrs* iflist = nullptr;
    if (getifaddrs(&iflist) != 0)
        return adapters;

    for (struct ifaddrs* ifa = iflist; ifa != nullptr; ifa = ifa->ifa_next)
    {
        // Skip if no address
        if (ifa->ifa_addr == nullptr)
            continue;

        // Only interested in IPv4
        if (ifa->ifa_addr->sa_family != AF_INET)
            continue;

        // Check if interface is UP
        if (!(ifa->ifa_flags & IFF_UP))
            continue;

        // Skip loopback
        if (ifa->ifa_flags & IFF_LOOPBACK)
            continue;

        // Check for multicast capability
        if (!(ifa->ifa_flags & IFF_MULTICAST))
            continue;

        sockaddr_in* sa_in = reinterpret_cast<sockaddr_in*>(ifa->ifa_addr);
        char ipStr[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &sa_in->sin_addr, ipStr, INET_ADDRSTRLEN);

        r_adapter_info info;
        info.name = ifa->ifa_name;
        info.ipv4_addr = ipStr;
        {
            // Host-only bridges and links created by container runtimes and hypervisors.
            static const char* virtual_prefixes[] = {"docker", "br-", "veth", "virbr", "vmnet", "vboxnet"};
            for (auto p : virtual_prefixes)
                if (info.name.rfind(p, 0) == 0)
                    info.is_virtual = true;
        }
        if (ifa->ifa_netmask != nullptr && ifa->ifa_netmask->sa_family == AF_INET)
        {
            sockaddr_in* nm_in = reinterpret_cast<sockaddr_in*>(ifa->ifa_netmask);
            char nmStr[INET_ADDRSTRLEN];
            if (inet_ntop(AF_INET, &nm_in->sin_addr, nmStr, INET_ADDRSTRLEN))
                info.ipv4_netmask = nmStr;
        }
        adapters.push_back(info);
    }

    freeifaddrs(iflist);
#endif

    return adapters;
}

string r_utils::r_networking::r_network_signature()
{
    return r_network_signature_of(r_get_adapters());
}

string r_utils::r_networking::r_network_signature_of(const vector<r_adapter_info>& adapters)
{
    static const char* name_prefixes[] = {"utun", "tun", "tap", "wg", "tailscale", "ppp", "ipsec", "gif", "stf", "awdl", "llw",
                                          "anpi", "bridge", "lo"};
    static const char* name_parts[] = {"tailscale", "wireguard", "openvpn", "vpn", "vethernet", "virtual", "tap-windows", "zerotier"};

    vector<string> parts;
    for(auto& a : adapters)
    {
        if(a.is_virtual || a.ipv4_netmask == "255.255.255.255")
            continue;
        string lower = a.name;
        for(auto& ch : lower)
            ch = (char)tolower((unsigned char)ch);
        bool skip = false;
        for(auto p : name_prefixes)
            if(lower.rfind(p, 0) == 0)
                skip = true;
        for(auto p : name_parts)
            if(lower.find(p) != string::npos)
                skip = true;
        if(skip)
            continue;
        parts.push_back(a.name + "=" + a.ipv4_addr + "/" + a.ipv4_netmask);
    }
    sort(parts.begin(), parts.end());
    string sig;
    for(auto& p : parts)
        sig += p + ";";
    return sig;
}

string r_utils::r_networking::r_local_ip_for(const string& remote_ip)
{
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons(9);
    if(inet_pton(AF_INET, remote_ip.c_str(), &to.sin_addr) != 1)
        return string();

    r_raw_socket::socket_startup();
    sock_t s = (sock_t)::socket(AF_INET, SOCK_DGRAM, 0);
    if(s == kInvalidSock)
        return string();

    string out;
    if(::connect(s, (struct sockaddr*)&to, sizeof(to)) == 0)
    {
        struct sockaddr_in me;
        memset(&me, 0, sizeof(me));
        socklen_t len = sizeof(me);
        if(::getsockname(s, (struct sockaddr*)&me, &len) == 0)
        {
            char buf[INET_ADDRSTRLEN] = {0};
            if(inet_ntop(AF_INET, &me.sin_addr, buf, sizeof(buf)))
                out = buf;
        }
    }
#ifdef IS_WINDOWS
    ::closesocket(s);
#else
    ::close(s);
#endif
    if(out == "0.0.0.0" || out.compare(0, 4, "127.") == 0)
        return string();
    return out;
}

bool r_utils::r_networking::r_is_own_ip(const string& ipv4)
{
    struct sockaddr_in me;
    memset(&me, 0, sizeof(me));
    me.sin_family = AF_INET;
    if(inet_pton(AF_INET, ipv4.c_str(), &me.sin_addr) != 1)
        return false;

    r_raw_socket::socket_startup();
    sock_t s = (sock_t)::socket(AF_INET, SOCK_DGRAM, 0);
    if(s == kInvalidSock)
        return true;

    bool own = true;
    if(::bind(s, (struct sockaddr*)&me, sizeof(me)) != 0)
    {
#ifdef IS_WINDOWS
        own = ::WSAGetLastError() != WSAEADDRNOTAVAIL;
#else
        own = errno != EADDRNOTAVAIL;
#endif
    }
#ifdef IS_WINDOWS
    ::closesocket(s);
#else
    ::close(s);
#endif
    return own;
}

vector<string> r_utils::r_networking::r_ipv4_subnet_hosts(const string& ipv4_addr, const string& netmask, size_t max_hosts)
{
    vector<string> hosts;

    if(ipv4_addr.empty() || netmask.empty())
        return hosts;

    struct in_addr ip_a, nm_a;
    if(inet_pton(AF_INET, ipv4_addr.c_str(), &ip_a) != 1)
        return hosts;
    if(inet_pton(AF_INET, netmask.c_str(), &nm_a) != 1)
        return hosts;

    uint32_t ip   = ntohl(ip_a.s_addr);
    uint32_t mask = ntohl(nm_a.s_addr);

    // A valid IPv4 netmask is a run of 1s followed by 0s. Reject a 0.0.0.0 or
    // /32 mask (no usable host range) and any non-contiguous mask.
    if(mask == 0 || mask == 0xFFFFFFFFu)
        return hosts;
    uint32_t hostmask = ~mask;
    if((hostmask & (hostmask + 1)) != 0)  // hostmask must be 0b0..01..1
        return hosts;

    uint32_t network   = ip & mask;
    uint32_t broadcast = network | hostmask;

    // Usable hosts are network+1 .. broadcast-1.
    uint64_t count = (broadcast > network + 1) ? ((uint64_t)broadcast - network - 1) : 0;
    if(count == 0 || count > max_hosts)
        return hosts;

    hosts.reserve((size_t)count);
    for(uint32_t a = network + 1; a < broadcast; ++a)
    {
        struct in_addr h; h.s_addr = htonl(a);
        char buf[INET_ADDRSTRLEN];
        if(inet_ntop(AF_INET, &h, buf, INET_ADDRSTRLEN))
            hosts.push_back(buf);
    }
    return hosts;
}
