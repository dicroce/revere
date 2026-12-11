#include "test_r_web_password.h"
#include "r_vss/r_web_password.h"
#include "r_vss/r_ws_auth.h"
#include "r_vss/r_appliance.h"
#include "r_http/r_http_exception.h"
#include "r_utils/r_file.h"
#include "r_utils/3rdparty/json/json.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <memory>
#include <random>
#include <string>
#include <vector>

// The /auth_status and /set_password handlers r_ws registers, driven with real
// HTTP requests read from a socket whose peer address the test picks: so the
// appliance flag, the local token and the caller's address all go through the
// same code a request to Revere does.

using namespace r_vss;
using namespace r_http;
using namespace r_utils;
using namespace std;
namespace fs = std::filesystem;
using json = nlohmann::json;

REGISTER_TEST_FIXTURE(test_r_web_password);

static const string LOOPBACK = "127.0.0.1";
static const string LAN = "192.168.1.20";
static const string LOCAL_TOKEN = string(64, 'a');

static string s_top;

namespace
{

// Replays one request's bytes; reports the peer address it was given.
class fake_socket : public r_socket_base
{
public:
    fake_socket(const string& peer, const string& bytes) : _peer(peer), _bytes(bytes) {}

    void connect(const string&, int) override {}
    void close() override { _closed = true; }
    bool valid() const override { return !_closed; }
    int send(const void*, size_t len) override { return (int)len; }
    int recv(void* buf, size_t len) override
    {
        size_t n = min(len, _bytes.size() - _pos);
        memcpy(buf, _bytes.data() + _pos, n);
        _pos += n;
        return (int)n;
    }
    bool wait_till_recv_wont_block(uint64_t&) const override { return true; }
    bool wait_till_send_wont_block(uint64_t&) const override { return true; }
    bool peer_closed() const override { return _pos >= _bytes.size(); }
    string get_peer_ip() const override { return _peer; }

private:
    string _peer;
    string _bytes;
    size_t _pos {0};
    bool _closed {false};
};

struct box
{
    r_ws_auth auth;
    unique_ptr<r_web_password> password;

    box()
    {
        auth.set_local_token(LOCAL_TOKEN);
        password = make_unique<r_web_password>(s_top, auth);
        vector<uint8_t> key(32);
        random_device rd;
        for(auto& b : key)
            b = (uint8_t)rd();
        password->set_master_key(key);
    }
};

void _make_appliance()
{
    string contents = R"({"appliance": true, "claim_secret": "ABCDEFGHIJKLMNOPQRSTUVWXYZ", "label": "ut", "allow_exec": false})";
    r_fs::write_file((const uint8_t*)contents.data(), contents.size(), r_appliance::path(s_top));
}

// extra: more header lines, each ending in \r\n (a proxy's, say).
json _auth_status(box& b, const string& peer, const string& extra = string())
{
    fake_socket sok(peer, "GET /auth_status HTTP/1.1\r\nHost: localhost\r\n" + extra + "\r\n");
    r_server_request request;
    request.read_request(sok);
    auto response = b.password->get_auth_status(sok, request);
    return json::parse(response.get_body_as_string());
}

// The HTTP status /set_password answers: 200, or the status of what it throws.
int _set_password(box& b, const string& peer, const string& new_password, const string& token = string(), const string& current = string(),
                  const string& setup_code = string(), const string& extra = string())
{
    json body;
    body["new_password"] = new_password;
    if(!current.empty())
        body["current_password"] = current;
    if(!setup_code.empty())
        body["setup_code"] = setup_code;
    auto text = body.dump();

    string raw = "POST /set_password HTTP/1.1\r\nHost: localhost\r\nContent-Type: application/json\r\n";
    if(!token.empty())
        raw += "Authorization: Bearer " + token + "\r\n";
    raw += extra;
    raw += "Content-Length: " + to_string(text.size()) + "\r\n\r\n" + text;

    fake_socket sok(peer, raw);
    r_server_request request;
    request.read_request(sok);
    try
    {
        auto response = b.password->post_set_password(sok, request);
        return (int)response.get_status_code();
    }
    catch(const r_http_exception& ex)
    {
        return ex.get_status();
    }
}

string _code_on_disk(box& b)
{
    auto bytes = r_fs::read_file(b.password->setup_code_path());
    auto s = string(bytes.begin(), bytes.end());
    while(!s.empty() && (s.back() == '\n' || s.back() == '\r'))
        s.pop_back();
    return s;
}

bool _is(box& b, const string& password)
{
    auto stored = b.password->load();
    return !stored.is_null() && stored.value() == password;
}

}

