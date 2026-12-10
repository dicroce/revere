#include "test_r_request_origin.h"
#include "r_vss/r_request_origin.h"
#include "r_http/r_methods.h"
#include "r_utils/r_nullable.h"
#include <string>
#include <vector>

using namespace r_vss;
using namespace r_utils;
using namespace r_http;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_request_origin);

using verdict = r_request_origin::verdict;

static r_nullable<string> _h(const char* value)
{
    r_nullable<string> out;
    if(value)
        out.set_value(string(value));
    return out;
}

static verdict _check(int method, bool tls, const char* host, const char* origin, const vector<string>& names = {})
{
    return r_request_origin::check(method, tls, _h(host), _h(origin), names);
}

void test_r_request_origin::test_host_of()
{
    RTF_ASSERT(r_request_origin::host_of("localhost") == "localhost");
    RTF_ASSERT(r_request_origin::host_of("LocalHost:8088") == "localhost");
    RTF_ASSERT(r_request_origin::host_of(" 127.0.0.1:8088 ") == "127.0.0.1");
    RTF_ASSERT(r_request_origin::host_of("nvr.example.com.") == "nvr.example.com");
    RTF_ASSERT(r_request_origin::host_of("[::1]") == "::1");
    RTF_ASSERT(r_request_origin::host_of("[FE80::1]:8443") == "fe80::1");
    RTF_ASSERT(r_request_origin::host_of("[::ffff:192.168.1.5]:8443") == "::ffff:192.168.1.5");

    // Not a host[:port].
    RTF_ASSERT(r_request_origin::host_of("").empty());
    RTF_ASSERT(r_request_origin::host_of("   ").empty());
    RTF_ASSERT(r_request_origin::host_of("localhost:").empty());
    RTF_ASSERT(r_request_origin::host_of("localhost:80a").empty());
    RTF_ASSERT(r_request_origin::host_of("::1").empty());
    RTF_ASSERT(r_request_origin::host_of("a:b:c").empty());
    RTF_ASSERT(r_request_origin::host_of("[::1").empty());
    RTF_ASSERT(r_request_origin::host_of("[::1]8443").empty());
    RTF_ASSERT(r_request_origin::host_of("[::1]:x").empty());
    RTF_ASSERT(r_request_origin::host_of("[localhost]").empty());
    RTF_ASSERT(r_request_origin::host_of("[abc]").empty());
    RTF_ASSERT(r_request_origin::host_of("[1.2.3.4]").empty());
    RTF_ASSERT(r_request_origin::host_of("[zz::1]").empty());
    RTF_ASSERT(r_request_origin::host_of("local host").empty());
    RTF_ASSERT(r_request_origin::host_of("localhost/path").empty());
    RTF_ASSERT(r_request_origin::host_of("user@localhost").empty());
    RTF_ASSERT(r_request_origin::host_of(".").empty());
}

void test_r_request_origin::test_origin_host()
{
    RTF_ASSERT(r_request_origin::origin_authority("http://localhost:8088") == "localhost:8088");
    RTF_ASSERT(r_request_origin::origin_authority("http://localhost") == "localhost:80");
    RTF_ASSERT(r_request_origin::origin_authority("https://192.168.1.5:8443") == "192.168.1.5:8443");
    RTF_ASSERT(r_request_origin::origin_authority("HTTPS://NVR.example.com") == "nvr.example.com:443");
    RTF_ASSERT(r_request_origin::origin_authority("https://[::1]:8443") == "[::1]:8443");
    RTF_ASSERT(r_request_origin::origin_authority("https://[::1]") == "[::1]:443");

    RTF_ASSERT(r_request_origin::origin_authority("null").empty());
    RTF_ASSERT(r_request_origin::origin_authority("").empty());
    RTF_ASSERT(r_request_origin::origin_authority("localhost:8088").empty());
    RTF_ASSERT(r_request_origin::origin_authority("://localhost").empty());
    RTF_ASSERT(r_request_origin::origin_authority("ftp://localhost").empty());
    RTF_ASSERT(r_request_origin::origin_authority("chrome-extension://abcdef").empty());
    RTF_ASSERT(r_request_origin::origin_authority("http://localhost:8088/").empty());
    RTF_ASSERT(r_request_origin::origin_authority("http://localhost@other.example").empty());
    RTF_ASSERT(r_request_origin::origin_authority("http://other.example?localhost").empty());
    RTF_ASSERT(r_request_origin::origin_authority("http://other.example#localhost").empty());
    RTF_ASSERT(r_request_origin::origin_authority("http://localhost:0").empty());
    RTF_ASSERT(r_request_origin::origin_authority("http://localhost:65536").empty());
    RTF_ASSERT(r_request_origin::origin_authority("http://localhost:0008088").empty());

    RTF_ASSERT(r_request_origin::authority_of("LocalHost", 80) == "localhost:80");
    RTF_ASSERT(r_request_origin::authority_of("localhost:8088", 80) == "localhost:8088");
    RTF_ASSERT(r_request_origin::authority_of("[::1]", 443) == "[::1]:443");
    RTF_ASSERT(r_request_origin::authority_of("[::1]:65535", 443) == "[::1]:65535");
    RTF_ASSERT(r_request_origin::authority_of("bad host", 80).empty());

    RTF_ASSERT((r_request_origin::allowed_origins("https://nvr.example.com, http://proxy:8080;bad https://nvr.example.com:443")
                == vector<string>{"nvr.example.com:443", "proxy:8080"}));
    RTF_ASSERT(r_request_origin::allowed_origins("").empty());
}

