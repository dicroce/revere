#include "r_disco/r_url_login.h"
#include "r_utils/r_logger.h"
#include <algorithm>
#include <cctype>

using namespace r_disco;
using namespace std;

static int _hex_value(char c)
{
    if(c >= '0' && c <= '9') return c - '0';
    if(c >= 'a' && c <= 'f') return c - 'a' + 10;
    if(c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// "%40" to '@'. A '%' not followed by two hex digits stays as it is.
static string _percent_decode(const string& s)
{
    string out;
    out.reserve(s.size());
    for(size_t i = 0; i < s.size(); ++i)
    {
        if(s[i] == '%' && i + 2 < s.size() && _hex_value(s[i+1]) >= 0 && _hex_value(s[i+2]) >= 0)
        {
            out += (char)(_hex_value(s[i+1]) * 16 + _hex_value(s[i+2]));
            i += 2;
        }
        else out += s[i];
    }
    return out;
}

r_url_login r_disco::split_url_login(const string& url)
{
    r_url_login result;
    result.url = url;

    auto scheme_end = url.find("://");
    if(scheme_end == string::npos || scheme_end == 0)
        return result;
    auto start = scheme_end + 3;
    auto authority_end = url.find_first_of("/?", start);
    auto at = url.rfind('@', authority_end == string::npos ? string::npos : authority_end - 1);
    if(at == string::npos || at < start)
        return result;

    auto login = url.substr(start, at - start);
    auto colon = login.find(':');
    result.had_login = true;
    result.username = _percent_decode(login.substr(0, colon));
    result.password = colon == string::npos ? string() : _percent_decode(login.substr(colon + 1));
    result.url = url.substr(0, start) + url.substr(at + 1);
    return result;
}

bool r_disco::move_url_login(r_camera& camera)
{
    r_url_login main, sub;
    if(!camera.rtsp_url.is_null())
        main = split_url_login(camera.rtsp_url.value());
    if(!camera.sub_rtsp_url.is_null())
        sub = split_url_login(camera.sub_rtsp_url.value());
    if(!main.had_login && !sub.had_login)
        return false;

    if(main.had_login)
        camera.rtsp_url.set_value(main.url);
    if(sub.had_login)
        camera.sub_rtsp_url.set_value(sub.url);

    auto& login = main.had_login ? main : sub;
    if(login.username.empty())
        return true;

    bool has_own = !camera.rtsp_username.is_null() && !camera.rtsp_username.value().empty();
    bool same = has_own && camera.rtsp_username.value() == login.username &&
                !camera.rtsp_password.is_null() && camera.rtsp_password.value() == login.password;
    if(same)
        return true;
    if(has_own && !camera.xaddrs.is_null())
    {
        R_LOG_WARNING("Camera %s: its URL had a login other than its own; it keeps its own.", camera.id.c_str());
        return true;
    }

    camera.rtsp_username.set_value(login.username);
    camera.rtsp_password.set_value(login.password);
    return true;
}

// The URL as same_stream_address() compares it.
static string _comparable(const string& url)
{
    auto u = split_url_login(url).url;
    auto scheme_end = u.find("://");
    if(scheme_end == string::npos)
        return u;
    auto host = scheme_end + 3;
    auto host_end = min(u.find_first_of("/?", host), u.size());
    transform(u.begin(), u.begin() + host_end, u.begin(), [](unsigned char c) { return (char)tolower(c); });

    const auto scheme = u.substr(0, scheme_end);
    const string own_port = scheme == "rtsp" ? ":554" : scheme == "rtsps" ? ":322" : "";
    if(!own_port.empty() && host_end >= host + own_port.size() &&
       u.compare(host_end - own_port.size(), own_port.size(), own_port) == 0)
    {
        host_end -= own_port.size();
        u.erase(host_end, own_port.size());
    }
    if(u.size() == host_end + 1 && u.back() == '/')
        u.pop_back();
    return u;
}

bool r_disco::same_stream_address(const string& a, const string& b)
{
    return _comparable(a) == _comparable(b);
}

r_utils::r_nullable<r_camera> r_disco::camera_at_address(const vector<r_camera>& cameras, const string& url)
{
    r_utils::r_nullable<r_camera> found;
    for(const auto& c : cameras)
    {
        if(c.rtsp_url.is_null() || !same_stream_address(c.rtsp_url.value(), url))
            continue;
        if(c.state == "assigned")
            return r_utils::r_nullable<r_camera>(c);
        if(found.is_null())
            found.set_value(c);
    }
    return found;
}
