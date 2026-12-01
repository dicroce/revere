#include "r_tapo/r_tapo_talk.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/3rdparty/json/json.h"
#ifndef IS_WINDOWS
#include <netinet/tcp.h>
#endif
#include <chrono>
#include <cstdio>
#include <random>
#include <string_view>

using namespace std;
using namespace r_utils;
using namespace r_tapo;
using json = nlohmann::json;

namespace
{

const char* CLIENT_BOUNDARY = "--client-stream-boundary--";
const char* DEVICE_BOUNDARY = "--device-stream-boundary--";
const char* PATH = "/stream";

string random_hex(size_t n)
{
    static thread_local mt19937 gen(random_device{}());
    static const char* H = "0123456789abcdef";
    string s;
    for(size_t i = 0; i < n; ++i)
        s += H[gen() % 16];
    return s;
}

// Headers (name: value lines, after the first line when skip_first), by lower-case name.
map<string, string> parse_headers(const string& block, bool skip_first, string* first_line)
{
    map<string, string> h;
    auto lines = r_string_utils::split(block, "\r\n");
    size_t i = 0;
    if(skip_first && !lines.empty())
    {
        if(first_line)
            *first_line = lines[0];
        i = 1;
    }
    for(; i < lines.size(); ++i)
    {
        auto colon = lines[i].find(':');
        if(colon == string::npos)
            continue;
        h[r_string_utils::to_lower(r_string_utils::strip(lines[i].substr(0, colon)))] = r_string_utils::strip(lines[i].substr(colon + 1));
    }
    return h;
}

size_t content_length(const map<string, string>& h, size_t max)
{
    auto f = h.find("content-length");
    if(f == h.end() || f->second.empty())
        return 0;
    if(f->second.size() > 9 || f->second.find_first_not_of("0123456789") != string::npos)
        R_STHROW(r_socket_exception, ("r_tapo: a bad Content-Length"));
    auto n = (size_t)stoul(f->second);
    if(n > max)
        R_STHROW(r_socket_exception, ("r_tapo: the camera sent a part too long"));
    return n;
}

}

bool r_tapo_challenge::is_tapo() const
{
    auto realm = digest.find("realm");
    auto www = headers.find("www-authenticate");
    return status == 401 && www != headers.end() && r_string_utils::starts_with(r_string_utils::to_lower(www->second), "digest") &&
           realm != digest.end() && realm->second == "TP-Link IP-Camera";
}

r_tapo_talk::r_tapo_talk(const string& host, int port, const r_tapo_hashes& hashes) :
    r_tapo_talk(host, port, hashes, options())
{
}

r_tapo_talk::r_tapo_talk(const string& host, int port, const r_tapo_hashes& hashes, const options& opts) :
    _host(host),
    _port(port),
    _hashes(hashes),
    _opts(opts)
{
}

r_tapo_talk::~r_tapo_talk() noexcept
{
    stop();
}