void test_r_request_origin::test_is_ip_address()
{
    RTF_ASSERT(r_request_origin::is_ip_address("127.0.0.1"));
    RTF_ASSERT(r_request_origin::is_ip_address("192.168.1.255"));
    RTF_ASSERT(r_request_origin::is_ip_address("::1"));
    RTF_ASSERT(r_request_origin::is_ip_address("fe80::1"));
    RTF_ASSERT(r_request_origin::is_ip_address("::ffff:10.0.0.2"));

    // Names, however much they look like addresses.
    RTF_ASSERT(!r_request_origin::is_ip_address(""));
    RTF_ASSERT(!r_request_origin::is_ip_address("localhost"));
    RTF_ASSERT(!r_request_origin::is_ip_address("127.0.0.1.example.com"));
    RTF_ASSERT(!r_request_origin::is_ip_address("127.0.0"));
    RTF_ASSERT(!r_request_origin::is_ip_address("127.0.0.1.1"));
    RTF_ASSERT(!r_request_origin::is_ip_address("127.0.0.256"));
    RTF_ASSERT(!r_request_origin::is_ip_address("127.0.0.1000"));
    RTF_ASSERT(!r_request_origin::is_ip_address("127..0.1"));
    RTF_ASSERT(!r_request_origin::is_ip_address("127.0.0.a"));
    RTF_ASSERT(!r_request_origin::is_ip_address("1.2.3.4."));
    RTF_ASSERT(!r_request_origin::is_ip_address("g::1"));
}

void test_r_request_origin::test_own_names()
{
    RTF_ASSERT((r_request_origin::own_names("Den-PC", "") == vector<string>{"den-pc", "den-pc.local"}));
    // A full name gets no ".local".
    RTF_ASSERT((r_request_origin::own_names("den.example.com", "") == vector<string>{"den.example.com"}));
    RTF_ASSERT(r_request_origin::own_names("", "").empty());
    // The setting: commas, spaces or semicolons; ports and case dropped; repeats and junk left out.
    RTF_ASSERT((r_request_origin::own_names("den", "NVR.example.com:443, cams.lan;den  bad/name,,")
                == vector<string>{"den", "den.local", "nvr.example.com", "cams.lan"}));
    RTF_ASSERT((r_request_origin::own_names("", "one") == vector<string>{"one"}));
}

