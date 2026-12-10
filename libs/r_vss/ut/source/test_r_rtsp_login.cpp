#include "test_r_rtsp_login.h"
#include "r_vss/r_rtsp_login.h"
#include "r_utils/r_socket.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <random>
#include <stdexcept>
#include <thread>

using namespace std;
using namespace r_vss;
using namespace r_utils;

REGISTER_TEST_FIXTURE(test_r_rtsp_login);

namespace
{

vector<string> names(initializer_list<const char*> l) { return vector<string>(l.begin(), l.end()); }

// A camera that reads one request per connection and gives each the next scripted answer ("" holds it open and
// says nothing).
struct one_answer_camera
{
    int port {0};
    r_socket listener;
    atomic<bool> stopping {false};
    mutex lock;
    vector<string> requests;
    vector<string> answers;
    thread accept_thread;

    string url(const string& login = string()) const { return "rtsp://" + login + "127.0.0.1:" + to_string(port) + "/stream1"; }

    void start()
    {
        mt19937 gen(random_device{}());
        for(int tries = 0; tries < 50 && port == 0; ++tries)
        {
            int p = 20000 + (int)(gen() % 40000);
            try
            {
                r_socket s;
                s.bind(p, "127.0.0.1");
                s.listen();
                listener = std::move(s);
                port = p;
            }
            catch(...) {}
        }
        if(port == 0)
            throw runtime_error("one_answer_camera: no free port");
        accept_thread = thread([this]() {
            while(!stopping)
            {
                uint64_t wait = 50;
                if(!listener.wait_till_recv_wont_block(wait))
                    continue;
                try
                {
                    auto c = listener.accept();
                    string head;
                    while(!stopping && head.find("\r\n\r\n") == string::npos)
                    {
                        uint64_t w = 50;
                        if(!c.wait_till_recv_wont_block(w))
                            continue;
                        char chunk[4096];
                        int n = c.recv(chunk, sizeof(chunk));
                        if(n <= 0)
                            break;
                        head.append(chunk, (size_t)n);
                    }
                    string answer;
                    {
                        lock_guard<mutex> g(lock);
                        requests.push_back(head);
                        if(!answers.empty())
                        {
                            answer = answers.front();
                            answers.erase(answers.begin());
                        }
                    }
                    if(answer.empty())
                    {
                        // Says nothing until the asker gives up.
                        for(int i = 0; i < 40 && !stopping; ++i)
                            this_thread::sleep_for(chrono::milliseconds(50));
                    }
                    else c.send(answer.data(), answer.size());
                    c.close();
                }
                catch(...) {}
            }
        });
    }

    ~one_answer_camera()
    {
        stopping = true;
        if(accept_thread.joinable())
            accept_thread.join();
    }
};

r_nullable<r_rtsp_login_offer> some(int status, vector<string> schemes)
{
    r_rtsp_login_offer o;
    o.status = status;
    o.schemes = std::move(schemes);
    r_nullable<r_rtsp_login_offer> n;
    n.set_value(o);
    return n;
}

}

