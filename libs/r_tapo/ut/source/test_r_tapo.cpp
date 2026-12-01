#include "test_r_tapo.h"
#include "r_tapo/r_tapo_auth.h"
#include "r_tapo/r_tapo_talk.h"
#include "r_tapo/r_tapo_ts.h"
#include "r_utils/r_md5.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_string_utils.h"
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace std;
using namespace r_utils;
using namespace r_tapo;

REGISTER_TEST_FIXTURE(test_r_tapo);

namespace
{

const string PASSWORD = "not-a-real-cloud-password";

string md5_hex(const string& s)
{
    r_md5 h;
    h.update((const uint8_t*)s.data(), s.size());
    h.finalize();
    return h.get_as_string();
}

map<string, string> headers_of(const string& block)
{
    map<string, string> h;
    for(auto& line : r_string_utils::split(block, "\r\n"))
    {
        auto colon = line.find(':');
        if(colon != string::npos)
            h[r_string_utils::to_lower(r_string_utils::strip(line.substr(0, colon)))] = r_string_utils::strip(line.substr(colon + 1));
    }
    return h;
}

struct client_part
{
    map<string, string> headers;
    string body;
};

// A Tapo camera's port 8800, as go2rtc documents it: a Digest challenge, then a multipart stream both ways.
struct fake_tapo
{
    // How it behaves.
    string encrypt_type {"3"};
    r_tapo_hashes accepts {tapo_hashes(PASSWORD)};
    bool close_after_challenge {false};
    int talk_error {0};
    bool chatter {false};           // sends parts of its own (a heartbeat, a picture) after the talk's answer
    bool silent {false};            // takes the connection and never answers

    // What it saw.
    mutex lock;
    int heads {0};
    int authorized_heads {0};
    vector<string> json_requests;
    vector<client_part> audio;

    r_socket listener;
    int port {0};
    atomic<bool> stopping {false};
    thread accept_thread;
    vector<thread> clients;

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
            throw runtime_error("fake_tapo: no free port");
        accept_thread = thread([this]() {
            while(!stopping)
            {
                uint64_t wait = 50;
                if(!listener.wait_till_recv_wont_block(wait))
                    continue;
                try
                {
                    auto c = make_shared<r_socket>(listener.accept());
                    lock_guard<mutex> g(lock);
                    clients.emplace_back([this, c]() { serve(*c); });
                }
                catch(...) {}
            }
        });
    }

    void stop()
    {
        stopping = true;
        if(accept_thread.joinable())
            accept_thread.join();
        vector<thread> all;
        {
            lock_guard<mutex> g(lock);
            all.swap(clients);
        }
        for(auto& t : all)
            t.join();
        listener.close();
    }

    ~fake_tapo() { stop(); }

    // Reads more into buf; false when the client went away or the camera stops.
    bool more(r_socket& c, string& buf)
    {
        while(!stopping)
        {
            uint64_t wait = 50;
            if(!c.wait_till_recv_wont_block(wait))
                continue;
            char chunk[8192];
            int n = c.recv(chunk, sizeof(chunk));
            if(n <= 0)
                return false;
            buf.append(chunk, (size_t)n);
            return true;
        }
        return false;
    }

    void send(r_socket& c, const string& s) { r_networking::r_send(c, s.data(), s.size(), 2000); }

    string device_part(const string& type, const string& body)
    {
        return "----device-stream-boundary--\r\nContent-Type: " + type + "\r\nContent-Length: " + to_string(body.size()) + "\r\n\r\n" + body + "\r\n";
    }

    bool login_ok(const string& auth)
    {
        auto p = digest_params(auth);
        auto password = encrypt_type == "3" ? accepts.sha256 : accepts.md5;
        auto ha1 = md5_hex("admin:TP-Link IP-Camera:" + password);
        auto ha2 = md5_hex("POST:/stream");
        auto expect = md5_hex(ha1 + ":" + p["nonce"] + ":" + p["nc"] + ":" + p["cnonce"] + ":auth:" + ha2);
        return r_string_utils::starts_with(auth, "Digest ") && p["username"] == "admin" && p["nonce"] == "n0nce" &&
               p["uri"] == "/stream" && p["qop"] == "auth" && p["response"] == expect;
    }