void test_r_web_password::setup()
{
    s_top = (fs::temp_directory_path() / ("r_web_password_ut_" + to_string(random_device()()))).string();
    fs::create_directories(s_top);
}

void test_r_web_password::teardown()
{
    error_code ec;
    fs::remove_all(s_top, ec);
}

void test_r_web_password::test_auth_status_normal_install()
{
    box b;
    RTF_ASSERT(!b.password->appliance());

    auto j = _auth_status(b, LOOPBACK);
    RTF_ASSERT(j["password_set"] == false);
    RTF_ASSERT(j["appliance"] == false);
    RTF_ASSERT(j["local"] == true);
    // The first-run screen asks for the setup code, and a caller on this machine is told where it is.
    RTF_ASSERT(j["setup_code"] == true);
    RTF_ASSERT(j["setup_code_file"] == b.password->setup_code_path());

    j = _auth_status(b, LAN);
    RTF_ASSERT(j["local"] == false);
    RTF_ASSERT(j["setup_code"] == true);
    RTF_ASSERT(!j.contains("setup_code_file"));
    j = _auth_status(b, "::1");
    RTF_ASSERT(j["local"] == true);

    b.password->store("pw");
    RTF_ASSERT(_auth_status(b, LAN)["password_set"] == true);
    RTF_ASSERT(!_auth_status(b, LOOPBACK).contains("setup_code"));
    RTF_ASSERT(!_auth_status(b, LOOPBACK).contains("setup_code_file"));
}

void test_r_web_password::test_auth_status_appliance()
{
    _make_appliance();
    box b;
    RTF_ASSERT(b.password->appliance());

    auto j = _auth_status(b, LAN);
    RTF_ASSERT(j["appliance"] == true);
    RTF_ASSERT(j["password_set"] == false);
    RTF_ASSERT(j["local"] == false);
    RTF_ASSERT(_auth_status(b, LOOPBACK)["local"] == true);
    // The claim secret stays out of it.
    RTF_ASSERT(j.dump().find("ABCDEFGHIJ") == string::npos);
    // An appliance is set up from the app: no setup code.
    RTF_ASSERT(!_auth_status(b, LOOPBACK).contains("setup_code"));
    RTF_ASSERT(!b.password->prepare_setup_code());
    RTF_ASSERT(!r_fs::file_exists(b.password->setup_code_path()));
}

void test_r_web_password::test_normal_bootstrap_from_loopback_only()
{
    box b;
    RTF_ASSERT(b.password->prepare_setup_code());
    auto code = _code_on_disk(b);
    RTF_ASSERT(r_appliance::normalize_password(code).size() == 12);

    // Not from another machine, even with the code.
    RTF_ASSERT(_set_password(b, LAN, "first") == 403);
    RTF_ASSERT(_set_password(b, LAN, "first", string(), string(), code) == 403);
    RTF_ASSERT(!b.password->password_set());
    // A wrong code from there gets the same answer, nothing says where the file is, and it isn't counted.
    for(int i = 0; i < r_ws_auth::MAX_FAILED_LOGINS + 1; ++i)
        RTF_ASSERT(_set_password(b, LAN, "first", string(), string(), "AAAA-AAAA-AAAA") == 403);
    RTF_ASSERT(!b.auth.locked_out(LAN));

    // From this machine, not without the code: a program or a web page there can't read it.
    RTF_ASSERT(_set_password(b, LOOPBACK, "first") == 403);
    RTF_ASSERT(_set_password(b, LOOPBACK, "first", b.auth.issue_session()) == 403);
    RTF_ASSERT(_set_password(b, LOOPBACK, "first", string(), "anything") == 403);
    RTF_ASSERT(_set_password(b, LOOPBACK, "first", string(), string(), "WRON-GCOD-E000") == 401);
    RTF_ASSERT(!b.password->password_set());
    // The code stays the same across failures.
    RTF_ASSERT(_code_on_disk(b) == code);

    // With it, typed any way: lower case, no hyphens.
    string typed;
    for(char c : code)
        if(c != '-')
            typed.push_back((char)tolower((unsigned char)c));
    RTF_ASSERT(_set_password(b, LOOPBACK, "first", string(), string(), typed) == 200);
    RTF_ASSERT(_is(b, "first"));
    // Its job done, it's gone, and it is no use for a change.
    RTF_ASSERT(!r_fs::file_exists(b.password->setup_code_path()));
    RTF_ASSERT(_set_password(b, LOOPBACK, "second", string(), string(), code) == 401);
    RTF_ASSERT(_is(b, "first"));
    // A stale code sent along with the current password changes nothing about a change.
    RTF_ASSERT(_set_password(b, LOOPBACK, "second", string(), "first", code) == 200);
    RTF_ASSERT(_is(b, "second"));
}

