#include "r_vss/r_request_origin.h"
#include "r_http/r_methods.h"
#include "r_utils/r_string_utils.h"

// gethostname: r_socket.h brings in the platform's socket headers in the order Windows needs.
#include "r_utils/r_socket.h"
#ifndef IS_WINDOWS
#include <unistd.h>
#endif

#include <algorithm>

using namespace r_vss;
using namespace r_utils;
using namespace std;

namespace
{

bool _all_of(const string& s, bool (*ok)(char))
{
    return !s.empty() && all_of(s.begin(), s.end(), ok);
}

bool _is_digit(char c) { return c >= '0' && c <= '9'; }
bool _is_ipv6_char(char c) { return _is_digit(c) || (c >= 'a' && c <= 'f') || c == ':' || c == '.'; }
bool _is_name_char(char c) { return _is_digit(c) || (c >= 'a' && c <= 'z') || c == '-' || c == '.' || c == '_'; }

bool _is_ipv4(const string& host)
{
    auto parts = r_string_utils::split(host, '.');
    if(parts.size() != 4 || (size_t)count(host.begin(), host.end(), '.') != 3)
        return false;
    for(auto& p : parts)
    {
        if(p.size() > 3 || !_all_of(p, _is_digit) || stoi(p) > 255)
            return false;
    }
    return true;
}

}

string r_request_origin::host_of(const string& authority)
{
    auto a = r_string_utils::to_lower(r_string_utils::strip(authority));
    if(a.empty())
        return string();

    string host;
    if(a.front() == '[')
    {
        // [v6] or [v6]:port
        auto close = a.find(']');
        if(close == string::npos)
            return string();
        host = a.substr(1, close - 1);
        auto rest = a.substr(close + 1);
        if(!rest.empty() && (rest.front() != ':' || !_all_of(rest.substr(1), _is_digit)))
            return string();
        if(host.find(':') == string::npos || !_all_of(host, _is_ipv6_char))
            return string();
        return host;
    }

    auto colon = a.find(':');
    if(colon != string::npos)
    {
        // One colon at most outside brackets, and digits after it.
        if(!_all_of(a.substr(colon + 1), _is_digit))
            return string();
        host = a.substr(0, colon);
    }
    else host = a;

    while(!host.empty() && host.back() == '.')
        host.pop_back();
    if(!_all_of(host, _is_name_char))
        return string();
    return host;
}

string r_request_origin::authority_of(const string& authority, int default_port)
{
    auto host = host_of(authority);
    if(host.empty())
        return string();
    // host_of has checked the shape: the port, if any, is the digits after the last ':' outside brackets.
    auto a = r_string_utils::strip(authority);
    auto after = a.front() == '[' ? a.find(']') + 1 : 0;
    auto colon = a.find(':', after);
    int port = default_port;
    if(colon != string::npos)
    {
        auto digits = a.substr(colon + 1);
        if(digits.size() > 5)
            return string();
        port = stoi(digits);
    }
    if(port < 1 || port > 65535)
        return string();
    return (host.find(':') != string::npos ? "[" + host + "]" : host) + ":" + to_string(port);
}

string r_request_origin::origin_authority(const string& origin)
{
    auto o = r_string_utils::strip(origin);
    auto sep = o.find("://");
    if(sep == string::npos)
        return string();
    auto scheme = r_string_utils::to_lower(o.substr(0, sep));
    int port = scheme == "http" ? 80 : scheme == "https" ? 443 : 0;
    if(port == 0)
        return string();
    // An origin has no path, query or user part: host_of refuses them.
    return authority_of(o.substr(sep + 3), port);
}

vector<string> r_request_origin::allowed_origins(const string& setting)
{
    vector<string> out;
    string token;
    for(char c : setting + ",")
    {
        if(c == ',' || c == ' ' || c == '\t' || c == ';')
        {
            auto a = origin_authority(token);
            if(!a.empty() && find(out.begin(), out.end(), a) == out.end())
                out.push_back(a);
            token.clear();
        }
        else token.push_back(c);
    }
    return out;
}

bool r_request_origin::is_ip_address(const string& host)
{
    if(host.find(':') != string::npos)
        return _all_of(host, _is_ipv6_char);
    return _is_ipv4(host);
}

vector<string> r_request_origin::own_names(const string& machine_name, const string& allowed_hosts)
{
    vector<string> names;
    auto add = [&names](const string& name) {
        auto host = host_of(name);
        if(!host.empty() && find(names.begin(), names.end(), host) == names.end())
            names.push_back(host);
    };

    auto machine = host_of(machine_name);
    if(!machine.empty())
    {
        add(machine);
        if(machine.find('.') == string::npos)
            add(machine + ".local");
    }

    string token;
    for(char c : allowed_hosts + ",")
    {
        if(c == ',' || c == ' ' || c == '\t' || c == ';')
        {
            add(token);
            token.clear();
        }
        else token.push_back(c);
    }
    return names;
}

string r_request_origin::machine_name()
{
    char buf[256] = {0};
    if(gethostname(buf, (int)sizeof(buf) - 1) != 0)
        return string();
    return string(buf);
}

r_request_origin::verdict r_request_origin::check(int method,
                                                  bool tls,
                                                  const r_nullable<string>& host_header,
                                                  const r_nullable<string>& origin_header,
                                                  const vector<string>& own_names,
                                                  const vector<string>& allowed_origins)
{
    string host;
    if(!host_header.is_null())
    {
        host = host_of(host_header.value());
        if(!tls)
        {
            bool ours = host == "localhost" || is_ip_address(host) ||
                        (!host.empty() && find(own_names.begin(), own_names.end(), host) != own_names.end());
            if(!ours)
                return verdict::unknown_host;
        }
    }

    bool changes = method != r_http::METHOD_GET && method != r_http::METHOD_HEAD && method != r_http::METHOD_OPTIONS;
    if(changes && !origin_header.is_null())
    {
        // Host and port: a page from another web server on this machine is another site's page.
        // An unreadable Origin (empty) matches nothing: not a listed origin, and not a Host, which is never empty here.
        auto from = origin_authority(origin_header.value());
        if(find(allowed_origins.begin(), allowed_origins.end(), from) != allowed_origins.end())
            return verdict::allow;
        auto to = host_header.is_null() ? string() : authority_of(host_header.value(), tls ? 443 : 80);
        if(to.empty() || from != to)
            return verdict::other_origin;
    }

    return verdict::allow;
}
