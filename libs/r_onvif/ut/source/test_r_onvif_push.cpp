#include "test_r_onvif_push.h"
#include "r_onvif/r_onvif_push.h"
#include "r_onvif/r_onvif_session.h"
#include "r_http/r_web_server.h"
#include "r_utils/r_socket.h"
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace std;
using namespace r_onvif;
using namespace r_utils;
using namespace r_http;

REGISTER_TEST_FIXTURE(test_r_onvif_push);

// A Notify as a camera pushes it (shaped like the pulled messages): one motion change.
static const char* NOTIFY =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
    "<s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\" xmlns:wsnt=\"http://docs.oasis-open.org/wsn/b-2\" "
    "xmlns:tt=\"http://www.onvif.org/ver10/schema\" xmlns:tns1=\"http://www.onvif.org/ver10/topics\">"
    "<s:Body><wsnt:Notify><wsnt:NotificationMessage>"
      "<wsnt:Topic Dialect=\"http://www.onvif.org/ver10/tev/topicExpression/ConcreteSet\">tns1:RuleEngine/CellMotionDetector/Motion</wsnt:Topic>"
      "<wsnt:Message><tt:Message UtcTime=\"2026-11-10T20:48:50Z\" PropertyOperation=\"Changed\">"
        "<tt:Source><tt:SimpleItem Name=\"VideoSourceConfigurationToken\" Value=\"000\"/></tt:Source>"
        "<tt:Data><tt:SimpleItem Name=\"IsMotion\" Value=\"true\"/></tt:Data>"
      "</tt:Message></wsnt:Message>"
    "</wsnt:NotificationMessage></wsnt:Notify></s:Body></s:Envelope>";

static string _post(const string& path, const string& body, const string& extra_headers = "")
{
    return "POST " + path + " HTTP/1.1\r\nHost: x\r\nContent-Type: application/soap+xml\r\n" + extra_headers +
           "Content-Length: " + to_string(body.size()) + "\r\n\r\n" + body;
}

// Sends raw bytes to the listener and returns the status line's code, 0 if the connection closed with no answer.
static int _send_raw(int port, const string& bytes)
{
    r_socket s;
    s.connect("127.0.0.1", port);
    s.send(bytes.data(), bytes.size());
    string got;
    for(int i = 0; i < 100; ++i)
    {
        uint64_t ms = 100;
        if(!s.wait_till_recv_wont_block(ms))
            continue;
        char buf[512];
        int n = 0;
        try { n = s.recv(buf, sizeof(buf)); } catch(...) { break; }
        if(n <= 0)
            break;
        got.append(buf, (size_t)n);
        if(got.find("\r\n") != string::npos)
            break;
    }
    if(got.compare(0, 9, "HTTP/1.1 ") != 0)
        return 0;
    return atoi(got.c_str() + 9);
}

// As _send_raw, but the client reads its answer only after `delay_ms`: the listener has long since answered and closed, so
// an answer sent before a reset is what the client finds (or does not).
static int _send_raw_late(int port, const string& bytes, int delay_ms)
{
    r_socket s;
    s.connect("127.0.0.1", port);
    try { s.send(bytes.data(), bytes.size()); } catch(...) {}
    this_thread::sleep_for(chrono::milliseconds(delay_ms));
    string got;
    for(int i = 0; i < 30; ++i)
    {
        uint64_t ms = 100;
        if(!s.wait_till_recv_wont_block(ms))
            continue;
        char buf[512];
        int n = 0;
        try { n = s.recv(buf, sizeof(buf)); } catch(...) { break; }
        if(n <= 0)
            break;
        got.append(buf, (size_t)n);
        if(got.find("\r\n") != string::npos)
            break;
    }
    if(got.compare(0, 9, "HTTP/1.1 ") != 0)
        return 0;
    return atoi(got.c_str() + 9);
}

