#include "r_vss/r_rtsp_login.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_logger.h"
#include <algorithm>
#include <chrono>

using namespace std;
using namespace r_utils;
using namespace r_vss;

namespace
{

string trimmed(const string& s)
{
    auto b = s.find_first_not_of(" \t\r\n");
    if(b == string::npos)
        return string();
    auto e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

bool is_token(const string& s)
{
    if(s.empty() || s.size() > 32)
        return false;
    return all_of(s.begin(), s.end(), [](unsigned char c){ return isalnum(c) || c == '-' || c == '_' || c == '.'; });
}

// The schemes in one WWW-Authenticate value. A value can hold more than one challenge, comma separated like a
// challenge's own parameters: `Digest realm="a", nonce="b", Basic realm="a"`. A part that starts "name=" is a
// parameter; one that starts with a word and a space (or is a word alone) starts a challenge.
void schemes_in(const string& value, vector<string>& out)
{
    vector<string> parts;
    string part;
    bool quoted = false;
    for(size_t i = 0; i < value.size(); ++i)
    {
        char c = value[i];
        if(quoted && c == '\\' && i + 1 < value.size())
        {
            part += c;
            part += value[++i];
            continue;
        }
        if(c == '"')
            quoted = !quoted;
        if(c == ',' && !quoted)
        {
            parts.push_back(part);
            part.clear();
            continue;
        }
        part += c;
    }
    parts.push_back(part);

    for(auto& raw : parts)
    {
        auto p = trimmed(raw);
        auto word = p.substr(0, p.find_first_of(" \t"));
        if(!is_token(word))
            continue;
        auto scheme = r_string_utils::to_lower(word);
        if(find(out.begin(), out.end(), scheme) == out.end() && out.size() < 8)
            out.push_back(scheme);
    }
}

}

const char* r_vss::rtsp_login_message()
{
    return "This camera only offers an unencrypted login, so its password can be read on your network. "
           "Turn on Digest authentication in the camera's settings if it has it, or keep this camera on a network you trust.";
}

r_rtsp_login_offer r_vss::rtsp_login_offer_of(const string& answer_head)
{
    r_rtsp_login_offer offer;

    size_t pos = 0;
    bool first = true;
    while(pos < answer_head.size())
    {
        auto end = answer_head.find('\n', pos);
        auto line = answer_head.substr(pos, end == string::npos ? string::npos : end - pos);
        pos = end == string::npos ? answer_head.size() : end + 1;
        if(!line.empty() && line.back() == '\r')
            line.pop_back();

        if(first)
        {
            first = false;
            // "RTSP/1.0 401 Unauthorized"
            if(line.compare(0, 5, "RTSP/") != 0)
                return offer;
            auto sp = line.find(' ');
            if(sp == string::npos)
                return offer;
            auto code = line.substr(sp + 1, 3);
            if(code.size() != 3 || !all_of(code.begin(), code.end(), [](unsigned char c){ return isdigit(c); }))
                return offer;
            if(line.size() > sp + 4 && line[sp + 4] != ' ')
                return offer;
            offer.status = stoi(code);
            continue;
        }
        // The blank line ends the head.
        if(line.empty())
            break;
        auto colon = line.find(':');
        if(colon == string::npos)
            continue;
        if(r_string_utils::to_lower(trimmed(line.substr(0, colon))) != "www-authenticate")
            continue;
        if(offer.status == 401)
            schemes_in(line.substr(colon + 1), offer.schemes);
    }
    return offer;
}

bool r_vss::rtsp_login_in_the_clear(const r_rtsp_login_offer& offer)
{
    if(offer.status != 401)
        return false;
    auto has = [&](const char* scheme){ return find(offer.schemes.begin(), offer.schemes.end(), scheme) != offer.schemes.end(); };
    return has("basic") && !has("digest");
}

r_rtsp_login_target r_vss::rtsp_login_target(const string& url)
{
    r_rtsp_login_target t;
    if(url.size() > 2048 || url.find_first_of("\r\n \t") != string::npos)
        return t;
    if(r_string_utils::to_lower(url.substr(0, 7)) != "rtsp://")
        return t;
    auto rest = url.substr(7);
    auto slash = rest.find_first_of("/?#");
    auto authority = rest.substr(0, slash);
    auto path = slash == string::npos ? string("/") : rest.substr(slash);
    auto at = authority.rfind('@');
    if(at != string::npos)
        authority = authority.substr(at + 1);

    string host = authority;
    int port = 554;
    size_t port_at = string::npos;
    if(!authority.empty() && authority[0] == '[')
    {
        auto close = authority.find(']');
        if(close == string::npos)
            return t;
        host = authority.substr(1, close - 1);
        if(close + 1 < authority.size())
        {
            if(authority[close + 1] != ':')
                return t;
            port_at = close + 2;
        }
    }
    else
    {
        auto colon = authority.rfind(':');
        if(colon != string::npos)
        {
            host = authority.substr(0, colon);
            port_at = colon + 1;
        }
    }
    if(port_at != string::npos)
    {
        auto digits = authority.substr(port_at);
        if(digits.empty() || digits.size() > 5 || !all_of(digits.begin(), digits.end(), [](unsigned char c){ return isdigit(c); }))
            return t;
        port = stoi(digits);
        if(port < 1 || port > 65535)
            return t;
    }
    if(host.empty())
        return t;

    t.ok = true;
    t.host = host;
    t.port = port;
    t.url = "rtsp://" + authority + path;
    return t;
}

string r_vss::rtsp_login_request(const r_rtsp_login_target& target)
{
    return "DESCRIBE " + target.url + " RTSP/1.0\r\nCSeq: 1\r\nUser-Agent: Revere\r\nAccept: application/sdp\r\n\r\n";
}

r_nullable<r_rtsp_login_offer> r_vss::ask_rtsp_login(const string& url, uint64_t io_timeout_ms)
{
    r_nullable<r_rtsp_login_offer> none;
    auto target = rtsp_login_target(url);
    if(!target.ok)
        return none;
    try
    {
        auto deadline = chrono::steady_clock::now() + chrono::milliseconds(io_timeout_ms);
        r_socket sock;
        sock.set_io_timeout(io_timeout_ms);
        sock.connect(target.host, target.port);

        auto request = rtsp_login_request(target);
        if(r_networking::r_send(sock, request.data(), request.size(), io_timeout_ms) != (int)request.size())
            return none;

        string head;
        while(head.find("\r\n\r\n") == string::npos && head.find("\n\n") == string::npos)
        {
            if(head.size() >= MAX_LOGIN_ANSWER)
                return none;
            auto now = chrono::steady_clock::now();
            if(now >= deadline)
                return none;
            uint64_t wait = (uint64_t)chrono::duration_cast<chrono::milliseconds>(deadline - now).count();
            if(!sock.wait_till_recv_wont_block(wait))
                return none;
            char chunk[2048];
            int n = sock.recv(chunk, (std::min)(sizeof(chunk), MAX_LOGIN_ANSWER - head.size()));
            if(n <= 0)
                return none;
            head.append(chunk, (size_t)n);
        }
        sock.close();

        auto offer = rtsp_login_offer_of(head);
        if(offer.status == 0)
            return none;
        r_nullable<r_rtsp_login_offer> answer;
        answer.set_value(offer);
        return answer;
    }
    catch(...)
    {
        return none;
    }
}

r_rtsp_login_watch::r_rtsp_login_watch(ask_fn ask) :
    _ask(ask ? std::move(ask) : ask_fn([](const string& url){ return ask_rtsp_login(url); }))
{
    _thread = thread([this]{ _run(); });
}

r_rtsp_login_watch::~r_rtsp_login_watch() noexcept
{
    {
        lock_guard<mutex> g(_lock);
        _stop = true;
    }
    _cond.notify_all();
    if(_thread.joinable())
        _thread.join();
}

void r_rtsp_login_watch::check(const string& camera_id, const string& url)
{
    {
        lock_guard<mutex> g(_lock);
        auto known = _answers.find(camera_id);
        if(known != _answers.end() && known->second.first != url)
            _answers.erase(known);
        _address[camera_id] = url;
        _waiting.erase(remove_if(_waiting.begin(), _waiting.end(), [&](const pair<string, string>& w){ return w.first == camera_id; }), _waiting.end());
        _waiting.emplace_back(camera_id, url);
    }
    _cond.notify_all();
}

void r_rtsp_login_watch::forget(const string& camera_id)
{
    lock_guard<mutex> g(_lock);
    _answers.erase(camera_id);
    _address.erase(camera_id);
    _waiting.erase(remove_if(_waiting.begin(), _waiting.end(), [&](const pair<string, string>& w){ return w.first == camera_id; }), _waiting.end());
}

r_nullable<r_rtsp_login_offer> r_rtsp_login_watch::offer(const string& camera_id) const
{
    lock_guard<mutex> g(_lock);
    r_nullable<r_rtsp_login_offer> out;
    auto it = _answers.find(camera_id);
    if(it != _answers.end())
        out.set_value(it->second.second);
    return out;
}

void r_rtsp_login_watch::wait_idle()
{
    unique_lock<mutex> g(_lock);
    _cond.wait(g, [this]{ return _stop || (_waiting.empty() && _asking.empty()); });
}

void r_rtsp_login_watch::_run()
{
    unique_lock<mutex> g(_lock);
    while(true)
    {
        _cond.wait(g, [this]{ return _stop || !_waiting.empty(); });
        if(_stop)
            return;
        auto next = _waiting.front();
        _waiting.pop_front();
        _asking = next.first;

        g.unlock();
        r_nullable<r_rtsp_login_offer> answer;
        try { answer = _ask(next.second); } catch(...) {}
        g.lock();

        // Kept only for the camera it was asked of, at the address it still has.
        auto address = _address.find(next.first);
        if(!answer.is_null() && address != _address.end() && address->second == next.second)
        {
            auto before = _answers.find(next.first);
            bool was = before != _answers.end() && rtsp_login_in_the_clear(before->second.second);
            bool is = rtsp_login_in_the_clear(answer.value());
            if(is && !was)
                R_LOG_WARNING("Camera %s offers only Basic for its stream's login: the password crosses the network unencrypted", next.first.c_str());
            _answers[next.first] = make_pair(next.second, answer.value());
        }
        _asking.clear();
        _cond.notify_all();
    }
}