void test_r_request_origin::test_plain_listener_wants_a_known_host()
{
    const vector<string> names = {"den-pc", "den-pc.local", "nvr.example.com"};
    for(auto host : {"localhost", "localhost:8088", "LOCALHOST:8088", "127.0.0.1:8088", "127.0.0.1", "[::1]:8088",
                     "192.168.1.5:8088", "den-pc:8088", "Den-PC.local:8088", "nvr.example.com", "localhost.:8088"})
        RTF_ASSERT(_check(METHOD_GET, false, host, nullptr, names) == verdict::allow);

    for(auto host : {"other.example:8088", "other.example", "localhost.other.example:8088", "127.0.0.1.other.example",
                     "notlocalhost", "den-pc.other.example", "", "localhost:", "a b", "::1"})
        RTF_ASSERT(_check(METHOD_GET, false, host, nullptr, names) == verdict::unknown_host);

    // A name is only this machine's when it is listed.
    RTF_ASSERT(_check(METHOD_GET, false, "den-pc:8088", nullptr) == verdict::unknown_host);
    RTF_ASSERT(_check(METHOD_POST, false, "other.example:8088", nullptr, names) == verdict::unknown_host);
    // Refused for the host first, whatever the origin says.
    RTF_ASSERT(_check(METHOD_POST, false, "other.example:8088", "http://other.example:8088", names) == verdict::unknown_host);

    // No Host at all: not a browser.
    RTF_ASSERT(_check(METHOD_GET, false, nullptr, nullptr, names) == verdict::allow);
    RTF_ASSERT(_check(METHOD_POST, false, nullptr, nullptr, names) == verdict::allow);
}

void test_r_request_origin::test_tls_listener_takes_any_host()
{
    for(auto host : {"other.example:8443", "my-home.example.org", "192.168.1.5:8443", "localhost:8443", ""})
    {
        RTF_ASSERT(_check(METHOD_GET, true, host, nullptr) == verdict::allow);
        RTF_ASSERT(_check(METHOD_POST, true, host, nullptr) == verdict::allow);
    }
    // But a changing request from a page still has to come from that host.
    RTF_ASSERT(_check(METHOD_POST, true, "my-home.example.org:8443", "https://my-home.example.org:8443") == verdict::allow);
    RTF_ASSERT(_check(METHOD_POST, true, "my-home.example.org:8443", "https://other.example") == verdict::other_origin);
    RTF_ASSERT(_check(METHOD_POST, true, "127.0.0.1:8443", "https://other.example") == verdict::other_origin);
}