void test_r_web_password::test_first_password_with_the_local_token()
{
    box b;
    b.password->prepare_setup_code();
    RTF_ASSERT(_set_password(b, LOOPBACK, "first", LOCAL_TOKEN) == 200);
    RTF_ASSERT(_is(b, "first"));
    RTF_ASSERT(!r_fs::file_exists(b.password->setup_code_path()));
}

void test_r_web_password::test_setup_code_guesses_lock_out()
{
    box b;
    b.password->prepare_setup_code();
    auto code = _code_on_disk(b);
    for(int i = 0; i < r_ws_auth::MAX_FAILED_LOGINS; ++i)
        RTF_ASSERT(_set_password(b, LOOPBACK, "first", string(), string(), "AAAA-AAAA-AAAA") == 401);
    // Locked out: even the right code waits.
    RTF_ASSERT(_set_password(b, LOOPBACK, "first", string(), string(), code) == 401);
    RTF_ASSERT(!b.password->password_set());
}

void test_r_web_password::test_setup_code_file()
{
    box b;
    RTF_ASSERT(b.password->prepare_setup_code());
    auto path = b.password->setup_code_path();
    auto code = _code_on_disk(b);
    // Kept across restarts.
    RTF_ASSERT(b.password->prepare_setup_code());
    RTF_ASSERT(_code_on_disk(b) == code);
#ifndef IS_WINDOWS
    // The owner's only.
    auto perms = fs::status(path).permissions();
    RTF_ASSERT((perms & (fs::perms::group_all | fs::perms::others_all)) == fs::perms::none);
#endif
    // A damaged file is replaced.
    string junk = "short\n";
    r_fs::write_file((const uint8_t*)junk.data(), junk.size(), path);
    RTF_ASSERT(b.password->prepare_setup_code());
    RTF_ASSERT(_code_on_disk(b) != "short");
    RTF_ASSERT(r_appliance::normalize_password(_code_on_disk(b)).size() == 12);

    // A stored password removes it; clearing the password writes a new one.
    auto before = _code_on_disk(b);
    b.password->store("pw");
    RTF_ASSERT(!r_fs::file_exists(path));
    RTF_ASSERT(!b.password->prepare_setup_code());
    b.password->clear();
    RTF_ASSERT(r_fs::file_exists(path));
    RTF_ASSERT(_code_on_disk(b) != before);
}

