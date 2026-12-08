#ifndef r_vss_r_request_origin_h
#define r_vss_r_request_origin_h

#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include <string>
#include <vector>

namespace r_vss
{

// Which requests the local API answers, by where they say they are going (Host) and where they say they come
// from (Origin). Both headers are a browser's own: a page cannot set or change them.
//
//   - On the plain-HTTP listener (this machine only) the Host must name this machine: localhost, an IP address,
//     the machine's own name, or a name listed in REVERE_ALLOWED_HOSTS (for a reverse proxy that passes its own
//     host name on). A request with no Host is not from a browser and is let through. The HTTPS listener is
//     reached under whatever name its owner gave it, so it takes any Host.
//   - On both listeners, a request that changes something (anything but GET, HEAD and OPTIONS) and carries an
//     Origin must come from the same host it is addressed to: the recorder's own pages. Requests with no Origin
//     (the desktop app, plugins, command-line tools) are let through; the token rules apply to them as before.
namespace r_request_origin
{

// The host of a Host header or of a URL's authority: "Name:8088" -> "name", "[::1]:8443" -> "::1". Lower case,
// without brackets, port or trailing dot. Empty when it is not a host[:port].
R_API std::string host_of(const std::string& authority);

// The host of an Origin header ("https://name:8443" -> "name"). Empty for "null" and anything else that is not
// scheme://host[:port].
R_API std::string origin_host(const std::string& origin);

// Whether a host (as host_of returns it) is an IPv4 or IPv6 address rather than a name.
R_API bool is_ip_address(const std::string& host);

// The names this machine answers to besides localhost and its addresses: its host name, that name with ".local",
// and those in allowed_hosts (REVERE_ALLOWED_HOSTS: names separated by commas or spaces). Lower case.
R_API std::vector<std::string> own_names(const std::string& machine_name, const std::string& allowed_hosts);

// This machine's host name; empty when it can't be read.
R_API std::string machine_name();

enum class verdict
{
    allow,
    unknown_host,   // the Host names some other machine
    other_origin    // a changing request from another site's page
};

// method: an r_http method (METHOD_GET, ...). tls: whether the request arrived on the HTTPS listener.
R_API verdict check(int method,
                    bool tls,
                    const r_utils::r_nullable<std::string>& host_header,
                    const r_utils::r_nullable<std::string>& origin_header,
                    const std::vector<std::string>& own_names);

}

}

#endif