void test_r_onvif_push::test_push_head()
{
    auto ok = parse_push_head("POST /onvif/notify/abc123 HTTP/1.1\r\nHost: x\r\ncontent-length: 120\r\n\r\n");
    RTF_ASSERT_EQUAL(ok.status, 0);
    RTF_ASSERT_EQUAL(ok.id, string("abc123"));
    RTF_ASSERT_EQUAL(ok.content_length, (size_t)120);
    // A query is ignored; HTTP/1.0 is fine.
    RTF_ASSERT_EQUAL(parse_push_head("POST /onvif/notify/abc?x=1 HTTP/1.0\r\nContent-Length: 1\r\n\r\n").id, string("abc"));

    // "/" is a camera's own address; it has no id.
    auto bare = parse_push_head("POST / HTTP/1.1\r\nContent-Length: 1800\r\n\r\n");
    RTF_ASSERT_EQUAL(bare.status, 0);
    RTF_ASSERT(bare.id.empty());
    RTF_ASSERT_EQUAL(bare.content_length, (size_t)1800);
    RTF_ASSERT_EQUAL(parse_push_head("POST /?x=1 HTTP/1.1\r\nContent-Length: 1\r\n\r\n").status, 0);
    RTF_ASSERT_EQUAL(parse_push_head("POST // HTTP/1.1\r\nContent-Length: 1\r\n\r\n").status, 404);
    RTF_ASSERT_EQUAL(parse_push_head("POST / HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n").status, 411);

    RTF_ASSERT_EQUAL(parse_push_head("GET /onvif/notify/abc HTTP/1.1\r\nContent-Length: 1\r\n\r\n").status, 405);
    RTF_ASSERT_EQUAL(parse_push_head("POST /other HTTP/1.1\r\nContent-Length: 1\r\n\r\n").status, 404);
    RTF_ASSERT_EQUAL(parse_push_head("POST /onvif/notify/ HTTP/1.1\r\nContent-Length: 1\r\n\r\n").status, 404);
    RTF_ASSERT_EQUAL(parse_push_head("POST /onvif/notify/../../x HTTP/1.1\r\nContent-Length: 1\r\n\r\n").status, 404);
    RTF_ASSERT_EQUAL(parse_push_head("POST /onvif/notify/" + string(65, 'a') + " HTTP/1.1\r\nContent-Length: 1\r\n\r\n").status, 404);
    RTF_ASSERT_EQUAL(parse_push_head("POST /onvif/notify/abc HTTP/1.1\r\n\r\n").status, 411);                         // no length
    RTF_ASSERT_EQUAL(parse_push_head("POST /onvif/notify/abc HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n").status, 411);
    // Both a chunked encoding and a length: not accepted either (the two can disagree about where the body ends).
    RTF_ASSERT_EQUAL(parse_push_head("POST /onvif/notify/abc HTTP/1.1\r\nContent-Length: 5\r\nTransfer-Encoding: chunked\r\n\r\n").status, 411);
    RTF_ASSERT_EQUAL(parse_push_head("POST /onvif/notify/abc HTTP/1.1\r\nContent-Length: 65537\r\n\r\n").status, 413);  // one over the cap
    RTF_ASSERT_EQUAL(parse_push_head("POST /onvif/notify/abc HTTP/1.1\r\nContent-Length: 65536\r\n\r\n").status, 0);   // at it
    RTF_ASSERT_EQUAL(parse_push_head("POST /onvif/notify/abc HTTP/1.1\r\nContent-Length: 99999999999\r\n\r\n").status, 400);
    RTF_ASSERT_EQUAL(parse_push_head("POST /onvif/notify/abc HTTP/1.1\r\nContent-Length: -5\r\n\r\n").status, 400);
    RTF_ASSERT_EQUAL(parse_push_head("POST /onvif/notify/abc HTTP/1.1\r\nContent-Length: 1\r\nContent-Length: 2\r\n\r\n").status, 400);
    RTF_ASSERT_EQUAL(parse_push_head("nonsense\r\n\r\n").status, 400);
    RTF_ASSERT_EQUAL(parse_push_head("POST /onvif/notify/abc FTP/1.1\r\n\r\n").status, 400);
    RTF_ASSERT_EQUAL(parse_push_head("").status, 400);
}

void test_r_onvif_push::test_ids_and_addresses()
{
    auto a = new_push_id();
    auto b = new_push_id();
    RTF_ASSERT_EQUAL(a.size(), (size_t)32);
    RTF_ASSERT(a != b);
    for(char c : a)
        RTF_ASSERT((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));

    RTF_ASSERT(is_ipv4_literal("192.168.1.5"));
    RTF_ASSERT(!is_ipv4_literal("cam.local"));
    RTF_ASSERT(!is_ipv4_literal(""));
    RTF_ASSERT(!is_ipv4_literal("192.168.1"));
    RTF_ASSERT(!is_ipv4_literal("192.168.1.5; rm"));

    RTF_ASSERT(local_ip_for("cam.local").empty());     // not an address
    RTF_ASSERT(local_ip_for("127.0.0.1").empty());     // loopback isn't a LAN address
}

