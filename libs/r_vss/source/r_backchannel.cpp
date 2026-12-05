#include "r_vss/r_backchannel.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_md5.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_logger.h"
#ifndef IS_WINDOWS
#include <netinet/tcp.h>
#endif
#include <chrono>
#include <cstring>
#include <random>
#include <string_view>

using namespace std;
using namespace r_utils;
using namespace r_vss;

namespace
{

const char* REQUIRE_BACKCHANNEL = "Require: www.onvif.org/ver20/backchannel";

string md5_hex(const string& s)
{
    r_md5 h;
    h.update((const uint8_t*)s.data(), s.size());
    h.finalize();
    return h.get_as_string();
}

string base64(const string& in)
{
    static const char* T = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    string out;
    size_t i = 0;
    for(; i + 2 < in.size(); i += 3)
    {
        uint32_t v = ((uint8_t)in[i] << 16) | ((uint8_t)in[i + 1] << 8) | (uint8_t)in[i + 2];
        out += T[(v >> 18) & 63]; out += T[(v >> 12) & 63]; out += T[(v >> 6) & 63]; out += T[v & 63];
    }
    if(i + 1 == in.size())
    {
        uint32_t v = (uint8_t)in[i] << 16;
        out += T[(v >> 18) & 63]; out += T[(v >> 12) & 63]; out += "==";
    }
    else if(i + 2 == in.size())
    {
        uint32_t v = ((uint8_t)in[i] << 16) | ((uint8_t)in[i + 1] << 8);
        out += T[(v >> 18) & 63]; out += T[(v >> 12) & 63]; out += T[(v >> 6) & 63]; out += '=';
    }
    return out;
}

uint32_t random_u32()
{
    static thread_local mt19937 gen(random_device{}());
    return (uint32_t)gen();
}

// The parameters of a Digest challenge: name="value" or name=value, comma separated.
map<string, string> digest_params(const string& challenge)
{
    map<string, string> p;
    size_t i = challenge.find(' ');
    while(i != string::npos && i < challenge.size())
    {
        while(i < challenge.size() && (challenge[i] == ' ' || challenge[i] == ','))
            ++i;
        auto eq = challenge.find('=', i);
        if(eq == string::npos)
            break;
        auto name = r_string_utils::to_lower(r_string_utils::strip(challenge.substr(i, eq - i)));
        string value;
        i = eq + 1;
        if(i < challenge.size() && challenge[i] == '"')
        {
            auto close = challenge.find('"', i + 1);
            if(close == string::npos)
                close = challenge.size();
            value = challenge.substr(i + 1, close - i - 1);
            i = close + 1;
        }
        else
        {
            auto comma = challenge.find(',', i);
            if(comma == string::npos)
                comma = challenge.size();
            value = r_string_utils::strip(challenge.substr(i, comma - i));
            i = comma;
        }
        p[name] = value;
    }
    return p;
}

}

string r_backchannel::answer::header(const string& name) const
{
    auto found = headers.find(name);
    return (found == headers.end() || found->second.empty()) ? string() : found->second.front();
}

r_backchannel::r_backchannel(const string& url, const string& user, const string& password, uint64_t io_timeout_ms) :
    _user(user),
    _password(password),
    _io_timeout_ms(io_timeout_ms),
    _rtp_seq((uint16_t)random_u32()),
    _rtp_ts(random_u32()),
    _ssrc(random_u32())
{
    // rtsp://[user[:password]@]host[:port][/path]
    auto scheme_end = url.find("://");
    if(scheme_end == string::npos)
        R_THROW(("r_backchannel: not an rtsp:// address"));
    auto rest = url.substr(scheme_end + 3);
    auto slash = rest.find('/');
    auto authority = rest.substr(0, slash);
    auto path = slash == string::npos ? string("/") : rest.substr(slash);
    auto at = authority.rfind('@');
    if(at != string::npos)
    {
        auto userinfo = authority.substr(0, at);
        authority = authority.substr(at + 1);
        if(_user.empty())
        {
            auto colon = userinfo.find(':');
            _user = userinfo.substr(0, colon);
            _password = colon == string::npos ? string() : userinfo.substr(colon + 1);
        }
    }
    auto colon = authority.rfind(':');
    if(colon != string::npos && authority.find(']') == string::npos)
    {
        _host = authority.substr(0, colon);
        try { _port = stoi(authority.substr(colon + 1)); } catch(...) { R_THROW(("r_backchannel: bad port")); }
    }
    else _host = authority;
    if(_host.empty())
        R_THROW(("r_backchannel: no host"));
    _url = "rtsp://" + authority + path;
}