    void serve(r_socket& c)
    {
        string buf;
        if(silent)
        {
            while(more(c, buf))
                ;
            return;
        }
        // The request heads: a challenge, then (logged in) the stream.
        while(true)
        {
            auto end = buf.find("\r\n\r\n");
            if(end == string::npos)
            {
                if(!more(c, buf))
                    return;
                continue;
            }
            auto h = headers_of(buf.substr(0, end));
            buf.erase(0, end + 4);
            auto auth = h.count("authorization") ? h["authorization"] : string();
            {
                lock_guard<mutex> g(lock);
                ++heads;
                if(!auth.empty())
                    ++authorized_heads;
            }
            if(auth.empty() || !login_ok(auth))
            {
                send(c, "HTTP/1.1 401 Unauthorized\r\nWWW-Authenticate: Digest realm=\"TP-Link IP-Camera\", qop=\"auth\", nonce=\"n0nce\", "
                        "encrypt_type=\"" + encrypt_type + "\"\r\nX-Preconn: 1\r\nX-Hb: 5\r\nContent-Length: 7\r\n\r\nrefused");
                if(close_after_challenge)
                    return;
                continue;
            }
            send(c, "HTTP/1.1 200 OK\r\nContent-Type: multipart/mixed;boundary=--device-stream-boundary--\r\nConnection: keep-alive\r\n\r\n");
            break;
        }
        // The client's parts.
        while(true)
        {
            auto at = buf.find("--client-stream-boundary--");
            auto line_end = at == string::npos ? string::npos : buf.find("\r\n", at);
            auto end = line_end == string::npos ? string::npos : buf.find("\r\n\r\n", line_end);
            if(end == string::npos)
            {
                if(!more(c, buf))
                    return;
                continue;
            }
            auto h = headers_of(buf.substr(line_end + 2, end - line_end - 2));
            size_t length = h.count("content-length") ? stoul(h["content-length"]) : 0;
            if(buf.size() < end + 4 + length)
            {
                if(!more(c, buf))
                    return;
                continue;
            }
            client_part p {h, buf.substr(end + 4, length)};
            buf.erase(0, end + 4 + length);
            if(h["content-type"] == "application/json")
            {
                {
                    lock_guard<mutex> g(lock);
                    json_requests.push_back(p.body);
                }
                // A part of its own first, as a camera sends on its stream: the answer is found after it.
                send(c, device_part("text/plain", "hb"));
                if(talk_error)
                    send(c, device_part("application/json", "{\"type\":\"response\",\"seq\":1,\"params\":{\"error_code\":" + to_string(talk_error) + "}}"));
                else send(c, device_part("application/json", "{\"type\":\"response\",\"seq\":1,\"params\":{\"error_code\":0,\"session_id\":\"77\"}}"));
                if(chatter)
                    for(int i = 0; i < 3; ++i)
                        send(c, device_part("video/mp2t", string(1000, 'v')));
            }
            else
            {
                lock_guard<mutex> g(lock);
                audio.push_back(p);
            }
        }
    }
};

// The audio a TS carries for PID pid, PES headers dropped; pts gets each PES's PTS.
string audio_of(const string& ts, vector<uint64_t>& pts)
{
    string pes_all, out;
    vector<string> pes;
    for(size_t i = 0; i + 188 <= ts.size(); i += 188)
    {
        auto p = (const uint8_t*)ts.data() + i;
        uint16_t pid = (uint16_t)(((p[1] & 0x1F) << 8) | p[2]);
        if(pid != r_tapo_ts_muxer::AUDIO_PID)
            continue;
        size_t at = 4;
        if(p[3] & 0x20)
            at += 1 + p[4];
        if(p[1] & 0x40)
            pes.push_back(string());
        pes.back().append((const char*)p + at, 188 - at);
    }
    for(auto& e : pes)
    {
        auto d = (const uint8_t*)e.data();
        uint64_t v = ((uint64_t)(d[9] >> 1) & 0x07) << 30 | (uint64_t)d[10] << 22 | (uint64_t)(d[11] >> 1) << 15 | (uint64_t)d[12] << 7 | (uint64_t)(d[13] >> 1);
        pts.push_back(v);
        size_t len = ((size_t)d[4] << 8) | d[5];
        out.append(e.substr(14, len - 8));
    }
    return out;
}

}