void test_r_onvif_push::test_notify_parse()
{
    auto events = parse_notify(NOTIFY);
    RTF_ASSERT_EQUAL(events.size(), (size_t)1);
    RTF_ASSERT_EQUAL(events[0].topic, string("tns1:RuleEngine/CellMotionDetector/Motion"));
    RTF_ASSERT_EQUAL(events[0].property_operation, string("Changed"));
    RTF_ASSERT_EQUAL(events[0].utc_time, string("2026-11-10T20:48:50Z"));
    RTF_ASSERT_EQUAL(events[0].data.size(), (size_t)1);
    RTF_ASSERT_EQUAL(events[0].data[0].first, string("IsMotion"));
    RTF_ASSERT_EQUAL(events[0].data[0].second, string("true"));
    RTF_ASSERT(parse_notify("<a:Notify xmlns:a=\"urn:x\"/>").empty());
    RTF_ASSERT_THROWS(parse_notify("not xml <"), std::runtime_error);
    RTF_ASSERT_THROWS(parse_notify(""), std::runtime_error);
}

void test_r_onvif_push::test_notify_limits()
{
    // Too large.
    string big = string("<a>") + string(MAX_NOTIFY_BYTES, 'x') + "</a>";
    RTF_ASSERT_THROWS(parse_notify(big), std::runtime_error);

    // Too many messages: one over the cap throws, the cap itself is fine.
    auto message = []() {
        return string("<wsnt:NotificationMessage><wsnt:Topic>t</wsnt:Topic></wsnt:NotificationMessage>");
    };
    auto notify = [&](size_t n) {
        string s = "<s:Envelope xmlns:s=\"x\" xmlns:wsnt=\"y\"><s:Body><wsnt:Notify>";
        for(size_t i = 0; i < n; ++i)
            s += message();
        return s + "</wsnt:Notify></s:Body></s:Envelope>";
    };
    RTF_ASSERT_EQUAL(parse_notify(notify(MAX_NOTIFY_EVENTS)).size(), MAX_NOTIFY_EVENTS);
    RTF_ASSERT_THROWS(parse_notify(notify(MAX_NOTIFY_EVENTS + 1)), std::runtime_error);

    // A DTD with an entity is not expanded: the text stays what it was, and nothing blows up.
    string bomb = "<?xml version=\"1.0\"?><!DOCTYPE x [<!ENTITY a \"aaaaaaaaaa\"><!ENTITY b \"&a;&a;&a;&a;&a;&a;&a;&a;\">]>"
                  "<s:Envelope xmlns:s=\"x\" xmlns:wsnt=\"y\"><s:Body><wsnt:NotificationMessage><wsnt:Topic>&b;</wsnt:Topic></wsnt:NotificationMessage></s:Body></s:Envelope>";
    auto events = parse_notify(bomb);
    RTF_ASSERT(events.empty() || events[0].topic.find("aaaaaaaaaa") == string::npos);
}

void test_r_onvif_push::test_pull_point_support()
{
    auto caps = [](const string& v) {
        return "<s:Envelope xmlns:s=\"x\" xmlns:tt=\"y\"><s:Body><tds:GetCapabilitiesResponse xmlns:tds=\"z\"><tds:Capabilities>"
               "<tt:Events><tt:XAddr>http://1.2.3.4/onvif/events</tt:XAddr>" + v + "</tt:Events></tds:Capabilities></tds:GetCapabilitiesResponse></s:Body></s:Envelope>";
    };
    RTF_ASSERT_EQUAL(parse_ws_pull_point_support(caps("<tt:WSPullPointSupport>false</tt:WSPullPointSupport>")), 0);
    RTF_ASSERT_EQUAL(parse_ws_pull_point_support(caps("<tt:WSPullPointSupport>true</tt:WSPullPointSupport>")), 1);
    RTF_ASSERT_EQUAL(parse_ws_pull_point_support(caps("<tt:WSPullPointSupport> False </tt:WSPullPointSupport>")), 0);
    RTF_ASSERT_EQUAL(parse_ws_pull_point_support(caps("<tt:WSSubscriptionPolicySupport>true</tt:WSSubscriptionPolicySupport>")), -1);
    RTF_ASSERT_EQUAL(parse_ws_pull_point_support(caps("")), -1);
    RTF_ASSERT_EQUAL(parse_ws_pull_point_support("not xml <"), -1);
}

