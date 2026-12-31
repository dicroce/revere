
#ifndef r_http_r_server_threaded_h
#define r_http_r_server_threaded_h

#include "r_utils/r_socket.h"
#include "r_utils/r_socket_address.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_logger.h"

#include <mutex>
#include <condition_variable>
#include <thread>
#include <functional>
#include <deque>
#include <list>
#include <map>
#include <memory>
#include <string>
#include <vector>
#include <chrono>
#include <atomic>

namespace r_utils
{

// Accepts connections on one thread and hands each to connCB on a fixed pool
// of worker threads. Accepted connections wait in a bounded queue for a free
// worker; when the queue is full a new connection is handed to the overload
// callback (if any) and closed, so a burst of slow requests can't pile up an
// unbounded number of threads. With limits per address set, one address can
// hold only so many workers at once (more of its connections wait their turn
// while other addresses' go ahead) and have only so many connections open, so
// it can't take every worker or fill the queue by itself.
template<class SOK_T>
class r_server_threaded
{
public:
    enum r_server_threaded_defaults
    {
        DEFAULT_WORKERS = 16,
        DEFAULT_MAX_PENDING = 64,
        LISTEN_BACKLOG = 128,
        ACCEPT_WAIT_MS = 250
    };

    R_API r_server_threaded(
        int port,
        std::function<void(SOK_T& conn)> connCB,
        const std::string& sockAddr = std::string(),
        size_t workers = DEFAULT_WORKERS,
        size_t maxPending = DEFAULT_MAX_PENDING
    ) :
        _serverSocket(),
        _port( port ),
        _connCB( connCB ),
        _sockAddr( sockAddr ),
        _nWorkers( workers > 0 ? workers : 1 ),
        _maxPending( maxPending ),
        _running( false )
    {
    }

    R_API r_server_threaded(const r_server_threaded&) = delete;
    R_API r_server_threaded(r_server_threaded&&) = delete;

    R_API virtual ~r_server_threaded() noexcept
    {
        stop();
        join_all();
    }

    R_API r_server_threaded& operator=(const r_server_threaded&) = delete;
    R_API r_server_threaded& operator=(r_server_threaded&&) = delete;

    // Called on the accept thread with a connection that won't be served
    // because every worker is busy and the queue is full (e.g. to write a
    // "503 Service Unavailable"); the connection is closed afterwards. Keep it
    // short: the accept loop waits for it. Set before start().
    R_API void set_overload_cb( std::function<void(SOK_T& conn)> overloadCB ) { _overloadCB = overloadCB; }

    // Limits per address (0: no limit). maxWorkers: how many of an address's
    // connections may be in a worker at once; the rest wait in the queue, and
    // connections from other addresses behind them are served first.
    // maxOpen: how many it may have open, in a worker or waiting; one more is
    // handed to the overload callback and closed, like one that finds the
    // queue full. Addresses for which exempt() is true are neither limited nor
    // counted. Set before start().
    R_API void set_peer_limits( size_t maxWorkers, size_t maxOpen, std::function<bool(const std::string& peer)> exempt = {} )
    {
        _maxWorkersPerPeer = maxWorkers;
        _maxOpenPerPeer = maxOpen;
        _peerExempt = std::move(exempt);
    }

    // How many connections the address has open now (in a worker or waiting), as the limits count them.
    R_API size_t peer_connections( const std::string& peer )
    {
        std::lock_guard<std::mutex> g(_lock);
        auto found = _peers.find( peer );
        return found == _peers.end() ? 0 : found->second.open;
    }

    // Stop the workers and wait for them. Queued connections that no worker
    // has picked up are closed unanswered; in-flight connections are closed to
    // unblock a handler parked on socket I/O, and a handler busy in compute
    // (e.g. a transcode decode) is allowed to run to completion. MUST be
    // called only after the accept loop (start()) has exited.
    // r_web_server::stop() enforces that ordering. Idempotent.
    R_API void join_all() noexcept
    {
        {
            std::lock_guard<std::mutex> g(_lock);
            _shutdown = true;
            for( auto& c : _pending )
            {
                try { c.conn.close(); } catch(...) {}
                if( c.counted )
                    _forget_peer( c.peer, false );
            }
            _pending.clear();
            for( auto& c : _inFlight )
            {
                try { c->close(); } catch(...) {}
            }
        }
        _cond.notify_all();

        for( auto& w : _workers )
        {
            if( w.joinable() )
                w.join();
        }
        _workers.clear();
    }