void test_r_web_password::test_setup_code_shape()
{
    for(int i = 0; i < 200; ++i)
    {
        auto code = r_web_password::generate_setup_code();
        RTF_ASSERT(code.size() == 14);
        RTF_ASSERT(code[4] == '-' && code[9] == '-');
        for(size_t j = 0; j < code.size(); ++j)
        {
            if(j == 4 || j == 9)
                continue;
            char c = code[j];
            RTF_ASSERT((c >= 'A' && c <= 'Z') || (c >= '2' && c <= '9'));
            RTF_ASSERT(c != 'O' && c != 'I');
        }
    }
    RTF_ASSERT(r_web_password::generate_setup_code() != r_web_password::generate_setup_code());
    // All 32 symbols turn up: the letters to Z and the digits.
    string seen;
    for(int i = 0; i < 400; ++i)
        seen += r_web_password::generate_setup_code();
    for(char c : string("ABCDEFGHJKLMNPQRSTUVWXYZ23456789"))
        RTF_ASSERT(seen.find(c) != string::npos);

    RTF_ASSERT(r_web_password::setup_code_matches("k7qm x2pr 9dtf", "K7QM-X2PR-9DTF"));
    RTF_ASSERT(r_web_password::setup_code_matches("K7QMX2PR9DTF", "K7QM-X2PR-9DTF\n"));
    RTF_ASSERT(!r_web_password::setup_code_matches("K7QM-X2PR-9DTE", "K7QM-X2PR-9DTF"));
    RTF_ASSERT(!r_web_password::setup_code_matches("", "K7QM-X2PR-9DTF"));
    RTF_ASSERT(!r_web_password::setup_code_matches("", ""));
    RTF_ASSERT(!r_web_password::setup_code_matches("--", " - "));
}

void test_r_web_password::test_normal_change()
{
    box b;
    b.password->store("old");

    RTF_ASSERT(_set_password(b, LAN, "new") == 401);
    RTF_ASSERT(_set_password(b, LAN, "new", string(), "wrong") == 401);
    RTF_ASSERT(_is(b, "old"));

    RTF_ASSERT(_set_password(b, LAN, "new", string(), "old") == 200);
    RTF_ASSERT(_is(b, "new"));

    auto session = b.auth.issue_session();
    RTF_ASSERT(_set_password(b, LAN, "newer", session) == 200);
    RTF_ASSERT(_is(b, "newer"));
    // A change ends every session.
    RTF_ASSERT(!b.auth.valid(session));

    RTF_ASSERT(_set_password(b, LOOPBACK, "newest", LOCAL_TOKEN) == 200);
    RTF_ASSERT(_is(b, "newest"));
}

void test_r_web_password::test_appliance_bootstrap_needs_local_token()
{
    _make_appliance();
    box b;

    // Loopback alone isn't enough on an appliance: no other local process can
    // claim the box before its agent does.
    RTF_ASSERT(_set_password(b, LOOPBACK, "first") == 403);
    RTF_ASSERT(_set_password(b, LOOPBACK, "first", b.auth.issue_session()) == 403);
    RTF_ASSERT(_set_password(b, LOOPBACK, "first", "not-a-token") == 403);
    // Nor a setup code: an appliance has none.
    RTF_ASSERT(_set_password(b, LOOPBACK, "first", string(), string(), "AAAA-AAAA-AAAA") == 403);
    // Nor is the local token from another machine.
    RTF_ASSERT(_set_password(b, LAN, "first", LOCAL_TOKEN) == 403);
    RTF_ASSERT(!b.password->password_set());

    // The agent: loopback with the local token.
    RTF_ASSERT(_set_password(b, LOOPBACK, "first", LOCAL_TOKEN) == 200);
    RTF_ASSERT(_is(b, "first"));
}

void test_r_web_password::test_appliance_change_needs_local_token()
{
    _make_appliance();
    box b;
    b.password->store("cloud-1");

    // The current password, a session or nothing: 403, from anywhere.
    for(const auto& peer : {LAN, LOOPBACK})
    {
        RTF_ASSERT(_set_password(b, peer, "mine", string(), "cloud-1") == 403);
        RTF_ASSERT(_set_password(b, peer, "mine", b.auth.issue_session()) == 403);
        RTF_ASSERT(_set_password(b, peer, "mine") == 403);
    }
    RTF_ASSERT(_is(b, "cloud-1"));

    // The local token (the agent applying a rotated password).
    RTF_ASSERT(_set_password(b, LOOPBACK, "cloud-2", LOCAL_TOKEN) == 200);
    RTF_ASSERT(_is(b, "cloud-2"));
}