void test_r_onvif_push::test_listener_delivers()
{
    auto l = make_shared<r_onvif_push_listener>("127.0.0.1", 11060, 11079);
    mutex lock;
    vector<string> got;
    l->add("camid", "127.0.0.1", [&](const string& body) {
        lock_guard<mutex> g(lock);
        got.push_back(body);
    });
    RTF_ASSERT_EQUAL(l->url("camid"), "http://127.0.0.1:" + to_string(l->port()) + "/onvif/notify/camid");
    RTF_ASSERT_EQUAL(_send_raw(l->port(), _post("/onvif/notify/camid", NOTIFY)), 200);
    {
        lock_guard<mutex> g(lock);
        RTF_ASSERT_EQUAL(got.size(), (size_t)1);
        RTF_ASSERT_EQUAL(got[0], string(NOTIFY));
    }
    // Whatever follows the body (a pipelined second request, say) is not part of it.
    RTF_ASSERT_EQUAL(_send_raw(l->port(), _post("/onvif/notify/camid", NOTIFY) + "POST /onvif/notify/camid HTTP/1.1\r\n"), 200);
    {
        lock_guard<mutex> g(lock);
        RTF_ASSERT_EQUAL(got.size(), (size_t)2);
        RTF_ASSERT_EQUAL(got[1], string(NOTIFY));
        got.pop_back();
    }
    // The body can come in pieces, after the head.
    {
        r_socket s;
        s.connect("127.0.0.1", l->port());
        string whole = _post("/onvif/notify/camid", NOTIFY);
        size_t cut = whole.find("\r\n\r\n") + 4 + 10;
        s.send(whole.data(), cut);
        this_thread::sleep_for(chrono::milliseconds(100));
        s.send(whole.data() + cut, whole.size() - cut);
        char buf[64];
        uint64_t ms = 3000;
        RTF_ASSERT(s.wait_till_recv_wont_block(ms));
        RTF_ASSERT(s.recv(buf, sizeof(buf)) > 0);
        lock_guard<mutex> g(lock);
        RTF_ASSERT_EQUAL(got.size(), (size_t)2);
        RTF_ASSERT_EQUAL(got[1], string(NOTIFY));
    }
    // Once removed, the id is gone.
    l->remove("camid");
    RTF_ASSERT_EQUAL(_send_raw(l->port(), _post("/onvif/notify/camid", NOTIFY)), 0);   // no camera of this address is left: no answer at all
}

void test_r_onvif_push::test_listener_turns_away()
{
    auto l = make_shared<r_onvif_push_listener>("127.0.0.1", 11060, 11079);
    atomic<int> called {0};
    l->add("mine", "127.0.0.1", [&](const string&) { ++called; });
    l->add("other", "10.9.9.9", [&](const string&) { ++called; });

    RTF_ASSERT_EQUAL(_send_raw(l->port(), _post("/onvif/notify/nobody", NOTIFY)), 404);        // an id nobody has
    RTF_ASSERT_EQUAL(_send_raw(l->port(), _post("/onvif/notify/other", NOTIFY)), 403);         // another camera's id, from this address
    RTF_ASSERT_EQUAL(_send_raw(l->port(), _post("/elsewhere", NOTIFY)), 404);
    RTF_ASSERT_EQUAL(_send_raw(l->port(), "GET /onvif/notify/mine HTTP/1.1\r\n\r\n"), 405);
    RTF_ASSERT_EQUAL(_send_raw(l->port(), "POST /onvif/notify/mine HTTP/1.1\r\n\r\n"), 411);
    RTF_ASSERT_EQUAL(_send_raw(l->port(), "POST /onvif/notify/mine HTTP/1.1\r\nTransfer-Encoding: chunked\r\n\r\n"), 411);
    RTF_ASSERT_EQUAL(_send_raw(l->port(), "POST /onvif/notify/mine HTTP/1.1\r\nContent-Length: 70000\r\n\r\n"), 413);
    // A head that never ends is cut at 8 KB.
    RTF_ASSERT_EQUAL(_send_raw(l->port(), "POST /onvif/notify/mine HTTP/1.1\r\nX: " + string(9000, 'a')), 413);
    // A body shorter than its Content-Length, then nothing, is not delivered (the connection ends).
    {
        r_socket s;
        s.connect("127.0.0.1", l->port());
        string partial = "POST /onvif/notify/mine HTTP/1.1\r\nContent-Length: 100\r\n\r\nshort";
        s.send(partial.data(), partial.size());
        s.close();
        this_thread::sleep_for(chrono::milliseconds(300));
    }
    RTF_ASSERT_EQUAL(called.load(), 0);
    RTF_ASSERT(l->rejected() >= 8);

    // And a caller that isn't any subscribed camera's address gets nothing, not even a refusal.
    r_onvif_push_listener strangers("127.0.0.1", 11080, 11089);
    strangers.add("x", "10.9.9.9", [&](const string&) { ++called; });
    RTF_ASSERT_EQUAL(_send_raw(strangers.port(), _post("/onvif/notify/x", NOTIFY)), 0);
    RTF_ASSERT_EQUAL(called.load(), 0);
}