void test_r_rtsp_login::test_offer_of_an_answer()
{
    // Basic alone.
    auto o = rtsp_login_offer_of("RTSP/1.0 401 Unauthorized\r\nCSeq: 1\r\nWWW-Authenticate: Basic realm=\"cam\"\r\n\r\n");
    RTF_ASSERT_EQUAL(o.status, 401);
    RTF_ASSERT(o.schemes == names({"basic"}));

    // Digest and Basic, one header each, as offered; the header's name in any case.
    o = rtsp_login_offer_of("RTSP/1.0 401 Unauthorized\r\nCSeq: 1\r\n"
                            "www-authenticate: Digest realm=\"cam\", nonce=\"abc\", stale=FALSE\r\n"
                            "WWW-AUTHENTICATE: Basic realm=\"cam\"\r\n\r\n");
    RTF_ASSERT(o.schemes == names({"digest", "basic"}));

    // Both in one header, with a comma and a word inside a quoted realm: only the challenges' own names count.
    o = rtsp_login_offer_of("RTSP/1.0 401 Unauthorized\r\n"
                            "WWW-Authenticate: Digest realm=\"front, Basic door\", nonce=\"a\\\"b, Negotiate c\", qop=\"auth\", Basic realm=\"cam\"\r\n\r\n");
    RTF_ASSERT(o.schemes == names({"digest", "basic"}));

    // Each once, in lower case; bare line feeds.
    o = rtsp_login_offer_of("RTSP/1.0 401 Unauthorized\nWWW-Authenticate: BASIC realm=\"a\"\nWWW-Authenticate: basic realm=\"b\"\n\n");
    RTF_ASSERT(o.schemes == names({"basic"}));

    // A scheme with no parameters, and one this doesn't know.
    o = rtsp_login_offer_of("RTSP/1.0 401 Unauthorized\r\nWWW-Authenticate: Negotiate\r\nWWW-Authenticate: Basic realm=\"x\"\r\n\r\n");
    RTF_ASSERT(o.schemes == names({"negotiate", "basic"}));

    // Only a 401's challenges are an offer; nothing after the blank line is read.
    o = rtsp_login_offer_of("RTSP/1.0 200 OK\r\nWWW-Authenticate: Basic realm=\"x\"\r\n\r\n");
    RTF_ASSERT_EQUAL(o.status, 200);
    RTF_ASSERT(o.schemes.empty());
    o = rtsp_login_offer_of("RTSP/1.0 401 Unauthorized\r\nCSeq: 1\r\n\r\nWWW-Authenticate: Basic realm=\"x\"\r\n");
    RTF_ASSERT_EQUAL(o.status, 401);
    RTF_ASSERT(o.schemes.empty());

    // Not an RTSP answer: no status, no offer.
    for(auto head : {"", "HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Basic realm=\"x\"\r\n\r\n", "RTSP/1.0\r\n\r\n",
                     "RTSP/1.0 40 x\r\n\r\n", "RTSP/1.0 4011 x\r\n\r\n", "RTSP/1.0 abc\r\n\r\n", "garbage"})
    {
        o = rtsp_login_offer_of(head);
        RTF_ASSERT_EQUAL(o.status, 0);
        RTF_ASSERT(o.schemes.empty());
    }

    // A status with no reason phrase is still one.
    RTF_ASSERT_EQUAL(rtsp_login_offer_of("RTSP/1.0 401\r\nWWW-Authenticate: Basic\r\n\r\n").status, 401);

    // No more than eight schemes are kept from a camera that lists many.
    string many = "RTSP/1.0 401 Unauthorized\r\n";
    for(int i = 0; i < 20; ++i)
        many += "WWW-Authenticate: scheme" + to_string(i) + " realm=\"x\"\r\n";
    RTF_ASSERT_EQUAL(rtsp_login_offer_of(many + "\r\n").schemes.size(), (size_t)8);
}

void test_r_rtsp_login::test_in_the_clear()
{
    RTF_ASSERT(rtsp_login_in_the_clear(some(401, {"basic"}).value()));
    // Basic beside a scheme the stream can't use is still Basic.
    RTF_ASSERT(rtsp_login_in_the_clear(some(401, {"negotiate", "basic"}).value()));
    // Digest offered, in either order: the stream takes Digest.
    RTF_ASSERT(!rtsp_login_in_the_clear(some(401, {"digest", "basic"}).value()));
    RTF_ASSERT(!rtsp_login_in_the_clear(some(401, {"basic", "digest"}).value()));
    RTF_ASSERT(!rtsp_login_in_the_clear(some(401, {"digest"}).value()));
    // No login asked for, or none this knows.
    RTF_ASSERT(!rtsp_login_in_the_clear(some(200, {}).value()));
    RTF_ASSERT(!rtsp_login_in_the_clear(some(401, {}).value()));
    RTF_ASSERT(!rtsp_login_in_the_clear(some(401, {"negotiate"}).value()));
    // Only a refusal is an offer.
    RTF_ASSERT(!rtsp_login_in_the_clear(some(200, {"basic"}).value()));
    RTF_ASSERT(!rtsp_login_in_the_clear(some(0, {"basic"}).value()));

    RTF_ASSERT_EQUAL(string(rtsp_login_message()), string("This camera only offers an unencrypted login, so its password can be read on your network. "
                            "Turn on Digest authentication in the camera's settings if it has it, or keep this camera on a network you trust."));
}

