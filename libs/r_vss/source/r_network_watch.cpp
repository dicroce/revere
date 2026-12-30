
#include "r_vss/r_network_watch.h"
#include "r_vss/r_request_origin.h"
#include "r_disco/r_url_login.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_string_utils.h"
#include <algorithm>

using namespace r_vss;
using namespace r_disco;
using namespace r_utils;
using namespace std;

namespace
{

// An IPv4 address in its usual form. "192.168.001.020" is none: macOS takes it, Linux doesn't.
bool _is_ipv4(const string& host)
{
    struct in_addr a;
    char usual[INET_ADDRSTRLEN] = {0};
    return inet_pton(AF_INET, host.c_str(), &a) == 1 && inet_ntop(AF_INET, &a, usual, sizeof(usual)) && host == usual;
}

// The host an RTSP URL names; empty when it has none.
string _rtsp_host(const string& rtsp_url)
{
    // Without the login: a password may hold any character.
    auto url = split_url_login(rtsp_url).url;
    auto scheme_end = url.find("://");
    if(scheme_end == string::npos)
        return string();
    auto start = scheme_end + 3;
    return r_request_origin::host_of(url.substr(start, url.find_first_of("/?", start) - start));
}

}

string r_vss::stream_address(const r_camera& camera)
{
    if(!camera.rtsp_url.is_null())
    {
        auto host = _rtsp_host(camera.rtsp_url.value());
        if(_is_ipv4(host))
            return host;
    }
    return !camera.ipv4.is_null() && _is_ipv4(camera.ipv4.value()) ? camera.ipv4.value() : string();
}

string r_vss::way_to(const string& address)
{
    if(!address.empty())
        return r_networking::r_local_ip_for(address);
    vector<string> own;
    for(auto& a : r_networking::r_get_adapters())
        if(!r_networking::r_network_signature_of({a}).empty())
            own.push_back(a.ipv4_addr);
    sort(own.begin(), own.end());
    return r_string_utils::join(own, ',');
}

bool r_vss::any_still_here(const string& way)
{
    for(auto& ip : r_string_utils::split(way, ','))
        if(r_networking::r_is_own_ip(ip))
            return true;
    return false;
}