void test_r_request_origin::test_changing_requests_come_from_the_same_host()
{
    // The recorder's own pages.
    RTF_ASSERT(_check(METHOD_POST, false, "localhost:8088", "http://localhost:8088") == verdict::allow);
    RTF_ASSERT(_check(METHOD_POST, false, "127.0.0.1:8088", "http://127.0.0.1:8088") == verdict::allow);
    RTF_ASSERT(_check(METHOD_POST, true, "192.168.1.5:8443", "https://192.168.1.5:8443") == verdict::allow);
    RTF_ASSERT(_check(METHOD_POST, true, "[::1]:8443", "https://[::1]:8443") == verdict::allow);
    RTF_ASSERT(_check(METHOD_POST, false, "LocalHost:8088", "http://localhost:8088") == verdict::allow);
    // The same host on another port or scheme: a development server, or a proxy in front.
    // A development server's pass-through proxy keeps its own Host, so the two match.
    RTF_ASSERT(_check(METHOD_POST, false, "localhost:5173", "http://localhost:5173") == verdict::allow);
    // Default ports either way round.
    RTF_ASSERT(_check(METHOD_POST, false, "localhost", "http://localhost:80") == verdict::allow);
    RTF_ASSERT(_check(METHOD_POST, true, "nvr.lan:443", "https://nvr.lan") == verdict::allow);
    RTF_ASSERT(_check(METHOD_POST, true, "nvr.lan", "https://nvr.lan") == verdict::allow);
    RTF_ASSERT(_check(METHOD_POST, true, "nvr.lan", "http://nvr.lan") == verdict::other_origin);
    // The same host on another port: another web server on this machine, another site's page.
    RTF_ASSERT(_check(METHOD_POST, false, "localhost:8088", "http://localhost:5173") == verdict::other_origin);
    RTF_ASSERT(_check(METHOD_POST, false, "localhost:8088", "http://localhost:3000") == verdict::other_origin);
    RTF_ASSERT(_check(METHOD_POST, false, "localhost:8088", "http://localhost") == verdict::other_origin);
    RTF_ASSERT(_check(METHOD_POST, true, "192.168.1.5:8443", "https://192.168.1.5") == verdict::other_origin);
    RTF_ASSERT(_check(METHOD_POST, false, "localhost", "https://localhost") == verdict::other_origin);
    // Unless the setting names that origin: a proxy that rewrites Host.
    const vector<string> proxy = r_request_origin::allowed_origins("https://nvr.example.com");
    RTF_ASSERT(r_request_origin::check(METHOD_POST, false, _h("127.0.0.1:8088"), _h("https://nvr.example.com"), {}, proxy) == verdict::allow);
    RTF_ASSERT(r_request_origin::check(METHOD_POST, false, _h("127.0.0.1:8088"), _h("https://nvr.example.com:8443"), {}, proxy) == verdict::other_origin);
    RTF_ASSERT(r_request_origin::check(METHOD_POST, false, _h("127.0.0.1:8088"), _h("https://other.example"), {}, proxy) == verdict::other_origin);
    // It doesn't open the Host rule.
    RTF_ASSERT(r_request_origin::check(METHOD_POST, false, _h("nvr.example.com"), _h("https://nvr.example.com"), {}, proxy) == verdict::unknown_host);
    // A proxy that ends HTTPS and passes its Host on: port 443 against this listener's 80, so it lists its origin.
    RTF_ASSERT(_check(METHOD_POST, false, "nvr.example.com", "https://nvr.example.com", {"nvr.example.com"}) == verdict::other_origin);
    RTF_ASSERT(r_request_origin::check(METHOD_POST, false, _h("nvr.example.com"), _h("https://nvr.example.com"), {"nvr.example.com"},
                                       r_request_origin::allowed_origins("https://nvr.example.com")) == verdict::allow);

    // Another site's page.
    RTF_ASSERT(_check(METHOD_POST, false, "localhost:8088", "https://other.example") == verdict::other_origin);
    RTF_ASSERT(_check(METHOD_POST, false, "127.0.0.1:8088", "http://localhost:8088") == verdict::other_origin);
    RTF_ASSERT(_check(METHOD_POST, false, "localhost:8088", "http://localhost.other.example") == verdict::other_origin);
    RTF_ASSERT(_check(METHOD_POST, false, "localhost:8088", "http://other.example/localhost:8088") == verdict::other_origin);
    // A page with no origin of its own (a sandboxed frame, a file), or one that can't be read.
    RTF_ASSERT(_check(METHOD_POST, false, "localhost:8088", "null") == verdict::other_origin);
    RTF_ASSERT(_check(METHOD_POST, false, "localhost:8088", "") == verdict::other_origin);
    RTF_ASSERT(_check(METHOD_POST, false, "localhost:8088", "garbage") == verdict::other_origin);
    // An Origin with no Host to compare it to.
    RTF_ASSERT(_check(METHOD_POST, false, nullptr, "http://localhost:8088") == verdict::other_origin);
    RTF_ASSERT(_check(METHOD_POST, true, "", "https://other.example") == verdict::other_origin);
    // Neither readable: still refused.
    RTF_ASSERT(_check(METHOD_POST, false, nullptr, "null") == verdict::other_origin);
    RTF_ASSERT(_check(METHOD_POST, true, "", "") == verdict::other_origin);

    // Every method that changes something.
    for(int method : {METHOD_POST, METHOD_PUT, METHOD_DELETE, METHOD_PATCH})
    {
        RTF_ASSERT(_check(method, false, "localhost:8088", "https://other.example") == verdict::other_origin);
        RTF_ASSERT(_check(method, false, "localhost:8088", "http://localhost:8088") == verdict::allow);
        // No Origin: the desktop app, plugins, command-line tools.
        RTF_ASSERT(_check(method, false, "localhost:8088", nullptr) == verdict::allow);
    }
}

void test_r_request_origin::test_reading_requests_ignore_origin()
{
    for(int method : {METHOD_GET, METHOD_HEAD, METHOD_OPTIONS})
    {
        RTF_ASSERT(_check(method, false, "localhost:8088", "https://other.example") == verdict::allow);
        RTF_ASSERT(_check(method, true, "192.168.1.5:8443", "null") == verdict::allow);
        // The host rule still applies.
        RTF_ASSERT(_check(method, false, "other.example:8088", "http://other.example:8088") == verdict::unknown_host);
    }
}

void test_r_request_origin::test_machine_name()
{
    // Whatever this machine is called, it reads as one host name (or not at all).
    auto name = r_request_origin::machine_name();
    if(!name.empty())
    {
        auto names = r_request_origin::own_names(name, "");
        RTF_ASSERT(!names.empty());
        RTF_ASSERT(_check(METHOD_GET, false, (name + ":8088").c_str(), nullptr, names) == verdict::allow);
    }
}
