
#include "r_vss/r_network_watch.h"
#include "r_vss/r_request_origin.h"
#include "r_disco/r_url_login.h"
#include "r_utils/r_socket.h"

using namespace r_vss;
using namespace r_disco;
using namespace r_utils;
using namespace std;

namespace
{

// is_ip_address takes IPv6 too, which always has a ':'.
bool _is_ipv4(const string& host)
{
    return r_request_origin::is_ip_address(host) && host.find(':') == string::npos;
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
    return address.empty() ? r_networking::r_network_signature() : r_networking::r_local_ip_for(address);
}