// The Plugins page's install and remove are POSTs: a page on another site can make a browser send the session cookie,
// but never the Bearer header, so a POST that carries only the cookie must have no token (no CSRF).
void test_r_web_password::test_post_never_reads_the_cookie()
{
    auto token_of = [](const string& method, const string& headers) {
        fake_socket sok("127.0.0.1", method + " /plugin_store/install HTTP/1.1\r\nHost: localhost\r\n" + headers + "Content-Length: 0\r\n\r\n");
        r_server_request request;
        request.read_request(sok);
        return r_web_password::request_token(request);
    };
    const string cookie = "Cookie: revere_session=tok\r\n";
    RTF_ASSERT(token_of("POST", cookie).is_null());
    RTF_ASSERT(token_of("DELETE", cookie).is_null());
    RTF_ASSERT(!token_of("GET", cookie).is_null() && token_of("GET", cookie).value() == "tok");   // a read may use it
    auto bearer = token_of("POST", "Authorization: Bearer abc\r\n" + cookie);
    RTF_ASSERT(!bearer.is_null() && bearer.value() == "abc");
}

void test_r_web_password::test_a_proxied_request_isnt_from_this_machine()
{
    // From loopback with none of a proxy's headers: this machine. From elsewhere, never.
    RTF_ASSERT(r_web_password::from_this_machine(LOOPBACK, {}));
    RTF_ASSERT(r_web_password::from_this_machine("::1", {{"host", "localhost"}, {"user-agent", "Mozilla/5.0"}, {"x-forwarded", "x"}}));
    RTF_ASSERT(!r_web_password::from_this_machine(LAN, {}));
    RTF_ASSERT(!r_web_password::from_this_machine("", {}));
    // Any one of them, whatever it says (even nothing), in any case.
    for(auto h : {"forwarded", "x-forwarded-for", "x-forwarded-host", "x-forwarded-proto", "x-real-ip", "via", "X-Forwarded-For", "VIA"})
    {
        RTF_ASSERT(!r_web_password::from_this_machine(LOOPBACK, {{h, "127.0.0.1"}}));
        RTF_ASSERT(!r_web_password::from_this_machine(LOOPBACK, {{h, ""}}));
        RTF_ASSERT(!r_web_password::from_this_machine(LAN, {{h, "127.0.0.1"}}));
    }

    // GET /auth_status through a proxy on this machine: not local, and no setup code file.
    box b;
    RTF_ASSERT(b.password->prepare_setup_code());
    auto direct = _auth_status(b, LOOPBACK);
    RTF_ASSERT(direct["local"] == true);
    RTF_ASSERT(direct.contains("setup_code_file"));
    for(auto line : {"X-Forwarded-For: 203.0.113.9\r\n", "Forwarded: for=203.0.113.9\r\n", "X-Real-IP: 203.0.113.9\r\n",
                     "Via: 1.1 proxy\r\n", "X-Forwarded-Proto: https\r\n"})
    {
        auto proxied = _auth_status(b, LOOPBACK, line);
        RTF_ASSERT(proxied["local"] == false);
        RTF_ASSERT(proxied["setup_code"] == true);
        RTF_ASSERT(!proxied.contains("setup_code_file"));
    }

    // POST /set_password through it: the first password isn't set, with the code, a wrong one or the local token,
    // and a wrong code there is neither told where the file is nor counted.
    auto code = _code_on_disk(b);
    const string via = "X-Forwarded-For: 203.0.113.9\r\n";
    RTF_ASSERT(_set_password(b, LOOPBACK, "first", string(), string(), code, via) == 403);
    RTF_ASSERT(_set_password(b, LOOPBACK, "first", LOCAL_TOKEN, string(), string(), via) == 403);
    for(int i = 0; i < r_ws_auth::MAX_FAILED_LOGINS + 1; ++i)
        RTF_ASSERT(_set_password(b, LOOPBACK, "first", string(), string(), "AAAA-AAAA-AAAA", via) == 403);
    RTF_ASSERT(!b.auth.locked_out(LOOPBACK));
    RTF_ASSERT(!b.password->password_set());

    // Straight from this machine it still is.
    RTF_ASSERT(_set_password(b, LOOPBACK, "first", string(), string(), code) == 200);
    RTF_ASSERT(_is(b, "first"));

    // A change once it's set goes by the password, as from anywhere, proxy or not.
    RTF_ASSERT(_set_password(b, LOOPBACK, "second", string(), "first", string(), via) == 200);
    RTF_ASSERT(_is(b, "second"));
}
