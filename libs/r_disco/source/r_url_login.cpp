#include "r_disco/r_url_login.h"
#include "r_utils/r_logger.h"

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

// Where the URL's host is, as {start, length}: after the login, up to the port or the path. An IPv6 address is taken
// with its brackets.
static pair<size_t, size_t> _host_at(const string& url)
{
    auto scheme_end = url.find("://");
    if(scheme_end == string::npos || scheme_end == 0)
        return {0, 0};
    auto start = scheme_end + 3;
    auto authority_end = min(url.find_first_of("/?", start), url.size());
    auto at = authority_end == start ? string::npos : url.rfind('@', authority_end - 1);
    if(at != string::npos && at >= start)
        start = at + 1;
    auto end = start;
    if(start < authority_end && url[start] == '[')
    {
        auto bracket = url.find(']', start);
        end = bracket == string::npos || bracket >= authority_end ? start : bracket + 1;
    }
    else end = min(url.find(':', start), authority_end);
    return {start, end - start};
}

string r_disco::url_host(const string& url)
{
    auto [start, length] = _host_at(url);
    auto host = url.substr(start, length);
    return host.size() > 2 && host[0] == '[' ? host.substr(1, host.size() - 2) : host;
}

string r_disco::url_with_host(const string& url, const string& host)
{
    auto [start, length] = _host_at(url);
    if(length == 0)
        return url;
    return url.substr(0, start) + (host.find(':') == string::npos ? host : "[" + host + "]") + url.substr(start + length);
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