// The answer is read whole while the client has more in flight than the listener read: closing a socket with unread
// input sends a reset, which on Windows often throws the answer away. Done many times, with every way a request is
// left partly unread: a body refused by its length, a head cut at the limit, a refused id with a body behind it, and
// a request with more bytes after its body.
void test_r_onvif_push::test_listener_answer_survives_unread_input()
{
    auto l = make_shared<r_onvif_push_listener>("127.0.0.1", 11060, 11079);
    atomic<int> called {0};
    l->add("mine", "127.0.0.1", [&](const string&) { ++called; });

    const string big(60 * 1024, 'x');
    for(int i = 0; i < 25; ++i)
    {
        RTF_ASSERT_EQUAL(_send_raw(l->port(), "POST /onvif/notify/mine HTTP/1.1\r\nContent-Length: 70000\r\n\r\n" + big), 413);
        RTF_ASSERT_EQUAL(_send_raw(l->port(), "POST /onvif/notify/mine HTTP/1.1\r\nX: " + string(40000, 'a')), 413);
        RTF_ASSERT_EQUAL(_send_raw(l->port(), _post("/onvif/notify/nobody", big)), 404);
        RTF_ASSERT_EQUAL(_send_raw(l->port(), _post("/onvif/notify/mine", NOTIFY) + big), 200);
    }
    RTF_ASSERT_EQUAL(called.load(), 25);

    // The client reads late, after the listener has answered and closed: the answer is still there.
    for(int i = 0; i < 5; ++i)
    {
        RTF_ASSERT_EQUAL(_send_raw_late(l->port(), "POST /onvif/notify/mine HTTP/1.1\r\nContent-Length: 70000\r\n\r\n" + big, 700), 413);
        RTF_ASSERT_EQUAL(_send_raw_late(l->port(), _post("/onvif/notify/mine", NOTIFY) + big, 700), 200);
    }
}

// A request that was read to its end is answered and let go at once: the drain is only for unread input, so a client
// that keeps its connection open after a 200 doesn't hold the listener's thread.
void test_r_onvif_push::test_listener_lets_go_of_a_finished_request()
{
    auto l = make_shared<r_onvif_push_listener>("127.0.0.1", 11060, 11079);
    l->add("mine", "127.0.0.1", [&](const string&) {});

    r_socket s;
    s.connect("127.0.0.1", l->port());
    string req = _post("/onvif/notify/mine", NOTIFY);
    s.send(req.data(), req.size());
    char buf[512];
    uint64_t ms = 3000;
    RTF_ASSERT(s.wait_till_recv_wont_block(ms));
    RTF_ASSERT(s.recv(buf, sizeof(buf)) > 0);
    // The answer is in; the client stays connected and silent. The listener closes its side without waiting.
    auto t0 = chrono::steady_clock::now();
    ms = 3000;
    bool closed = false;
    if(s.wait_till_recv_wont_block(ms))
    {
        int n = 0;
        try { n = s.recv(buf, sizeof(buf)); } catch(...) { n = -1; }
        closed = n <= 0;
    }
    auto waited = chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now() - t0).count();
    RTF_ASSERT(closed);
    RTF_ASSERT(waited < 300);

    // A request with more bytes after its body (a pipelined second one) is answered and its connection closed for
    // sending at once, though the client stays silent: the client sees the end without waiting out the drain.
    {
        r_socket p;
        p.connect("127.0.0.1", l->port());
        string two = req + "POST /onvif/notify/mine HTTP/1.1\r\n";
        p.send(two.data(), two.size());
        uint64_t w = 3000;
        RTF_ASSERT(p.wait_till_recv_wont_block(w));
        RTF_ASSERT(p.recv(buf, sizeof(buf)) > 0);
        auto start = chrono::steady_clock::now();
        w = 3000;
        bool ended = false;
        if(p.wait_till_recv_wont_block(w))
        {
            int n = 0;
            try { n = p.recv(buf, sizeof(buf)); } catch(...) { n = -1; }
            ended = n <= 0;
        }
        RTF_ASSERT(ended);
        RTF_ASSERT(chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now() - start).count() < 300);
    }

    // The listener has a few threads, one per connection being served. Many clients that each get their 200 and keep
    // their connection open must not keep them busy (500 ms each, if every reply drained): the next client is
    // answered at once.
    {
        vector<unique_ptr<r_socket>> held;
        // All sent first, then all read: the listener has 4 workers and room for 16 waiting, so 15 is within what it can hold.
        for(int i = 0; i < 15; ++i)
        {
            auto c = make_unique<r_socket>();
            c->connect("127.0.0.1", l->port());
            c->send(req.data(), req.size());
            held.push_back(std::move(c));
        }
        for(auto& c : held)
        {
            uint64_t w = 10000;
            RTF_ASSERT(c->wait_till_recv_wont_block(w));
            RTF_ASSERT(c->recv(buf, sizeof(buf)) > 0);
        }
        auto start = chrono::steady_clock::now();
        RTF_ASSERT_EQUAL(_send_raw(l->port(), req), 200);
        RTF_ASSERT(chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now() - start).count() < 400);
    }

    // A refused request with nothing left unread (a complete small body) is let go quickly too.
    r_socket t;
    t.connect("127.0.0.1", l->port());
    string req404 = _post("/onvif/notify/nobody", NOTIFY);
    t.send(req404.data(), req404.size());
    ms = 3000;
    RTF_ASSERT(t.wait_till_recv_wont_block(ms));
    RTF_ASSERT(t.recv(buf, sizeof(buf)) > 0);
}