void test_r_rtsp_login::test_target_and_request()
{
    auto t = rtsp_login_target("rtsp://192.168.1.20/stream1");
    RTF_ASSERT(t.ok);
    RTF_ASSERT_EQUAL(t.host, string("192.168.1.20"));
    RTF_ASSERT_EQUAL(t.port, 554);
    RTF_ASSERT_EQUAL(t.url, string("rtsp://192.168.1.20/stream1"));

    // The login in an address is never part of what's sent.
    t = rtsp_login_target("RTSP://admin:s3cr@t@cam.lan:8554/live?x=1");
    RTF_ASSERT(t.ok);
    RTF_ASSERT_EQUAL(t.host, string("cam.lan"));
    RTF_ASSERT_EQUAL(t.port, 8554);
    RTF_ASSERT_EQUAL(t.url, string("rtsp://cam.lan:8554/live?x=1"));
    auto request = rtsp_login_request(t);
    RTF_ASSERT_EQUAL(request, string("DESCRIBE rtsp://cam.lan:8554/live?x=1 RTSP/1.0\r\nCSeq: 1\r\nUser-Agent: Revere\r\nAccept: application/sdp\r\n\r\n"));
    RTF_ASSERT(request.find("admin") == string::npos && request.find("s3cr") == string::npos);
    RTF_ASSERT(request.find("Authorization") == string::npos);

    // No path, and a query with no path.
    RTF_ASSERT_EQUAL(rtsp_login_target("rtsp://10.0.0.5:554").url, string("rtsp://10.0.0.5:554/"));
    t = rtsp_login_target("rtsp://u:p@10.0.0.5?a=b@c");
    RTF_ASSERT(t.ok);
    RTF_ASSERT_EQUAL(t.host, string("10.0.0.5"));
    RTF_ASSERT_EQUAL(t.url, string("rtsp://10.0.0.5?a=b@c"));

    // IPv6.
    t = rtsp_login_target("rtsp://[fe80::1]:8554/s");
    RTF_ASSERT(t.ok);
    RTF_ASSERT_EQUAL(t.host, string("fe80::1"));
    RTF_ASSERT_EQUAL(t.port, 8554);
    t = rtsp_login_target("rtsp://[fe80::1]/s");
    RTF_ASSERT(t.ok);
    RTF_ASSERT_EQUAL(t.port, 554);

    // Not asked: an encrypted stream, another scheme, no host, a bad port, or an address with a line break in it.
    for(auto url : {"rtsps://192.168.1.20/stream1", "http://192.168.1.20/", "192.168.1.20/stream1", "rtsp://", "rtsp:///path",
                    "rtsp://u:p@/path", "rtsp://cam:0/s", "rtsp://cam:65536/s", "rtsp://cam:12ab/s", "rtsp://cam:/s",
                    "rtsp://[fe80::1/s", "rtsp://[fe80::1]x/s", "rtsp://cam/s\r\nRequire: x", "rtsp://cam/a b", ""})
        RTF_ASSERT(!rtsp_login_target(url).ok);
    RTF_ASSERT(!rtsp_login_target("rtsp://cam/" + string(3000, 'a')).ok);
    RTF_ASSERT(rtsp_login_target("rtsp://cam:65535/s").ok);
    RTF_ASSERT(rtsp_login_target("rtsp://cam:1/s").ok);
}