    // Ends the accept loop: start() returns soon after. Safe to call before
    // start(), while it's starting, and more than once; never throws. A
    // stopped server can't be started again.
    R_API void stop() noexcept
    {
        _stopRequested = true;
        _running = false;

        // Wake the accept loop now, rather than when its wait ends. Only once the socket is listening:
        // before that, start() sees _stopRequested itself and doesn't wait.
        if( _listening )
        {
            try
            {
                SOK_T sok;
                sok.connect( (_sockAddr.empty() || _sockAddr == r_utils::ip4_addr_any) ? "127.0.0.1" : _sockAddr, _port );
            }
            catch(...) {}
        }
    }

    // Takes the port now, on the caller's thread, and throws if it can't be
    // had (another process holds it, say). Optional: start() takes the port
    // itself when this wasn't called, but can then only log a failure. Call it
    // once, before start().
    R_API void bind()
    {
        _configure_server_socket();
        _bound = true;
    }

    R_API void start()
    {
        try
        {
            if( !_bound )
                _configure_server_socket();
        }
        catch( std::exception& ex )
        {
            R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
            return;
        }
        catch( ... )
        {
            R_LOG_NOTICE("Unknown exception caught while initializing r_server_threaded. Exiting.");
            return;
        }

        _listening = true;

        // stop() may have run before the socket was listening, in which case
        // it couldn't wake accept(): check now that it would.
        if( _stopRequested )
            return;

        {
            std::lock_guard<std::mutex> g(_lock);
            _shutdown = false;
        }
        for( size_t i = 0; i < _nWorkers; ++i )
            _workers.emplace_back( &r_server_threaded::_worker, this );

        _running = true;

        while( !_stopRequested )
        {
            try
            {
                // Wait in short turns, so that stop() doesn't depend on its own connection getting here: on macOS
                // another program can have this port on 127.0.0.1 and take it instead.
                uint64_t wait = ACCEPT_WAIT_MS;
                if( _serverSocket.valid() && !_serverSocket.wait_till_recv_wont_block( wait ) )
                {
                    if( wait > ACCEPT_WAIT_MS / 2 )     // it failed rather than waited: don't spin
                        std::this_thread::sleep_for( std::chrono::milliseconds( 50 ) );
                    continue;
                }

                auto conn = _serverSocket.accept();

                if( _stopRequested )
                    continue;

                // Who it's from, when the limits count that. Asking doesn't wait on the client (a TLS handshake
                // comes later, in a worker).
                std::string peer;
                bool counted = false;
                if( _maxWorkersPerPeer > 0 || _maxOpenPerPeer > 0 )
                {
                    try { peer = conn.get_peer_ip(); } catch(...) {}
                    counted = !( _peerExempt && _peerExempt(peer) );
                }

                bool queued = false, peerFull = false;
                {
                    std::lock_guard<std::mutex> g(_lock);
                    auto found = counted ? _peers.find( peer ) : _peers.end();
                    if( _maxOpenPerPeer > 0 && found != _peers.end() && found->second.open >= _maxOpenPerPeer )
                        peerFull = true;
                    else if( _pending.size() < _maxPending )
                    {
                        _pending.push_back( queued_conn{ std::move(conn), peer, counted } );
                        if( counted )
                            ++_peers[peer].open;
                        queued = true;
                    }
                }

                if( queued )
                    _cond.notify_one();
                else _overloaded( conn, peerFull ? &peer : nullptr );
            }
            catch( std::exception& ex )
            {
                R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
            }
            catch( ... )
            {
                R_LOG_NOTICE("An unknown exception has occurred while responding to connection.");
            }
        }
    }

    R_API bool started() const { return _running; }

    // True once stop() has begun (or the server never started). A request
    // handler that loops for a while can poll this each iteration and bail
    // early instead of making shutdown wait for it in join_all(). This is a
    // cooperative latency optimization, not a correctness mechanism — join_all()
    // still drains any handler that does not poll.
    R_API bool stopping() const { return _stopRequested.load() || !_running.load(); }

    R_API SOK_T& get_socket() { return _serverSocket; }

private:
    void _configure_server_socket()
    {
        if( _sockAddr.empty() )
            _serverSocket.bind( _port );
        else _serverSocket.bind( _port, _sockAddr );

        _serverSocket.listen( LISTEN_BACKLOG );
    }