void test_r_tapo::test_hashes()
{
    auto h = tapo_hashes("abc");
    RTF_ASSERT(h.sha256 == "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD");
    RTF_ASSERT(h.md5 == "900150983CD24FB0D6963F7D28E17F72");
    RTF_ASSERT(is_tapo_hash(h.sha256, 64) && is_tapo_hash(h.md5, 32));
    RTF_ASSERT(!is_tapo_hash(r_string_utils::to_lower(h.md5), 32));
    RTF_ASSERT(!is_tapo_hash(h.md5, 64));
    RTF_ASSERT(r_tapo_hashes().empty() && !h.empty());
}

void test_r_tapo::test_digest()
{
    // RFC 2617's example.
    auto c = digest_params("Digest realm=\"testrealm@host.com\", qop=\"auth,auth-int\", nonce=\"dcd98b7102dd2f0e8b11d0f600bfb0c093\", opaque=\"5ccc069c403ebaf9f0171e9517f40e41\"");
    RTF_ASSERT(c["realm"] == "testrealm@host.com" && c["opaque"] == "5ccc069c403ebaf9f0171e9517f40e41");
    auto a = digest_authorization("Mufasa", "Circle Of Life", c, "GET", "/dir/index.html", 1, "0a4f113b");
    RTF_ASSERT(a.find("response=\"6629fae49393a05397450978507c4ef1\"") != string::npos);
    RTF_ASSERT(a.find("nc=00000001") != string::npos && a.find("opaque=\"5ccc069c403ebaf9f0171e9517f40e41\"") != string::npos);

    // The hash a camera's challenge asks for.
    auto h = tapo_hashes(PASSWORD);
    RTF_ASSERT(tapo_digest_password(h, digest_params("Digest realm=\"x\", encrypt_type=\"3\"")) == h.sha256);
    RTF_ASSERT(tapo_digest_password(h, digest_params("Digest realm=\"x\", encrypt_type=\"2\"")) == h.md5);
    RTF_ASSERT(tapo_digest_password(h, digest_params("Digest realm=\"x\"")) == h.md5);
}

void test_r_tapo::test_ts_tables()
{
    r_tapo_ts_muxer m;
    auto t = m.tables();
    RTF_ASSERT(t.size() == 2 * 188);
    // PAT (PID 0), then PMT (PMT_PID), each starting a section, each whole (its CRC over it gives 0).
    RTF_ASSERT(t[0] == 0x47 && (t[1] & 0x40) && ((t[1] & 0x1F) << 8 | t[2]) == 0);
    RTF_ASSERT(t[188] == 0x47 && ((t[189] & 0x1F) << 8 | t[190]) == r_tapo_ts_muxer::PMT_PID);
    for(size_t base : {(size_t)0, (size_t)188})
    {
        size_t at = base + 4;
        if(t[base + 3] & 0x20)
            at += 1 + t[at];
        at += 1 + t[at];                                         // the pointer field
        size_t len = 3 + (((t[at + 1] & 0x0F) << 8) | t[at + 2]);
        RTF_ASSERT(mpeg_crc32(t.data() + at, len) == 0);
    }
    // The PMT's one stream: Tapo's A-law at AUDIO_PID.
    bool found = false;
    for(size_t i = 188; i + 3 < t.size(); ++i)
        if(t[i] == r_tapo_ts_muxer::STREAM_TYPE_PCMA_TAPO && ((t[i + 1] & 0x1F) << 8 | t[i + 2]) == r_tapo_ts_muxer::AUDIO_PID)
            found = true;
    RTF_ASSERT(found);
    // A second time, the continuity counters move on.
    auto again = m.tables();
    RTF_ASSERT((again[3] & 0x0F) == ((t[3] & 0x0F) + 1) % 16);
}