r_backchannel::~r_backchannel() noexcept
{
    stop();
}

void r_backchannel::_connect()
{
    if(_connected)
        return;
    if(_interrupted)
        R_STHROW(r_socket_exception, ("r_backchannel: stopped"));
    _sock.set_io_timeout(_io_timeout_ms);
    _sock.connect(_host, _port);
    _connected = true;
    // Each payload goes out as it's sent: with Nagle's algorithm the system held a small one back until the last was
    // acknowledged, and a camera that acknowledges late (delayed ACKs) then got the audio in bursts.
    int one = 1;
    if(::setsockopt((sock_t)_sock.get_sok_id(), IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one)) < 0)
        R_LOG_WARNING("r_backchannel: couldn't turn off Nagle's algorithm; payloads may go out in bursts");
    // An interrupt() while connecting found no socket to shut yet.
    if(_interrupted)
        R_STHROW(r_socket_exception, ("r_backchannel: stopped"));
}

string r_backchannel::_authorization(const string& method, const string& uri)
{
    if(_auth_scheme == "basic")
        return "Authorization: Basic " + base64(_user + ":" + _password);
    auto realm = _digest["realm"], nonce = _digest["nonce"];
    auto ha1 = md5_hex(_user + ":" + realm + ":" + _password);
    auto ha2 = md5_hex(method + ":" + uri);
    string line = "Authorization: Digest username=\"" + _user + "\", realm=\"" + realm + "\", nonce=\"" + nonce + "\", uri=\"" + uri + "\"";
    auto qop = _digest["qop"];
    if(!qop.empty() && qop.find("auth") != string::npos)
    {
        char nc[9];
        snprintf(nc, sizeof(nc), "%08x", ++_nc);
        auto cnonce = r_string_utils::format("%08x%08x", random_u32(), random_u32());
        auto response = md5_hex(ha1 + ":" + nonce + ":" + nc + ":" + cnonce + ":auth:" + ha2);
        line += ", qop=auth, nc=" + string(nc) + ", cnonce=\"" + cnonce + "\", response=\"" + response + "\"";
    }
    else line += ", response=\"" + md5_hex(ha1 + ":" + nonce + ":" + ha2) + "\"";
    if(!_digest["opaque"].empty())
        line += ", opaque=\"" + _digest["opaque"] + "\"";
    return line;
}

void r_backchannel::_send_all(const uint8_t* data, size_t size)
{
    if(_interrupted)
        R_STHROW(r_socket_exception, ("r_backchannel: stopped"));
    if(r_networking::r_send(_sock, data, size, _io_timeout_ms) != (int)size)
        R_STHROW(r_socket_exception, ("r_backchannel: the camera closed the connection"));
}

void r_backchannel::_send_request(const string& method, const string& uri, const vector<string>& extra)
{
    string req = method + " " + uri + " RTSP/1.0\r\nCSeq: " + to_string(++_cseq) + "\r\nUser-Agent: Revere\r\n";
    if(!_auth_scheme.empty())
        req += _authorization(method, uri) + "\r\n";
    if(!_session.empty())
        req += "Session: " + _session + "\r\n";
    for(auto& e : extra)
        req += e + "\r\n";
    req += "\r\n";
    _send_all((const uint8_t*)req.data(), req.size());
}