    void _worker()
    {
        while( true )
        {
            std::shared_ptr<SOK_T> conn;
            std::string peer;
            bool counted = false;
            {
                std::unique_lock<std::mutex> g(_lock);
                // A connection can wait only for its own address's turn: one of that address's connections ending
                // in a worker, which then looks here again before it waits.
                _cond.wait( g, [this](){ return _shutdown || _next_ready() != _pending.end(); } );
                if( _shutdown )
                    return;
                auto next = _next_ready();
                conn = std::make_shared<SOK_T>( std::move(next->conn) );
                peer = std::move(next->peer);
                counted = next->counted;
                _pending.erase( next );
                if( counted )
                    ++_peers[peer].working;
                _inFlight.push_back( conn );
            }

            try
            {
                _connCB( *conn );
            }
            catch(std::exception& ex)
            {
                R_LOG_EXCEPTION_AT(ex, __FILE__, __LINE__);
            }
            catch(...)
            {
                R_LOG_ERROR("Unknown exception while responding to request.");
            }

            std::lock_guard<std::mutex> g(_lock);
            _inFlight.remove( conn );
            if( counted )
                _forget_peer( peer, true );
        }
    }

    // A connection waiting for a worker, and the address it's counted under (when counted).
    struct queued_conn
    {
        SOK_T conn;
        std::string peer;
        bool counted {false};
    };

    // An address's connections: open (in a worker or waiting) and in a worker.
    struct peer_count
    {
        size_t open {0};
        size_t working {0};
    };

    // The first waiting connection a worker may take: one not counted, or from an address under its worker limit.
    // Under _lock.
    typename std::deque<queued_conn>::iterator _next_ready()
    {
        for( auto i = _pending.begin(); i != _pending.end(); ++i )
        {
            if( !i->counted || _maxWorkersPerPeer == 0 )
                return i;
            auto found = _peers.find( i->peer );
            if( found == _peers.end() || found->second.working < _maxWorkersPerPeer )
                return i;
        }
        return _pending.end();
    }

    // One fewer open from the address (and in a worker, when it was). Under _lock.
    void _forget_peer( const std::string& peer, bool working )
    {
        auto found = _peers.find( peer );
        if( found == _peers.end() )
            return;
        if( working && found->second.working > 0 )
            --found->second.working;
        if( found->second.open > 0 )
            --found->second.open;
        if( found->second.open == 0 )
            _peers.erase( found );
    }

    // fullPeer: the address that already has its most open, when that's why; null when the queue is full.
    void _overloaded( SOK_T& conn, const std::string* fullPeer )
    {
        if( _overloadCB )
        {
            try { _overloadCB( conn ); } catch(...) {}
        }
        try { conn.close(); } catch(...) {}

        // Log the first refusal of each kind, then at most one summary every 10 seconds.
        auto& refused = fullPeer ? _refusedPeer : _refused;
        auto& lastLog = fullPeer ? _lastRefusedPeerLog : _lastRefusedLog;
        ++refused;
        auto now = std::chrono::steady_clock::now();
        if( lastLog == std::chrono::steady_clock::time_point() || now - lastLog >= std::chrono::seconds(10) )
        {
            if( fullPeer )
                R_LOG_WARNING("server on port %d: %zu connection(s) refused from addresses that already had %zu open (the last from %s)",
                              _port, refused, _maxOpenPerPeer, fullPeer->empty() ? "an unknown address" : fullPeer->c_str());
            else
                R_LOG_WARNING("server on port %d busy: %zu connection(s) refused (%zu workers busy, %zu queued)",
                              _port, refused, _nWorkers, _maxPending);
            lastLog = now;
            refused = 0;
        }
    }

    SOK_T _serverSocket;
    int _port;
    std::function<void(SOK_T& conn)> _connCB;
    std::function<void(SOK_T& conn)> _overloadCB;
    std::string _sockAddr;
    size_t _nWorkers;
    size_t _maxPending;
    std::mutex _lock;
    std::condition_variable _cond;
    std::deque<queued_conn> _pending;
    std::list<std::shared_ptr<SOK_T>> _inFlight;
    std::vector<std::thread> _workers;
    bool _shutdown {false};
    size_t _refused {0};
    std::chrono::steady_clock::time_point _lastRefusedLog;
    size_t _maxWorkersPerPeer {0};
    size_t _maxOpenPerPeer {0};
    std::function<bool(const std::string& peer)> _peerExempt;
    std::map<std::string, peer_count> _peers;   // counted addresses with a connection open
    size_t _refusedPeer {0};
    std::chrono::steady_clock::time_point _lastRefusedPeerLog;
    std::atomic<bool> _running;
    std::atomic<bool> _stopRequested {false};
    std::atomic<bool> _listening {false};
    std::atomic<bool> _bound {false};
};

}

#endif