// The drain has limits: a client that keeps sending after a refusal is read for about half a second, or 64 KB, and
// then the connection is closed on it.
void test_r_onvif_push::test_listener_drain_is_bounded()
{
    auto l = make_shared<r_onvif_push_listener>("127.0.0.1", 11060, 11079);
    l->add("mine", "127.0.0.1", [&](const string&) {});

    r_socket s;
    s.connect("127.0.0.1", l->port());
    string head = "POST /onvif/notify/mine HTTP/1.1\r\nContent-Length: 70000\r\n\r\n";
    s.send(head.data(), head.size());
    auto t0 = chrono::steady_clock::now();
    const string piece(1024, 'y');
    bool ended = false;
    // The listener closes its sending side at once, so the client reads an end almost at once; what shows that it stopped
    // reading is that sending to it fails.
    for(int i = 0; i < 400 && !ended; ++i)   // up to 4 s of a client that never stops
    {
        try { if(s.send(piece.data(), piece.size()) <= 0) ended = true; }
        catch(...) { ended = true; }
        this_thread::sleep_for(chrono::milliseconds(10));
    }
    auto elapsed = chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now() - t0).count();
    RTF_ASSERT(ended);
    RTF_ASSERT(elapsed < 2500);
}

// The drain, seen from the client on every platform: after the refusal is read the client goes on writing the rest of
// what it was sending, and those writes succeed because the listener is still reading them. Without the drain (or with a
// both-ways shutdown, which ends the listener's reading) the listener has closed by then, and the writes fail with a
// reset or a broken pipe.
void test_r_onvif_push::test_listener_keeps_reading_after_its_reply()
{
    auto l = make_shared<r_onvif_push_listener>("127.0.0.1", 11060, 11079);
    l->add("mine", "127.0.0.1", [&](const string&) {});

    r_socket s;
    s.connect("127.0.0.1", l->port());
    string head = "POST /onvif/notify/mine HTTP/1.1\r\nContent-Length: 70000\r\n\r\n" + string(2048, 'x');
    RTF_ASSERT(s.send(head.data(), head.size()) > 0);

    // The refusal, read whole.
    char buf[512];
    string got;
    for(int i = 0; i < 50 && got.find("\r\n") == string::npos; ++i)
    {
        uint64_t ms = 100;
        if(!s.wait_till_recv_wont_block(ms))
            continue;
        int n = 0;
        try { n = s.recv(buf, sizeof(buf)); } catch(...) { break; }
        if(n <= 0)
            break;
        got.append(buf, (size_t)n);
    }
    RTF_ASSERT(got.compare(0, 12, "HTTP/1.1 413") == 0);

    // The rest of the body, a piece every 10 ms for 200 ms: all of it is taken.
    const string piece(1024, 'y');
    int failed = 0;
    for(int i = 0; i < 20; ++i)
    {
        int n = -1;
        try { n = s.send(piece.data(), piece.size()); } catch(...) {}
        if(n <= 0)
            ++failed;
        this_thread::sleep_for(chrono::milliseconds(10));
    }
    RTF_ASSERT_EQUAL(failed, 0);
}

void test_r_onvif_push::test_listener_bare_path()
{
    // A camera that posts to "/" whatever address it was given: the caller's address says whose it is.
    auto l = make_shared<r_onvif_push_listener>("127.0.0.1", 11060, 11079);
    atomic<int> a {0}, b {0};
    l->add("one", "127.0.0.1", [&](const string&) { ++a; });
    l->add("elsewhere", "10.9.9.9", [&](const string&) { ++b; });
    RTF_ASSERT_EQUAL(_send_raw(l->port(), _post("/", NOTIFY)), 200);
    RTF_ASSERT_EQUAL(a.load(), 1);
    RTF_ASSERT_EQUAL(b.load(), 0);

    // Two subscriptions from one address can't be told apart by it: nothing is delivered.
    l->add("two", "127.0.0.1", [&](const string&) { ++b; });
    RTF_ASSERT_EQUAL(_send_raw(l->port(), _post("/", NOTIFY)), 404);
    RTF_ASSERT_EQUAL(a.load(), 1);
    RTF_ASSERT_EQUAL(b.load(), 0);
    // The path with an id still picks one.
    RTF_ASSERT_EQUAL(_send_raw(l->port(), _post("/onvif/notify/two", NOTIFY)), 200);
    RTF_ASSERT_EQUAL(b.load(), 1);

    // And a caller that isn't a subscribed camera's gets nothing at "/" either.
    l->remove("one");
    l->remove("two");
    RTF_ASSERT_EQUAL(_send_raw(l->port(), _post("/", NOTIFY)), 0);
    RTF_ASSERT_EQUAL(a.load(), 1);
}