void test_r_tapo::test_ts_audio()
{
    r_tapo_ts_muxer m;
    string twenty_ms(160, 'a'), long_one(400, 'b');
    auto one = m.audio((const uint8_t*)twenty_ms.data(), twenty_ms.size(), 1800);
    RTF_ASSERT(one.size() == 188);                                // 14 + 160 fits one packet, stuffed
    auto three = m.audio((const uint8_t*)long_one.data(), long_one.size(), 3600);
    RTF_ASSERT(three.size() == 3 * 188);
    string all((const char*)one.data(), one.size());
    all.append((const char*)three.data(), three.size());
    for(size_t i = 0; i < all.size(); i += 188)
        RTF_ASSERT((uint8_t)all[i] == 0x47);
    // Continuity counters 0, 1, 2, 3; only each PES's first packet starts a unit.
    for(size_t k = 0; k < 4; ++k)
    {
        RTF_ASSERT(((uint8_t)all[k * 188 + 3] & 0x0F) == k);
        RTF_ASSERT((((uint8_t)all[k * 188 + 1] & 0x40) != 0) == (k == 0 || k == 1));
    }
    vector<uint64_t> pts;
    RTF_ASSERT(audio_of(all, pts) == twenty_ms + long_one);
    RTF_ASSERT(pts.size() == 2 && pts[0] == 1800 && pts[1] == 3600);
}

void test_r_tapo::test_challenge()
{
    fake_tapo cam;
    cam.start();
    r_tapo_talk t("127.0.0.1", cam.port, r_tapo_hashes());
    auto c = t.challenge();
    RTF_ASSERT(c.status == 401 && c.is_tapo());
    RTF_ASSERT(c.digest["encrypt_type"] == "3");
    RTF_ASSERT(c.headers["x-hb"] == "5");
    lock_guard<mutex> g(cam.lock);
    RTF_ASSERT(cam.heads == 1 && cam.authorized_heads == 0);     // nothing sent that a login is in
}

void test_r_tapo::test_talk()
{
    fake_tapo cam;
    cam.start();
    r_tapo_talk t("127.0.0.1", cam.port, tapo_hashes(PASSWORD));
    t.start();
    RTF_ASSERT(t.session_id() == "77");
    RTF_ASSERT(t.talk_answer().find("\"session_id\":\"77\"") != string::npos);
    RTF_ASSERT(!t.parts_seen().empty() && t.parts_seen().front() == "text/plain 2 bytes");
    string pcm(160, (char)0xD5);
    for(int i = 0; i < 3; ++i)
        t.send((const uint8_t*)pcm.data(), pcm.size(), 160);
    auto deadline = chrono::steady_clock::now() + chrono::seconds(2);
    while(chrono::steady_clock::now() < deadline)
    {
        {
            lock_guard<mutex> g(cam.lock);
            if(cam.audio.size() == 3)
                break;
        }
        this_thread::sleep_for(chrono::milliseconds(10));
    }
    lock_guard<mutex> g(cam.lock);
    RTF_ASSERT(cam.json_requests.size() == 1);
    RTF_ASSERT(cam.json_requests[0].find("\"talk\":{\"mode\":\"aec\"}") != string::npos);
    RTF_ASSERT(cam.json_requests[0].find("\"type\":\"request\"") != string::npos);
    RTF_ASSERT(cam.audio.size() == 3);
    string ts;
    for(auto& p : cam.audio)
    {
        RTF_ASSERT(p.headers["content-type"] == "audio/mp2t");
        RTF_ASSERT(p.headers["x-if-encrypt"] == "0");
        RTF_ASSERT(p.headers["x-session-id"] == "77");
        RTF_ASSERT(p.body.size() % 188 == 0);
        ts += p.body;
    }
    // The tables go first, once; then the audio, 20 ms (1800 at 90 kHz) apart.
    RTF_ASSERT(((ts[1] & 0x1F) << 8 | (uint8_t)ts[2]) == 0);
    RTF_ASSERT(cam.audio[0].body.size() == 3 * 188 && cam.audio[1].body.size() == 188);
    vector<uint64_t> pts;
    RTF_ASSERT(audio_of(ts, pts) == pcm + pcm + pcm);
    RTF_ASSERT(pts.size() == 3 && pts[0] == 0 && pts[1] == 1800 && pts[2] == 3600);
}

