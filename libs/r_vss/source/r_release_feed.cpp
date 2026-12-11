
#include "r_vss/r_release_feed.h"
#include "r_vss/r_build_info.h"
#include "r_vss/r_plugin_manifest.h"
#include "r_vss/r_system_plugin_host.h"
#include "r_http/r_client_response.h"
#include "r_utils/r_ecdsa.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_file.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_ssl_socket.h"
#include "r_utils/3rdparty/json/json.h"
#include <mbedtls/ssl.h>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <memory>

using namespace r_vss;
using namespace r_utils;
using namespace std;

namespace
{

constexpr int MAX_REDIRECTS = 5;
constexpr size_t MAX_SIGNATURE_BYTES = 1024;

string _lower(string s)
{
    for(auto& c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}

// r_ssl_socket::recv gives up with MBEDTLS_ERR_SSL_WANT_READ after 100 ms without
// application data, and r_client_response takes that for a closed connection (or,
// in a body, for its end). A TLS 1.3 server's session tickets (GitHub's) make it
// common: the socket turns readable, the ticket is consumed, and the response is
// still on its way. This retries those until the request's own deadline. (Fixing
// r_ssl_socket itself would change every revere_cloud connection's timing.)
class patient_socket : public r_socket_base
{
public:
    patient_socket(unique_ptr<r_socket_base> inner, uint64_t timeout_ms) :
        _inner(std::move(inner)),
        _timeout(chrono::milliseconds(timeout_ms))
    {
    }

    void connect(const string& host, int port) override { _inner->connect(host, port); }
    void close() override { _inner->close(); }
    bool valid() const override { return _inner->valid(); }
    int send(const void* buf, size_t len) override { return _inner->send(buf, len); }
    bool wait_till_recv_wont_block(uint64_t& millis) const override { return _inner->wait_till_recv_wont_block(millis); }
    bool wait_till_send_wont_block(uint64_t& millis) const override { return _inner->wait_till_send_wont_block(millis); }
    bool peer_closed() const override { return _inner->peer_closed(); }
    string get_peer_ip() const override { return _inner->get_peer_ip(); }

    int recv(void* buf, size_t len) override
    {
        auto deadline = chrono::steady_clock::now() + _timeout;
        while(true)
        {
            int r = _inner->recv(buf, len);
            bool again = (r == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE);
            if(!again || !_inner->valid() || chrono::steady_clock::now() >= deadline)
                return r;
        }
    }

private:
    unique_ptr<r_socket_base> _inner;
    chrono::milliseconds _timeout;
};

// A TLS socket that checks the server's certificate when this machine has root
// certificates to check it with, and doesn't when it hasn't (r_ssl_socket throws
// then). The plugin's signature is what's trusted either way.
unique_ptr<r_socket_base> _tls_socket()
{
    try
    {
        return make_unique<r_ssl_socket>(true);
    }
    catch(const exception& e)
    {
        R_LOG_WARNING("No root certificates to check the plugin download's server with (%s); relying on its signature alone.", e.what());
        return make_unique<r_ssl_socket>(false);
    }
}

}

r_http_url r_vss::parse_http_url(const string& url)
{
    r_http_url u;
    auto scheme_end = url.find("://");
    if(scheme_end == string::npos)
        R_STHROW(r_invalid_argument_exception, ("Not an absolute URL: %s", url.c_str()));
    u.scheme = _lower(url.substr(0, scheme_end));
    if(u.scheme != "https" && u.scheme != "http")
        R_STHROW(r_invalid_argument_exception, ("Not an http or https URL: %s", url.c_str()));

    auto authority_start = scheme_end + 3;
    auto target_start = url.find_first_of("/?#", authority_start);
    auto authority = url.substr(authority_start, target_start == string::npos ? string::npos : target_start - authority_start);
    if(authority.empty() || authority.find('@') != string::npos)
        R_STHROW(r_invalid_argument_exception, ("No host, or a user name, in URL: %s", url.c_str()));

    u.port = (u.scheme == "https") ? 443 : 80;
    auto colon = authority.rfind(':');
    if(colon != string::npos && authority.find(']') == string::npos)
    {
        auto port = authority.substr(colon + 1);
        if(port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != string::npos)
            R_STHROW(r_invalid_argument_exception, ("Bad port in URL: %s", url.c_str()));
        u.port = stoi(port);
        if(u.port < 1 || u.port > 65535)
            R_STHROW(r_invalid_argument_exception, ("Bad port in URL: %s", url.c_str()));
        authority = authority.substr(0, colon);
    }
    if(authority.empty())
        R_STHROW(r_invalid_argument_exception, ("No host in URL: %s", url.c_str()));
    u.host = authority;

    if(target_start == string::npos)
        u.target = "/";
    else
    {
        u.target = url.substr(target_start);
        auto hash = u.target.find('#');   // never sent
        if(hash != string::npos)
            u.target = u.target.substr(0, hash);
        if(u.target.empty() || u.target[0] != '/')
            u.target = "/" + u.target;
    }
    for(char c : u.target)
    {
        if((unsigned char)c <= 0x20 || c == 0x7f)
            R_STHROW(r_invalid_argument_exception, ("A space or control character in URL: %s", url.c_str()));
    }
    return u;
}

string r_vss::resolve_redirect(const string& from_url, const string& location)
{
    if(location.find("://") != string::npos)
    {
        parse_http_url(location);   // throws if it isn't one
        return location;
    }
    auto from = parse_http_url(from_url);
    if(location.size() >= 2 && location[0] == '/' && location[1] == '/')
        return from.scheme + ":" + location;
    if(!location.empty() && location[0] == '/')
    {
        bool default_port = (from.scheme == "https" && from.port == 443) || (from.scheme == "http" && from.port == 80);
        return from.scheme + "://" + from.host + (default_port ? string() : ":" + to_string(from.port)) + location;
    }
    R_STHROW(r_invalid_argument_exception, ("A redirect to a relative path isn't followed: %s", location.c_str()));
}

vector<uint8_t> r_vss::http_get(const string& url, size_t max_bytes, uint64_t timeout_ms)
{
    string current = url;
    bool was_https = false;
    for(int hop = 0; hop <= MAX_REDIRECTS; ++hop)
    {
        auto u = parse_http_url(current);
        if(was_https && u.scheme != "https")
            R_STHROW(r_exception, ("Refusing a redirect from https to %s", current.c_str()));
        was_https = was_https || u.scheme == "https";

        unique_ptr<r_socket_base> raw;
        if(u.scheme == "https")
            raw = _tls_socket();
        else
            raw = make_unique<r_socket>();
        auto sok = make_unique<patient_socket>(std::move(raw), timeout_ms);
        sok->connect(u.host, u.port);

        // Written here, not by r_client_request: r_uri re-encodes and reorders a query,
        // which breaks a signed CDN URL.
        bool default_port = (u.scheme == "https" && u.port == 443) || (u.scheme == "http" && u.port == 80);
        string request = "GET " + u.target + " HTTP/1.1\r\n"
                         "Host: " + u.host + (default_port ? string() : ":" + to_string(u.port)) + "\r\n"
                         "User-Agent: revere/" + revere_version() + "\r\n"
                         "Accept: */*\r\n"
                         "Connection: close\r\n"
                         "\r\n";
        r_networking::r_send(*sok, request.data(), request.size(), timeout_ms);

        r_http::r_client_response response;
        response.read_response(*sok, timeout_ms);
        int status = response.get_status();

        if(status == 301 || status == 302 || status == 303 || status == 307 || status == 308)
        {
            auto location = response.get_header("location");
            if(location.empty())
                R_STHROW(r_exception, ("A %d redirect with no Location from %s", status, u.host.c_str()));
            current = resolve_redirect(current, location);
            continue;
        }
        if(status == 404)
            R_STHROW(r_not_found_exception, ("Not found: %s", url.c_str()));
        if(status < 200 || status > 299)
            R_STHROW(r_exception, ("HTTP %d from %s", status, u.host.c_str()));
        if(response.get_body_size() > max_bytes)
            R_STHROW(r_exception, ("%s is %zu bytes, more than %zu", url.c_str(), response.get_body_size(), max_bytes));
        auto content_length = response.get_header("content-length");
        if(!content_length.empty() && content_length.find_first_not_of("0123456789") == string::npos &&
           response.get_body_size() != (size_t)stoull(content_length))
            R_STHROW(r_exception, ("The download of %s was cut short: %zu of %s bytes", url.c_str(), response.get_body_size(), content_length.c_str()));
        return response.release_body();
    }
    R_STHROW(r_exception, ("More than %d redirects from %s", MAX_REDIRECTS, url.c_str()));
}

r_release_feed r_vss::github_release_feed()
{
    r_release_feed f;
    f.downloads = "https://github.com/dicroce/revere/releases/download/";
    f.releases = REVERE_RELEASES_API_URL;
    f.github = true;
    return f;
}

r_release_feed r_vss::release_feed_at(const string& base)
{
    parse_http_url(base);   // throws if it isn't one
    auto b = base;
    while(!b.empty() && b.back() == '/')
        b.pop_back();
    r_release_feed f;
    f.downloads = b + "/";
    f.releases = b + "/releases";
    f.github = false;
    return f;
}

r_release_feed r_vss::release_feed_from(const char* feed_url)
{
    if(!feed_url || !*feed_url)
        return github_release_feed();
    try
    {
        auto f = release_feed_at(feed_url);
        R_LOG_WARNING("Releases come from %s (REVERE_RELEASE_FEED_URL), not GitHub", feed_url);
        return f;
    }
    catch(const exception& e)
    {
        R_LOG_ERROR("REVERE_RELEASE_FEED_URL isn't an http or https URL (%s); releases come from GitHub", e.what());
        return github_release_feed();
    }
}

const r_release_feed& r_vss::release_feed()
{
    static const r_release_feed feed = release_feed_from(getenv("REVERE_RELEASE_FEED_URL"));
    return feed;
}

string r_vss::release_asset_url(const r_release_feed& feed, const string& version, const string& asset)
{
    return feed.downloads + "v" + version + "/" + asset;
}

vector<string> r_vss::release_feed_keys(const vector<string>& trusted, const char* test_key_path, bool require_signed)
{
    auto keys = trusted;
    if(!test_key_path || !*test_key_path)
        return keys;
    if(require_signed)
    {
        R_LOG_WARNING("REVERE_RELEASE_FEED_TEST_KEY is set, but this build trusts only the release keys");
        return keys;
    }
    try
    {
        auto bytes = r_fs::read_file(test_key_path);
        string pem(bytes.begin(), bytes.end());
        if(pem.find("-----BEGIN PUBLIC KEY-----") == string::npos)
            R_STHROW(r_invalid_argument_exception, ("no PUBLIC KEY block"));
        keys.push_back(pem);
        R_LOG_WARNING("Trusting the test key in %s for what releases give (REVERE_RELEASE_FEED_TEST_KEY)", test_key_path);
    }
    catch(const exception& e)
    {
        R_LOG_ERROR("REVERE_RELEASE_FEED_TEST_KEY: %s isn't a public key file (%s); not trusted", test_key_path, e.what());
    }
    return keys;
}

const vector<string>& r_vss::release_feed_keys()
{
    static const vector<string> keys = release_feed_keys(trusted_plugin_keys(), getenv("REVERE_RELEASE_FEED_TEST_KEY"),
                                                         signed_system_plugins_required());
    return keys;
}

r_signed_asset r_vss::fetch_signed_asset(const r_release_fetch& fetch, const string& url, size_t max_bytes,
                                         const vector<string>& trusted_keys)
{
    r_signed_asset r;
    vector<uint8_t> body, sig;
    try
    {
        body = fetch(url, max_bytes);
    }
    catch(const r_not_found_exception&)
    {
        r.status = r_plugin_install::not_available;
        r.detail = "not found: " + url;
        return r;
    }
    catch(const exception& e)
    {
        r.status = r_plugin_install::download_failed;
        r.detail = e.what();
        return r;
    }
    try
    {
        sig = fetch(url + ".sig", MAX_SIGNATURE_BYTES);
    }
    catch(const exception& e)
    {
        r.status = r_plugin_install::download_failed;
        r.detail = string("its signature: ") + e.what();
        return r;
    }
    for(const auto& key : trusted_keys)
    {
        if(ecdsa_p256_sha256_verify(key, body.data(), body.size(), sig.data(), sig.size()))
        {
            r.status = r_plugin_install::ok;
            r.text.assign(body.begin(), body.end());
            return r;
        }
    }
    r.status = r_plugin_install::check_failed;
    r.detail = "bad_signature: no trusted key signed " + url;
    return r;
}

const char* r_vss::plugin_install_name(r_plugin_install status)
{
    switch(status)
    {
        case r_plugin_install::ok: return "ok";
        case r_plugin_install::not_available: return "not_available";
        case r_plugin_install::download_failed: return "download_failed";
        case r_plugin_install::check_failed: return "check_failed";
        case r_plugin_install::write_failed: return "write_failed";
    }
    return "unknown";
}

string r_vss::release_base_version(const string& version)
{
    // Three runs of digits, joined by dots.
    size_t i = 0;
    for(int part = 0; part < 3; ++part)
    {
        if(part > 0)
        {
            if(i >= version.size() || version[i] != '.')
                return string();
            ++i;
        }
        size_t start = i;
        while(i < version.size() && isdigit((unsigned char)version[i]))
            ++i;
        if(i == start || i - start > 9)
            return string();
    }
    if(i != version.size() && version[i] != '-')
        return string();
    return version.substr(0, i);
}

int r_vss::compare_release_versions(const string& a, const string& b)
{
    if(a.empty() || release_base_version(a) != a || b.empty() || release_base_version(b) != b)
        R_STHROW(r_invalid_argument_exception, ("Not release versions: \"%s\", \"%s\"", a.c_str(), b.c_str()));
    auto parts = [](const string& v) {
        vector<uint64_t> p;
        size_t i = 0;
        while(i <= v.size() && p.size() < 3)
        {
            size_t dot = v.find('.', i);
            if(dot == string::npos)
                dot = v.size();
            p.push_back(stoull(v.substr(i, dot - i)));
            i = dot + 1;
        }
        return p;
    };
    auto pa = parts(a), pb = parts(b);
    for(size_t i = 0; i < 3; ++i)
    {
        if(pa[i] != pb[i])
            return pa[i] < pb[i] ? -1 : 1;
    }
    return 0;
}

vector<r_published_release> r_vss::parse_published_releases(const string& json)
{
    auto j = nlohmann::json::parse(json, nullptr, false);
    if(!j.is_array())
        R_STHROW(r_invalid_argument_exception, ("The list of releases isn't a JSON array"));

    vector<r_published_release> out;
    for(const auto& rel : j)
    {
        if(!rel.is_object() || !rel.contains("tag_name") || !rel["tag_name"].is_string())
            continue;
        if(rel.value("draft", false) || rel.value("prerelease", false))
            continue;
        auto tag = rel["tag_name"].get<string>();
        if(tag.size() < 2 || tag[0] != 'v')
            continue;
        auto version = tag.substr(1);
        if(release_base_version(version) != version)
            continue;
        r_published_release r;
        r.version = version;
        if(rel.contains("assets") && rel["assets"].is_array())
        {
            for(const auto& a : rel["assets"])
            {
                if(a.is_object() && a.contains("name") && a["name"].is_string())
                    r.assets.push_back(a["name"].get<string>());
            }
        }
        out.push_back(std::move(r));
    }
    return out;
}