bool r_backchannel::_fill(uint64_t timeout_ms)
{
    if(_interrupted)
        R_STHROW(r_socket_exception, ("r_backchannel: stopped"));
    uint64_t wait = timeout_ms;
    if(!_sock.wait_till_recv_wont_block(wait))
        return false;
    if(_interrupted)
        R_STHROW(r_socket_exception, ("r_backchannel: stopped"));
    char chunk[16384];
    int n = _sock.recv(chunk, sizeof(chunk));
    if(n <= 0)
        R_STHROW(r_socket_exception, ("r_backchannel: the camera closed the connection"));
    _buf.append(chunk, (size_t)n);
    // Whatever is kept is a part of one answer (at most MAX_HEAD + MAX_BODY), one interleaved frame (at most 64 KB)
    // and what one read brought: more is a camera sending what we'd never use.
    if(_buf.size() > MAX_BUFFERED)
        R_STHROW(r_socket_exception, ("r_backchannel: the camera sent more than an answer can be"));
    return true;
}

bool r_backchannel::_take_head(answer& a, size_t& head_end, size_t& length)
{
    // The blank line is looked for only within the cap: a head that never ends costs one look at MAX_HEAD bytes.
    string_view window(_buf.data(), min(_buf.size(), MAX_HEAD + 4));
    auto found = window.find("\r\n\r\n");
    if(found == string_view::npos)
    {
        if(_buf.size() >= MAX_HEAD + 4)
            R_STHROW(r_socket_exception, ("r_backchannel: the camera's answer has too long a head"));
        return false;
    }
    head_end = found;
    a = answer();
    auto lines = r_string_utils::split(_buf.substr(0, head_end), "\r\n");
    if(!lines.empty())
        a.first_line = lines[0];
    for(size_t i = 1; i < lines.size(); ++i)
    {
        auto colon = lines[i].find(':');
        if(colon == string::npos)
            continue;
        auto name = r_string_utils::to_lower(r_string_utils::strip(lines[i].substr(0, colon)));
        a.headers[name].push_back(r_string_utils::strip(lines[i].substr(colon + 1)));
    }
    // Digits only and at most MAX_BODY, so head_end + 4 + length can't wrap and the wait for the body is bounded.
    length = 0;
    auto cl = a.header("content-length");
    if(!cl.empty())
    {
        if(cl.size() > 6 || cl.find_first_not_of("0123456789") != string::npos)
            R_STHROW(r_socket_exception, ("r_backchannel: the camera's answer has a bad Content-Length"));
        length = (size_t)stoul(cl);
        if(length > MAX_BODY)
            R_STHROW(r_socket_exception, ("r_backchannel: the camera's answer is too long"));
    }
    return true;
}

bool r_backchannel::_drop_interleaved()
{
    // $ <channel> <length:16> <data>: RTCP (or anything else) the camera sends on the connection.
    if(_buf.size() < 4 || _buf[0] != '$')
        return false;
    size_t n = ((uint8_t)_buf[2] << 8) | (uint8_t)_buf[3];
    if(_buf.size() < 4 + n)
        return false;
    _buf.erase(0, 4 + n);
    return true;
}

r_backchannel::answer r_backchannel::_read_answer()
{
    auto deadline = chrono::steady_clock::now() + chrono::milliseconds(_io_timeout_ms);
    while(true)
    {
        while(_drop_interleaved())
            ;
        if(_buf.empty() || _buf[0] != '$')
        {
            answer a;
            size_t end = 0, length = 0;
            if(_take_head(a, end, length))
            {
                if(_buf.size() >= end + 4 + length)
                {
                    auto status_parts = r_string_utils::split(a.first_line, ' ');
                    if(status_parts.size() < 2 || !r_string_utils::starts_with(status_parts[0], "RTSP/"))
                        R_THROW(("r_backchannel: not an RTSP answer"));
                    try { a.status = stoi(status_parts[1]); } catch(...) { R_THROW(("r_backchannel: not an RTSP answer")); }
                    a.body = _buf.substr(end + 4, length);
                    _buf.erase(0, end + 4 + length);
                    // An answer to an earlier request (a keep_alive() OPTIONS) isn't this one's.
                    auto cseq = a.header("cseq");
                    if(!cseq.empty() && cseq != to_string(_cseq))
                        continue;
                    return a;
                }
            }
        }
        auto now = chrono::steady_clock::now();
        if(now >= deadline)
            R_STHROW(r_socket_exception, ("r_backchannel: no answer from the camera"));
        _fill((uint64_t)chrono::duration_cast<chrono::milliseconds>(deadline - now).count());
    }
}