void test_r_tapo::test_talk_with_md5()
{
    fake_tapo cam;
    cam.encrypt_type = "2";
    cam.start();
    r_tapo_talk t("127.0.0.1", cam.port, tapo_hashes(PASSWORD));
    t.start();
    RTF_ASSERT(t.session_id() == "77");
}

void test_r_tapo::test_wrong_password_is_refused()
{
    fake_tapo cam;
    cam.start();
    r_tapo_talk t("127.0.0.1", cam.port, tapo_hashes("another password"));
    bool refused = false;
    try { t.start(); } catch(const r_tapo_refused&) { refused = true; }
    RTF_ASSERT(refused);
    lock_guard<mutex> g(cam.lock);
    RTF_ASSERT(cam.authorized_heads == 1 && cam.json_requests.empty());
}

void test_r_tapo::test_no_password_is_refused()
{
    fake_tapo cam;
    cam.start();
    r_tapo_talk t("127.0.0.1", cam.port, r_tapo_hashes());
    bool refused = false;
    try { t.start(); } catch(const r_tapo_refused&) { refused = true; }
    RTF_ASSERT(refused);
    lock_guard<mutex> g(cam.lock);
    RTF_ASSERT(cam.heads == 1 && cam.authorized_heads == 0);
}

void test_r_tapo::test_talk_refused_by_the_camera()
{
    fake_tapo cam;
    cam.talk_error = -40401;
    cam.start();
    r_tapo_talk t("127.0.0.1", cam.port, tapo_hashes(PASSWORD));
    bool threw = false, refused = false;
    try { t.start(); } catch(const r_tapo_refused&) { refused = true; } catch(const std::exception& e) { threw = string(e.what()).find("-40401") != string::npos; }
    RTF_ASSERT(threw && !refused);
    RTF_ASSERT(t.talk_answer().find("-40401") != string::npos);
}

void test_r_tapo::test_camera_closing_after_its_challenge()
{
    fake_tapo cam;
    cam.close_after_challenge = true;
    cam.start();
    r_tapo_talk t("127.0.0.1", cam.port, tapo_hashes(PASSWORD));
    t.start();
    RTF_ASSERT(t.session_id() == "77");
}

void test_r_tapo::test_what_the_camera_sends_is_drained()
{
    fake_tapo cam;
    cam.chatter = true;
    cam.start();
    r_tapo_talk t("127.0.0.1", cam.port, tapo_hashes(PASSWORD));
    t.start();
    auto deadline = chrono::steady_clock::now() + chrono::seconds(2);
    while(t.parts_seen().size() < 5 && chrono::steady_clock::now() < deadline)
    {
        t.keep_alive();
        this_thread::sleep_for(chrono::milliseconds(10));
    }
    RTF_ASSERT(t.parts_seen().size() == 5);
    RTF_ASSERT(t.parts_seen()[2] == "video/mp2t 1000 bytes");
    // Sending still goes through after it.
    string pcm(160, (char)0xD5);
    t.send((const uint8_t*)pcm.data(), pcm.size(), 160);
}

void test_r_tapo::test_interrupt()
{
    fake_tapo cam;
    cam.silent = true;
    cam.start();
    r_tapo_talk::options o;
    o.io_timeout_ms = 5000;
    r_tapo_talk t("127.0.0.1", cam.port, tapo_hashes(PASSWORD), o);
    atomic<bool> done {false};
    auto started = chrono::steady_clock::now();
    thread th([&]() { try { t.start(); } catch(...) {} done = true; });
    this_thread::sleep_for(chrono::milliseconds(200));
    t.interrupt();
    th.join();
    RTF_ASSERT(done);
    RTF_ASSERT(chrono::steady_clock::now() - started < chrono::milliseconds(2000));
}