void test_r_rtsp_login::test_asking_a_camera()
{
    one_answer_camera cam;
    cam.answers = {
        "RTSP/1.0 401 Unauthorized\r\nCSeq: 1\r\nWWW-Authenticate: Basic realm=\"cam\"\r\n\r\n",
        "RTSP/1.0 401 Unauthorized\r\nCSeq: 1\r\nWWW-Authenticate: Digest realm=\"cam\", nonce=\"n\"\r\nWWW-Authenticate: Basic realm=\"cam\"\r\n\r\n",
        "RTSP/1.0 200 OK\r\nCSeq: 1\r\nContent-Length: 0\r\n\r\n",
        "HTTP/1.1 400 Bad Request\r\n\r\n",
        // A whole answer, but longer than is read: its challenge sits past the limit.
        string("RTSP/1.0 401 Unauthorized\r\nX-Pad: ") + string(MAX_LOGIN_ANSWER + 4096, 'x') + "\r\nWWW-Authenticate: Basic realm=\"cam\"\r\n\r\n",
        "",
    };
    cam.start();

    // Basic only: asked with no login, even when the address carries one.
    auto a = ask_rtsp_login(cam.url("admin:hunter2@"), 2000);
    RTF_ASSERT(!a.is_null());
    RTF_ASSERT(rtsp_login_in_the_clear(a.value()));
    {
        lock_guard<mutex> g(cam.lock);
        RTF_ASSERT_EQUAL(cam.requests.size(), (size_t)1);
        RTF_ASSERT_EQUAL(cam.requests[0], rtsp_login_request(rtsp_login_target(cam.url())));
        RTF_ASSERT(cam.requests[0].find("hunter2") == string::npos && cam.requests[0].find("Authorization") == string::npos);
    }

    // Digest offered.
    a = ask_rtsp_login(cam.url(), 2000);
    RTF_ASSERT(!a.is_null());
    RTF_ASSERT(a.value().schemes == names({"digest", "basic"}));
    RTF_ASSERT(!rtsp_login_in_the_clear(a.value()));

    // No login needed.
    a = ask_rtsp_login(cam.url(), 2000);
    RTF_ASSERT(!a.is_null());
    RTF_ASSERT_EQUAL(a.value().status, 200);
    RTF_ASSERT(!rtsp_login_in_the_clear(a.value()));

    // Not RTSP, an answer longer than is read, and no answer at all: no offer, and it gives up in time.
    RTF_ASSERT(ask_rtsp_login(cam.url(), 2000).is_null());
    RTF_ASSERT(ask_rtsp_login(cam.url(), 2000).is_null());
    auto began = chrono::steady_clock::now();
    RTF_ASSERT(ask_rtsp_login(cam.url(), 300).is_null());
    RTF_ASSERT(chrono::steady_clock::now() - began < chrono::milliseconds(1500));

    // Nothing listening, and an address that isn't asked: no offer, no throw, no connection.
    size_t before;
    { lock_guard<mutex> g(cam.lock); before = cam.requests.size(); }
    RTF_ASSERT(ask_rtsp_login("rtsp://127.0.0.1:1/stream1", 500).is_null());
    RTF_ASSERT(ask_rtsp_login("rtsps://127.0.0.1:" + to_string(cam.port) + "/stream1", 500).is_null());
    { lock_guard<mutex> g(cam.lock); RTF_ASSERT_EQUAL(cam.requests.size(), before); }
}