r_backchannel::answer r_backchannel::_request(const string& method, const string& uri, const vector<string>& extra)
{
    _connect();
    for(int attempt = 0; ; ++attempt)
    {
        _send_request(method, uri, extra);
        auto a = _read_answer();
        // A 401 says how to log in. After that, another means the login is wrong, unless Digest says the nonce was
        // only stale: then one more try with the new one.
        if(a.status != 401 || attempt == 2)
            return a;
        string digest;
        bool basic = false;
        for(auto& c : a.headers["www-authenticate"])
        {
            auto lower = r_string_utils::to_lower(c);
            if(r_string_utils::starts_with(lower, "digest"))
                digest = c;
            else if(r_string_utils::starts_with(lower, "basic"))
                basic = true;
        }
        if(!digest.empty())
        {
            auto p = digest_params(digest);
            if(_auth_scheme == "digest" && r_string_utils::to_lower(p["stale"]) != "true")
                return a;
            _auth_scheme = "digest";
            _digest = p;
            _nc = 0;
        }
        // Basic sends the login in the clear: only to a camera that asks for it.
        else if(basic && _auth_scheme.empty())
            _auth_scheme = "basic";
        else return a;
    }
}

r_nullable<r_backchannel_track> r_backchannel::describe()
{
    auto a = _request("DESCRIBE", _url, {"Accept: application/sdp", REQUIRE_BACKCHANNEL});
    if(a.status == 401)
        R_THROW(("r_backchannel: the camera refused the login"));
    if(a.status == 551)
        return r_nullable<r_backchannel_track>();
    if(a.status != 200)
        R_THROW(("r_backchannel: DESCRIBE answered %d", a.status));
    auto base = a.header("content-base");
    if(base.empty())
        base = a.header("content-location");
    if(base.empty())
        base = _url;
    return pick_backchannel_track(a.body, base);
}

void r_backchannel::start(const r_backchannel_track& track)
{
    auto setup = _request("SETUP", track.control, {"Transport: RTP/AVP/TCP;unicast;interleaved=0-1", REQUIRE_BACKCHANNEL});
    if(setup.status != 200)
        R_THROW(("r_backchannel: SETUP answered %d", setup.status));
    auto session = setup.header("session");
    if(session.empty())
        R_THROW(("r_backchannel: SETUP gave no session"));
    auto semi = session.find(';');
    _session = r_string_utils::strip(session.substr(0, semi));
    if(semi != string::npos)
    {
        auto t = session.find("timeout=", semi);
        if(t != string::npos)
        {
            try { _session_timeout_s = max(5, stoi(session.substr(t + 8))); } catch(...) {}
        }
    }
    auto transport = setup.header("transport");
    auto il = transport.find("interleaved=");
    _channel = 0;
    if(il != string::npos)
    {
        try { _channel = (uint8_t)stoi(transport.substr(il + 12)); } catch(...) {}
    }
    _payload_type = track.payload_type;

    auto play = _request("PLAY", _url, {"Range: npt=0.000-", REQUIRE_BACKCHANNEL});
    if(play.status != 200)
        R_THROW(("r_backchannel: PLAY answered %d", play.status));
    _started = true;
}