void test_r_onvif_push::test_granted_seconds()
{
    auto resp = [](const string& now, const string& end) {
        return "<s:Envelope xmlns:s=\"x\" xmlns:wsnt=\"y\" xmlns:wsa=\"z\"><s:Body><wsnt:SubscribeResponse>"
               "<wsnt:SubscriptionReference><wsa:Address>http://1.2.3.4/event_service/0</wsa:Address></wsnt:SubscriptionReference>"
               "<wsnt:CurrentTime>" + now + "</wsnt:CurrentTime><wsnt:TerminationTime>" + end + "</wsnt:TerminationTime>"
               "</wsnt:SubscribeResponse></s:Body></s:Envelope>";
    };
    // The camera's clock being hours wrong doesn't matter: only the two of them against each other.
    RTF_ASSERT_EQUAL(parse_subscribe_response(resp("2026-11-10T20:48:50Z", "2026-11-10T20:49:50Z")).granted_seconds, 60);
    RTF_ASSERT_EQUAL(parse_subscribe_response(resp("2026-11-10T23:59:30Z", "2026-11-11T00:00:30Z")).granted_seconds, 60);   // across midnight
    RTF_ASSERT_EQUAL(parse_subscribe_response(resp("2026-12-31T23:59:30Z", "2027-01-01T00:01:30Z")).granted_seconds, 120);  // and a year
    RTF_ASSERT_EQUAL(parse_subscribe_response(resp("2026-11-10T20:48:50.5Z", "2026-11-10T20:49:50.5Z")).granted_seconds, 60);
    // Not said, not usable, or not sensible: 0.
    RTF_ASSERT_EQUAL(parse_subscribe_response(resp("2026-11-10T20:48:50Z", "2026-11-10T20:48:50Z")).granted_seconds, 0);
    RTF_ASSERT_EQUAL(parse_subscribe_response(resp("2026-11-10T20:49:50Z", "2026-11-10T20:48:50Z")).granted_seconds, 0);
    RTF_ASSERT_EQUAL(parse_subscribe_response(resp("2026-11-10T20:48:50Z", "2026-11-20T20:48:50Z")).granted_seconds, 0);
    RTF_ASSERT_EQUAL(parse_subscribe_response(resp("soon", "later")).granted_seconds, 0);
    RTF_ASSERT_EQUAL(parse_subscribe_response(resp("2026-13-40T20:48:50Z", "2026-11-10T20:49:50Z")).granted_seconds, 0);
    // A response with no CurrentTime (the existing test's) leaves it 0.
    RTF_ASSERT_EQUAL(parse_subscribe_response("<s:Envelope xmlns:s=\"x\" xmlns:wsnt=\"y\" xmlns:wsa=\"z\"><s:Body><wsnt:SubscribeResponse>"
        "<wsnt:SubscriptionReference><wsa:Address>http://1.2.3.4/a</wsa:Address></wsnt:SubscriptionReference>"
        "<wsnt:TerminationTime>2026-11-10T20:50:50Z</wsnt:TerminationTime></wsnt:SubscribeResponse></s:Body></s:Envelope>").granted_seconds, 0);
}

void test_r_onvif_push::test_remove_waits_for_a_running_handler()
{
    // The handler may use what its owner frees after remove() returns, so remove() waits for a call that has started.
    auto l = make_shared<r_onvif_push_listener>("127.0.0.1", 11060, 11079);
    atomic<bool> started {false}, finished {false};
    l->add("slow", "127.0.0.1", [&](const string&) {
        started = true;
        this_thread::sleep_for(chrono::milliseconds(500));
        finished = true;
    });
    thread caller([&]() { _send_raw(l->port(), _post("/onvif/notify/slow", NOTIFY)); });
    for(int i = 0; i < 200 && !started; ++i)
        this_thread::sleep_for(chrono::milliseconds(10));
    RTF_ASSERT(started.load());
    RTF_ASSERT(!finished.load());
    l->remove("slow");
    RTF_ASSERT(finished.load());     // not returned before the handler did
    caller.join();

    // And once removed, a request that was still arriving isn't handed to it.
    atomic<int> called {0};
    l->add("gone", "127.0.0.1", [&](const string&) { ++called; });
    l->remove("gone");
    RTF_ASSERT_EQUAL(_send_raw(l->port(), _post("/onvif/notify/gone", NOTIFY)), 0);
    RTF_ASSERT_EQUAL(called.load(), 0);
}