void test_r_rtsp_login::test_watch()
{
    mutex lock;
    condition_variable cond;
    map<string, r_nullable<r_rtsp_login_offer>> answers;   // by address
    vector<string> asked;
    bool hold = false;

    r_rtsp_login_watch watch([&](const string& url) {
        unique_lock<mutex> g(lock);
        asked.push_back(url);
        cond.notify_all();
        cond.wait(g, [&]{ return !hold; });
        auto it = answers.find(url);
        if(it == answers.end())
            throw runtime_error("no such camera");
        return it->second;
    });
    auto asked_count = [&]{ lock_guard<mutex> g(lock); return asked.size(); };

    answers["rtsp://a/1"] = some(401, {"basic"});
    answers["rtsp://a/2"] = some(401, {"digest", "basic"});
    answers["rtsp://b/1"] = r_nullable<r_rtsp_login_offer>();

    // Nothing known before a camera is asked.
    RTF_ASSERT(watch.offer("a").is_null());

    watch.check("a", "rtsp://a/1");
    watch.wait_idle();
    RTF_ASSERT(!watch.offer("a").is_null());
    RTF_ASSERT(rtsp_login_in_the_clear(watch.offer("a").value()));
    RTF_ASSERT(watch.offer("b").is_null());

    // A camera that doesn't answer, or whose asking throws, keeps no answer and stops nothing.
    watch.check("b", "rtsp://b/1");
    watch.check("c", "rtsp://nowhere");
    watch.wait_idle();
    RTF_ASSERT(watch.offer("b").is_null());
    RTF_ASSERT(watch.offer("c").is_null());
    RTF_ASSERT_EQUAL(asked_count(), (size_t)3);

    // One that answered before and doesn't now keeps what it said.
    answers["rtsp://a/1"] = r_nullable<r_rtsp_login_offer>();
    watch.check("a", "rtsp://a/1");
    watch.wait_idle();
    RTF_ASSERT(rtsp_login_in_the_clear(watch.offer("a").value()));

    // A new address drops the old answer at once, before the new one is in.
    { lock_guard<mutex> g(lock); hold = true; }
    watch.check("a", "rtsp://a/2");
    RTF_ASSERT(watch.offer("a").is_null());
    { lock_guard<mutex> g(lock); hold = false; }
    cond.notify_all();
    watch.wait_idle();
    RTF_ASSERT(!watch.offer("a").is_null());
    RTF_ASSERT(!rtsp_login_in_the_clear(watch.offer("a").value()));

    // Checks that pile up for one camera are asked once: the one being asked, then the newest.
    answers["rtsp://a/1"] = some(401, {"basic"});
    size_t base = asked_count();
    { lock_guard<mutex> g(lock); hold = true; }
    watch.check("b", "rtsp://b/1");
    { unique_lock<mutex> g(lock); cond.wait(g, [&]{ return asked.size() == base + 1; }); }
    watch.check("a", "rtsp://a/2");
    watch.check("a", "rtsp://a/1");
    watch.check("a", "rtsp://a/2");
    { lock_guard<mutex> g(lock); hold = false; }
    cond.notify_all();
    watch.wait_idle();
    RTF_ASSERT_EQUAL(asked_count(), base + 2);
    { lock_guard<mutex> g(lock); RTF_ASSERT_EQUAL(asked.back(), string("rtsp://a/2")); }
    RTF_ASSERT(!rtsp_login_in_the_clear(watch.offer("a").value()));

    // An answer that comes back after the camera's address moved on is not kept for it: the new address gives no
    // answer here, so anything known afterwards could only be the old one's.
    base = asked_count();
    { lock_guard<mutex> g(lock); hold = true; answers["rtsp://a/2"] = r_nullable<r_rtsp_login_offer>(); }
    watch.check("a", "rtsp://a/1");
    { unique_lock<mutex> g(lock); cond.wait(g, [&]{ return asked.size() == base + 1; }); }
    watch.check("a", "rtsp://a/2");
    { lock_guard<mutex> g(lock); hold = false; }
    cond.notify_all();
    watch.wait_idle();
    RTF_ASSERT_EQUAL(asked_count(), base + 2);
    RTF_ASSERT(watch.offer("a").is_null());
    { lock_guard<mutex> g(lock); answers["rtsp://a/2"] = some(401, {"digest", "basic"}); }
    watch.check("a", "rtsp://a/2");
    watch.wait_idle();
    RTF_ASSERT(!rtsp_login_in_the_clear(watch.offer("a").value()));

    // Forgotten: its answer goes, one waiting is not asked, and one being asked is not kept.
    watch.forget("a");
    RTF_ASSERT(watch.offer("a").is_null());
    base = asked_count();
    { lock_guard<mutex> g(lock); hold = true; }
    watch.check("a", "rtsp://a/1");
    { unique_lock<mutex> g(lock); cond.wait(g, [&]{ return asked.size() == base + 1; }); }
    watch.check("b", "rtsp://b/1");
    watch.forget("a");
    watch.forget("b");
    { lock_guard<mutex> g(lock); hold = false; }
    cond.notify_all();
    watch.wait_idle();
    RTF_ASSERT(watch.offer("a").is_null());
    RTF_ASSERT_EQUAL(asked_count(), base + 1);

    // Asked again after being forgotten, it answers as new.
    watch.check("a", "rtsp://a/1");
    watch.wait_idle();
    RTF_ASSERT(rtsp_login_in_the_clear(watch.offer("a").value()));
}