void r_backchannel::_drain()
{
    // Whatever the camera sent (RTCP, an answer to keep_alive()): read and drop it, so its side never blocks. At most
    // MAX_DRAIN a call, so a camera that never stops sending can't keep the audio from going out.
    auto drop = [this]() {
        while(true)
        {
            if(_drop_interleaved())
                continue;
            if(!_buf.empty() && _buf[0] != '$')
            {
                // An answer, with no body we care about: drop the head and its Content-Length bytes.
                answer a;
                size_t end = 0, length = 0;
                if(!_take_head(a, end, length) || _buf.size() < end + 4 + length)
                    break;
                _buf.erase(0, end + 4 + length);
                continue;
            }
            break;
        }
    };
    size_t read = 0;
    while(true)
    {
        drop();
        if(read >= MAX_DRAIN)
            break;
        auto before = _buf.size();
        if(!_fill(0))
            break;
        read += _buf.size() - before;
    }
}

void r_backchannel::send(const uint8_t* payload, size_t size, uint32_t samples, bool marker)
{
    if(!_started)
        R_THROW(("r_backchannel: send before start"));
    _drain();
    vector<uint8_t> pkt(4 + 12 + size);
    size_t rtp_size = 12 + size;
    pkt[0] = '$';
    pkt[1] = _channel;
    pkt[2] = (uint8_t)(rtp_size >> 8);
    pkt[3] = (uint8_t)(rtp_size & 0xFF);
    uint8_t* h = pkt.data() + 4;
    h[0] = 0x80;
    h[1] = (uint8_t)((marker ? 0x80 : 0) | (_payload_type & 0x7F));
    h[2] = (uint8_t)(_rtp_seq >> 8); h[3] = (uint8_t)_rtp_seq;
    h[4] = (uint8_t)(_rtp_ts >> 24); h[5] = (uint8_t)(_rtp_ts >> 16); h[6] = (uint8_t)(_rtp_ts >> 8); h[7] = (uint8_t)_rtp_ts;
    h[8] = (uint8_t)(_ssrc >> 24); h[9] = (uint8_t)(_ssrc >> 16); h[10] = (uint8_t)(_ssrc >> 8); h[11] = (uint8_t)_ssrc;
    if(size > 0)
        memcpy(h + 12, payload, size);
    _send_all(pkt.data(), pkt.size());
    ++_rtp_seq;
    _rtp_ts += samples;
}

bool r_backchannel::sends_at_once() const
{
    if(!_connected)
        return false;
    int on = 0;
#ifdef IS_WINDOWS
    int len = sizeof(on);
#else
    socklen_t len = sizeof(on);
#endif
    if(::getsockopt((sock_t)_sock.get_sok_id(), IPPROTO_TCP, TCP_NODELAY, (char*)&on, &len) < 0)
        return false;
    return on != 0;
}

void r_backchannel::keep_alive()
{
    if(!_started)
        return;
    _drain();
    _send_request("OPTIONS", _url, {REQUIRE_BACKCHANNEL});
}

void r_backchannel::stop() noexcept
{
    if(!_connected)
        return;
    if(_started && !_interrupted)
    {
        try
        {
            _send_request("TEARDOWN", _url, {REQUIRE_BACKCHANNEL});
            // A short wait for the answer, so the camera has the TEARDOWN before the connection closes.
            auto keep = _io_timeout_ms;
            _io_timeout_ms = min<uint64_t>(keep, 1000);
            try { _read_answer(); } catch(...) {}
            _io_timeout_ms = keep;
        }
        catch(...) {}
    }
    _started = false;
    _session.clear();
    {
        lock_guard<mutex> g(_close_lock);
        try { _sock.close(); } catch(...) {}
    }
    _connected = false;
}

void r_backchannel::interrupt() noexcept
{
    _interrupted = true;
    lock_guard<mutex> g(_close_lock);
    try { _sock.shutdown(); } catch(...) {}
}

r_nullable<r_backchannel_track> r_vss::probe_backchannel(const string& url, const string& user, const string& password, uint64_t io_timeout_ms)
{
    r_backchannel b(url, user, password, io_timeout_ms);
    return b.describe();
}