void r_tapo_talk::_connect(r_socket& sock)
{
    if(_interrupted)
        R_STHROW(r_socket_exception, ("r_tapo: stopped"));
    sock.set_io_timeout(_opts.io_timeout_ms);
    sock.connect(_host, _port);
    // Each audio part goes out as it's sent (no Nagle's algorithm holding a small one back).
    int one = 1;
    ::setsockopt((sock_t)sock.get_sok_id(), IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
    if(_interrupted)
        R_STHROW(r_socket_exception, ("r_tapo: stopped"));
}

string r_tapo_talk::_request_head(const string& authorization) const
{
    string h = string("POST ") + PATH + " HTTP/1.1\r\n"
               "Host: " + _host + ":" + to_string(_port) + "\r\n"
               "User-Agent: Revere\r\n"
               "Content-Type: multipart/mixed; boundary=" + CLIENT_BOUNDARY + "\r\n"
               "Content-Length: 0\r\n";
    if(!authorization.empty())
        h += "Authorization: " + authorization + "\r\n";
    return h + "\r\n";
}

void r_tapo_talk::_send_all(r_socket& sock, const uint8_t* data, size_t size)
{
    if(_interrupted)
        R_STHROW(r_socket_exception, ("r_tapo: stopped"));
    if(r_networking::r_send(sock, data, size, _opts.io_timeout_ms) != (int)size)
        R_STHROW(r_socket_exception, ("r_tapo: the camera closed the connection"));
}

bool r_tapo_talk::_fill(r_socket& sock, string& buf, uint64_t timeout_ms)
{
    if(_interrupted)
        R_STHROW(r_socket_exception, ("r_tapo: stopped"));
    uint64_t wait = timeout_ms;
    if(!sock.wait_till_recv_wont_block(wait))
        return false;
    if(_interrupted)
        R_STHROW(r_socket_exception, ("r_tapo: stopped"));
    char chunk[16384];
    int n = sock.recv(chunk, sizeof(chunk));
    if(n <= 0)
        R_STHROW(r_socket_exception, ("r_tapo: the camera closed the connection"));
    buf.append(chunk, (size_t)n);
    if(buf.size() > MAX_HEAD + MAX_PART + sizeof(chunk))
        R_STHROW(r_socket_exception, ("r_tapo: the camera sent more than a part can be"));
    return true;
}

r_tapo_talk::head r_tapo_talk::_read_head(r_socket& sock, string& buf)
{
    auto deadline = chrono::steady_clock::now() + chrono::milliseconds(_opts.io_timeout_ms);
    while(true)
    {
        string_view window(buf.data(), min(buf.size(), MAX_HEAD + 4));
        auto end = window.find("\r\n\r\n");
        if(end != string_view::npos)
        {
            head h;
            h.headers = parse_headers(buf.substr(0, end), true, &h.first_line);
            auto parts = r_string_utils::split(h.first_line, ' ');
            if(parts.size() < 2 || !r_string_utils::starts_with(parts[0], "HTTP/"))
                R_THROW(("r_tapo: not an HTTP answer"));
            try { h.status = stoi(parts[1]); } catch(...) { R_THROW(("r_tapo: not an HTTP answer")); }
            buf.erase(0, end + 4);
            return h;
        }
        if(buf.size() >= MAX_HEAD + 4)
            R_STHROW(r_socket_exception, ("r_tapo: the camera's answer has too long a head"));
        auto now = chrono::steady_clock::now();
        if(now >= deadline)
            R_STHROW(r_socket_exception, ("r_tapo: no answer from the camera"));
        _fill(sock, buf, (uint64_t)chrono::duration_cast<chrono::milliseconds>(deadline - now).count());
    }
}

r_tapo_challenge r_tapo_talk::challenge()
{
    r_socket sock;
    _connect(sock);
    auto req = _request_head(string());
    _send_all(sock, (const uint8_t*)req.data(), req.size());
    string buf;
    auto h = _read_head(sock, buf);
    r_tapo_challenge c;
    c.status = h.status;
    c.headers = h.headers;
    auto www = h.headers.find("www-authenticate");
    if(www != h.headers.end())
        c.digest = digest_params(www->second);
    sock.close();
    return c;
}

bool r_tapo_talk::_take_part(part& p)
{
    // ----device-stream-boundary--\r\n, its headers, a blank line, then Content-Length bytes.
    auto at = _buf.find(DEVICE_BOUNDARY);
    if(at == string::npos)
    {
        // Nothing of a part yet: keep only a tail a boundary could start in.
        if(_buf.size() > MAX_HEAD)
            _buf.erase(0, _buf.size() - 64);
        return false;
    }
    auto line_end = _buf.find("\r\n", at);
    if(line_end == string::npos)
        return false;
    string_view window(_buf.data() + line_end + 2, min(_buf.size() - (line_end + 2), MAX_HEAD + 4));
    auto end = window.find("\r\n\r\n");
    if(end == string_view::npos)
    {
        if(_buf.size() - (line_end + 2) >= MAX_HEAD + 4)
            R_STHROW(r_socket_exception, ("r_tapo: a part's head is too long"));
        return false;
    }
    auto headers = parse_headers(string(window.substr(0, end)), false, nullptr);
    auto length = content_length(headers, MAX_PART);
    auto body_at = line_end + 2 + end + 4;
    if(_buf.size() < body_at + length)
        return false;
    p.headers = headers;
    p.body = _buf.substr(body_at, length);
    _buf.erase(0, body_at + length);
    return true;
}

void r_tapo_talk::_note(const part& p)
{
    if(_parts_seen.size() >= MAX_SEEN)
        return;
    auto ct = p.headers.find("content-type");
    _parts_seen.push_back((ct == p.headers.end() ? string("(no type)") : ct->second) + " " + to_string(p.body.size()) + " bytes");
}

r_tapo_talk::part r_tapo_talk::_read_part()
{
    auto deadline = chrono::steady_clock::now() + chrono::milliseconds(_opts.io_timeout_ms);
    while(true)
    {
        part p;
        if(_take_part(p))
            return p;
        auto now = chrono::steady_clock::now();
        if(now >= deadline)
            R_STHROW(r_socket_exception, ("r_tapo: no answer from the camera"));
        _fill(_sock, _buf, (uint64_t)chrono::duration_cast<chrono::milliseconds>(deadline - now).count());
    }
}

void r_tapo_talk::start()
{
    _connect(_sock);
    _connected = true;
    auto first = _request_head(string());
    _send_all(_sock, (const uint8_t*)first.data(), first.size());
    auto h = _read_head(_sock, _buf);
    if(h.status == 401)
    {
        // The challenge's body, if any, isn't ours.
        auto skip = content_length(h.headers, MAX_PART);
        while(_buf.size() < skip)
            if(!_fill(_sock, _buf, _opts.io_timeout_ms))
                R_STHROW(r_socket_exception, ("r_tapo: no answer from the camera"));
        _buf.erase(0, skip);
        auto www = h.headers.find("www-authenticate");
        if(www == h.headers.end() || !r_string_utils::starts_with(r_string_utils::to_lower(www->second), "digest"))
            R_THROW(("r_tapo: the camera asked for a login it didn't say how to give"));
        if(_hashes.empty())
            throw r_tapo_refused("r_tapo: the camera wants its Tapo password, and none is set");
        auto params = digest_params(www->second);
        auto auth = digest_authorization("admin", tapo_digest_password(_hashes, params), params, "POST", PATH, 1, random_hex(32));
        auto again = _request_head(auth);
        try
        {
            _send_all(_sock, (const uint8_t*)again.data(), again.size());
            h = _read_head(_sock, _buf);
        }
        catch(const r_socket_exception&)
        {
            if(_interrupted)
                throw;
            // A camera that closes after its challenge: the same login, on a new connection.
            _sock.close();
            _sock = r_socket();
            _buf.clear();
            _connect(_sock);
            _send_all(_sock, (const uint8_t*)again.data(), again.size());
            h = _read_head(_sock, _buf);
        }
        if(h.status == 401)
            throw r_tapo_refused("r_tapo: the camera refused the Tapo password");
    }
    if(h.status != 200)
        R_THROW(("r_tapo: the camera answered %d", h.status));
    _stream_headers = h.headers;

    // The talk.
    json req = {{"params", {{"talk", {{"mode", _opts.talk_mode}}}, {"method", "get"}}}, {"seq", ++_seq}, {"type", "request"}};
    auto body = req.dump();
    string msg = string("--") + CLIENT_BOUNDARY + "\r\nContent-Type: application/json\r\nContent-Length: " + to_string(body.size()) + "\r\n\r\n" + body + "\r\n";
    _send_all(_sock, (const uint8_t*)msg.data(), msg.size());
    auto deadline = chrono::steady_clock::now() + chrono::milliseconds(_opts.io_timeout_ms);
    while(true)
    {
        auto p = _read_part();
        _note(p);
        auto ct = p.headers.find("content-type");
        if(ct == p.headers.end() || ct->second.find("application/json") == string::npos)
        {
            if(chrono::steady_clock::now() >= deadline)
                R_STHROW(r_socket_exception, ("r_tapo: no answer to the talk from the camera"));
            continue;
        }
        json a = json::parse(p.body, nullptr, false);
        if(a.is_discarded() || !a.is_object())
            R_THROW(("r_tapo: the talk's answer isn't JSON"));
        _talk_answer = p.body;
        auto params = a.value("params", json::object());
        if(params.is_object() && params.contains("session_id"))
        {
            auto sid = params["session_id"];
            _session_id = sid.is_string() ? sid.get<string>() : sid.dump();
        }
        int code = (params.is_object() && params.contains("error_code") && params["error_code"].is_number_integer()) ? params["error_code"].get<int>() : 0;
        if(code != 0 || _session_id.empty())
            R_THROW(("r_tapo: the camera refused the talk (error %d)", code));
        return;
    }
}

void r_tapo_talk::_drain()
{
    size_t read = 0;
    while(true)
    {
        part p;
        while(_take_part(p))
            _note(p);
        if(read >= MAX_DRAIN)
            break;
        auto before = _buf.size();
        if(!_fill(_sock, _buf, 0))
            break;
        read += _buf.size() - before;
    }
}

void r_tapo_talk::send(const uint8_t* alaw, size_t size, uint32_t samples)
{
    if(_session_id.empty())
        R_THROW(("r_tapo: send before start"));
    _drain();
    string body;
    if(!_tables_sent)
    {
        auto t = _ts.tables();
        body.append((const char*)t.data(), t.size());
        _tables_sent = true;
    }
    auto a = _ts.audio(alaw, size, (_pts * 90000) / 8000);
    body.append((const char*)a.data(), a.size());
    _pts += samples;
    string msg = string("--") + CLIENT_BOUNDARY + "\r\nContent-Type: audio/mp2t\r\nX-If-Encrypt: 0\r\nX-Session-Id: " + _session_id +
                 "\r\nContent-Length: " + to_string(body.size()) + "\r\n\r\n" + body;
    _send_all(_sock, (const uint8_t*)msg.data(), msg.size());
}

void r_tapo_talk::keep_alive()
{
    if(_connected)
        _drain();
}

void r_tapo_talk::stop() noexcept
{
    lock_guard<mutex> g(_close_lock);
    try
    {
        if(_sock.valid())
            _sock.close();
    }
    catch(...)
    {
    }
    _connected = false;
}

void r_tapo_talk::interrupt() noexcept
{
    _interrupted = true;
    lock_guard<mutex> g(_close_lock);
    try
    {
        if(_sock.valid())
            _sock.shutdown();
    }
    catch(...)
    {
    }
}