void test_r_onvif_push::test_listener_shares_and_ports()
{
    auto a = r_onvif_push_listener::acquire("127.0.0.1", 11090, 11099);
    auto b = r_onvif_push_listener::acquire("127.0.0.1", 11090, 11099);
    RTF_ASSERT(a.get() == b.get());
    RTF_ASSERT_EQUAL(a->port(), 11090);

    // The next listener takes the next port in the range; a range with nothing free throws.
    r_onvif_push_listener second("127.0.0.1", 11090, 11099);
    RTF_ASSERT_EQUAL(second.port(), 11091);
    RTF_ASSERT_THROWS(r_onvif_push_listener("127.0.0.1", 11090, 11091), std::runtime_error);

    // Let go, and the port is free again.
    int port = a->port();
    a.reset();
    b.reset();
    auto c = r_onvif_push_listener::acquire("127.0.0.1", 11090, 11099);
    RTF_ASSERT_EQUAL(c->port(), port);
}

void test_r_onvif_push::test_subscribe_renew_unsubscribe()
{
    mutex lock;
    vector<pair<string, string>> calls;   // the SOAP action's operation and the request body
    auto envelope = [](const string& body) {
        return "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\" xmlns:wsnt=\"http://docs.oasis-open.org/wsn/b-2\" "
               "xmlns:wsa=\"http://www.w3.org/2005/08/addressing\" xmlns:tev=\"http://www.onvif.org/ver10/events/wsdl\"><s:Body>" + body + "</s:Body></s:Envelope>";
    };
    r_web_server<r_socket> ws(11100, "127.0.0.1");
    auto answer = [&](const r_web_server<r_socket>&, r_socket&, const r_server_request& req) {
        const string body = req.get_body_as_string();
        string op = body.find("Subscribe") != string::npos && body.find("Unsubscribe") == string::npos ? "Subscribe" :
                    body.find("Unsubscribe") != string::npos ? "Unsubscribe" : body.find("Renew") != string::npos ? "Renew" : "other";
        {
            lock_guard<mutex> g(lock);
            calls.push_back({op, body});
        }
        r_server_response response(response_ok);
        response.set_content_type("application/soap+xml");
        if(op == "Subscribe")
            response.set_body(envelope("<wsnt:SubscribeResponse><wsnt:SubscriptionReference><wsa:Address>http://127.0.0.1:11100/onvif/sub1</wsa:Address>"
                                       "</wsnt:SubscriptionReference><wsnt:TerminationTime>2026-11-10T20:50:50Z</wsnt:TerminationTime></wsnt:SubscribeResponse>"));
        else
            response.set_body(envelope("<wsnt:" + op + "Response/>"));
        return response;
    };
    ws.add_route(METHOD_POST, "/onvif/events", answer);
    ws.add_route(METHOD_POST, "/onvif/sub1", answer);
    ws.start();
    for(int i = 0; i < 200; ++i)
    {
        try { r_socket probe; probe.connect("127.0.0.1", 11100); probe.close(); break; }
        catch(...) { this_thread::sleep_for(chrono::milliseconds(10)); }
    }

    r_onvif_cam cam("127.0.0.1", 11100, "http", "/onvif/device_service", r_nullable<string>(), r_nullable<string>());
    auto sub = cam.subscribe_push("http://127.0.0.1:11100/onvif/events", "http://192.168.1.5:11040/onvif/notify/abc", 120);
    RTF_ASSERT_EQUAL(sub.address, string("http://127.0.0.1:11100/onvif/sub1"));
    cam.renew(sub, 120);
    cam.unsubscribe(sub);
    ws.stop();

    lock_guard<mutex> g(lock);
    RTF_ASSERT_EQUAL(calls.size(), (size_t)3);
    RTF_ASSERT_EQUAL(calls[0].first, string("Subscribe"));
    RTF_ASSERT(calls[0].second.find("<wsa:Address>http://192.168.1.5:11040/onvif/notify/abc</wsa:Address>") != string::npos);
    RTF_ASSERT(calls[0].second.find("ConsumerReference") != string::npos);
    RTF_ASSERT(calls[0].second.find("<wsnt:InitialTerminationTime>PT120S</wsnt:InitialTerminationTime>") != string::npos);
    RTF_ASSERT_EQUAL(calls[1].first, string("Renew"));
    RTF_ASSERT(calls[1].second.find("PT120S") != string::npos);
    RTF_ASSERT_EQUAL(calls[2].first, string("Unsubscribe"));
}
