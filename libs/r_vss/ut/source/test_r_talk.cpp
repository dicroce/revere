
#include "test_r_talk.h"
#include "r_vss/r_backchannel.h"
#include "r_vss/r_opus_transcoder.h"
#include "r_vss/r_system_plugin.h"
#include "r_vss/r_talk_audio.h"
#include "r_vss/r_talk_manager.h"
#include "r_vss/r_talk_stats.h"
#include "r_vss/r_talk_pacer.h"
#include "r_av/r_audio_decoder.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_md5.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_string_utils.h"
#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <cstdio>
#include <chrono>
#include <cmath>
#include <cstring>
#include <functional>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

using namespace std;
using namespace r_vss;
using namespace r_utils;

REGISTER_TEST_FIXTURE(test_r_talk);

namespace
{

const double PI = 3.14159265358979323846;

// The Reolink doorbell's answer to DESCRIBE with the backchannel Require (its video and audio, then the backchannel).
const char* REOLINK_SDP =
    "v=0\r\n"
    "o=- 0 0 IN IP4 127.0.0.1\r\n"
    "s=RTSP Stream (chn1 main)\r\n"
    "c=IN IP4 0.0.0.0\r\n"
    "t=0 0\r\n"
    "m=video 0 RTP/AVP 96\r\n"
    "a=rtpmap:96 H265/90000\r\n"
    "a=control:track1\r\n"
    "m=audio 0 RTP/AVP 97\r\n"
    "a=rtpmap:97 mpeg4-generic/16000/1\r\n"
    "a=control:track2\r\n"
    "m=audio 0 RTP/AVP 0\r\n"
    "a=rtpmap:0 PCMU/8000\r\n"
    "a=sendonly\r\n"
    "a=control:track3\r\n";

// Without the Require: no backchannel track.
const char* REOLINK_SDP_PLAIN =
    "v=0\r\n"
    "s=RTSP Stream (chn1 main)\r\n"
    "t=0 0\r\n"
    "m=video 0 RTP/AVP 96\r\n"
    "a=rtpmap:96 H265/90000\r\n"
    "a=control:track1\r\n"
    "m=audio 0 RTP/AVP 97\r\n"
    "a=rtpmap:97 mpeg4-generic/16000/1\r\n"
    "a=control:track2\r\n";

string md5_hex(const string& s)
{
    r_md5 h;
    h.update((const uint8_t*)s.data(), s.size());
    h.finalize();
    return h.get_as_string();
}

bool wait_for(const function<bool()>& pred, int ms)
{
    auto end = chrono::steady_clock::now() + chrono::milliseconds(ms);
    while(chrono::steady_clock::now() < end)
    {
        if(pred())
            return true;
        this_thread::sleep_for(chrono::milliseconds(10));
    }
    return pred();
}

// 16-bit samples back from G.711 payloads, by FFmpeg's own decoder.
vector<int16_t> ffmpeg_g711_decode(AVCodecID id, const vector<uint8_t>& bytes)
{
    r_av::r_audio_decoder d(id);
    d.set_pcm_params(8000, 1);
    d.attach_buffer(bytes.data(), bytes.size());
    auto st = d.decode();
    vector<int16_t> out;
    if(st == r_av::R_CODEC_STATE_HAS_OUTPUT || st == r_av::R_CODEC_STATE_AGAIN_HAS_OUTPUT)
    {
        auto pcm = d.get(AV_SAMPLE_FMT_S16, 8000, 1);
        out.resize(pcm->size() / 2);
        memcpy(out.data(), pcm->data(), out.size() * 2);
    }
    return out;
}

// A tone's frequency from its zero crossings.
double tone_hz(const vector<int16_t>& s, int rate)
{
    int crossings = 0;
    for(size_t i = 1; i < s.size(); ++i)
        if((s[i - 1] < 0) != (s[i] < 0))
            ++crossings;
    return crossings / 2.0 / ((double)s.size() / rate);
}

vector<uint8_t> s16_tone(int rate, int hz, int ms, int amplitude = 8000)
{
    vector<uint8_t> out;
    int n = rate * ms / 1000;
    for(int i = 0; i < n; ++i)
    {
        int16_t v = (int16_t)(amplitude * sin(2 * PI * hz * i / rate));
        out.push_back((uint8_t)(v & 0xFF));
        out.push_back((uint8_t)((v >> 8) & 0xFF));
    }
    return out;
}

// A camera's RTSP server, enough for a backchannel: Digest login, DESCRIBE (the backchannel only with the Require),
// SETUP, PLAY, OPTIONS, TEARDOWN, and the RTP it's sent. After PLAY it sends one RTCP-like interleaved frame, which the
// client has to read past.
struct fake_camera
{
    string user {"admin"}, password {"secret"}, realm {"cam"}, nonce {"n0nce"};
    bool offer_backchannel {true};
    std::atomic<int> describe_status {200};   // 551: refuses the backchannel; 503: not ready (still starting)

    struct rtp_packet
    {
        int pt {0};
        bool marker {false};
        uint16_t seq {0};
        uint32_t ts {0};
        uint32_t ssrc {0};
        size_t payload {0};
        uint8_t channel {0};
        int64_t at_ms {0};  // when it arrived (steady)
    };

    mutex lock;
    vector<string> requests;        // "METHOD uri" in order
    vector<string> requires_seen;   // the Require header of each request
    vector<rtp_packet> rtp;
    int teardowns {0};
    int bad_logins {0};
    int connections {0};

    int port {0};
    r_socket listener;
    atomic<bool> stopping {false};
    thread accept_thread;
    vector<thread> clients;

    string base() const { return "rtsp://127.0.0.1:" + to_string(port) + "/Preview_01_main"; }

    void start()
    {
        mt19937 gen(random_device{}());
        for(int tries = 0; tries < 50; ++tries)
        {
            int p = 20000 + (int)(gen() % 40000);
            try
            {
                r_socket s;
                s.bind(p, "127.0.0.1");
                s.listen();
                listener = std::move(s);
                port = p;
                break;
            }
            catch(...) {}
        }
        if(port == 0)
            throw runtime_error("fake_camera: no free port");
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
                    ++connections;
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

    ~fake_camera() { stop(); }

    static string header(const vector<string>& lines, const string& name)
    {
        for(size_t i = 1; i < lines.size(); ++i)
        {
            auto colon = lines[i].find(':');
            if(colon != string::npos && r_string_utils::to_lower(lines[i].substr(0, colon)) == r_string_utils::to_lower(name))
                return r_string_utils::strip(lines[i].substr(colon + 1));
        }
        return string();
    }

    bool login_ok(const string& method, const string& auth)
    {
        if(!r_string_utils::starts_with(auth, "Digest "))
            return false;
        auto get = [&](const string& k) {
            auto at = auth.find(k + "=\"");
            if(at == string::npos)
                return string();
            at += k.size() + 2;
            return auth.substr(at, auth.find('"', at) - at);
        };
        auto ha1 = md5_hex(get("username") + ":" + realm + ":" + password);
        auto ha2 = md5_hex(method + ":" + get("uri"));
        return get("username") == user && get("response") == md5_hex(ha1 + ":" + nonce + ":" + ha2);
    }

    void reply(r_socket& c, const string& cseq, const string& status, const vector<string>& headers, const string& body = string())
    {
        string r = "RTSP/1.0 " + status + "\r\nCSeq: " + cseq + "\r\n";
        for(auto& h : headers)
            r += h + "\r\n";
        if(!body.empty())
            r += "Content-Type: application/sdp\r\nContent-Length: " + to_string(body.size()) + "\r\n";
        r += "\r\n" + body;
        r_networking::r_send(c, r.data(), r.size(), 2000);
    }

    void serve(r_socket& c)
    {
        string buf;
        try
        {
            while(!stopping)
            {
                uint64_t wait = 50;
                if(c.wait_till_recv_wont_block(wait))
                {
                    char chunk[8192];
                    int n = c.recv(chunk, sizeof(chunk));
                    if(n <= 0)
                        return;
                    buf.append(chunk, (size_t)n);
                }
                while(true)
                {
                    if(!buf.empty() && buf[0] == '$')
                    {
                        if(buf.size() < 4)
                            break;
                        size_t n = ((uint8_t)buf[2] << 8) | (uint8_t)buf[3];
                        if(buf.size() < 4 + n)
                            break;
                        auto p = (const uint8_t*)buf.data() + 4;
                        rtp_packet r;
                        r.channel = (uint8_t)buf[1];
                        r.marker = (p[1] & 0x80) != 0;
                        r.pt = p[1] & 0x7F;
                        r.seq = (uint16_t)((p[2] << 8) | p[3]);
                        r.ts = ((uint32_t)p[4] << 24) | ((uint32_t)p[5] << 16) | ((uint32_t)p[6] << 8) | p[7];
                        r.ssrc = ((uint32_t)p[8] << 24) | ((uint32_t)p[9] << 16) | ((uint32_t)p[10] << 8) | p[11];
                        r.payload = n - 12;
                        r.at_ms = chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now().time_since_epoch()).count();
                        {
                            lock_guard<mutex> g(lock);
                            rtp.push_back(r);
                        }
                        buf.erase(0, 4 + n);
                        continue;
                    }
                    auto end = buf.find("\r\n\r\n");
                    if(end == string::npos)
                        break;
                    auto lines = r_string_utils::split(buf.substr(0, end), "\r\n");
                    buf.erase(0, end + 4);
                    auto first = r_string_utils::split(lines[0], ' ');
                    auto method = first[0], uri = first.size() > 1 ? first[1] : string();
                    auto cseq = header(lines, "CSeq");
                    {
                        lock_guard<mutex> g(lock);
                        requests.push_back(method + " " + uri);
                        requires_seen.push_back(header(lines, "Require"));
                    }
                    if(!login_ok(method, header(lines, "Authorization")))
                    {
                        {
                            lock_guard<mutex> g(lock);
                            if(!header(lines, "Authorization").empty())
                                ++bad_logins;
                        }
                        reply(c, cseq, "401 Unauthorized", {"WWW-Authenticate: Digest realm=\"" + realm + "\", nonce=\"" + nonce + "\""});
                        continue;
                    }
                    bool require = header(lines, "Require") == "www.onvif.org/ver20/backchannel";
                    if(method == "DESCRIBE")
                    {
                        if(require && describe_status == 551)
                            reply(c, cseq, "551 Option not supported", {"Unsupported: www.onvif.org/ver20/backchannel"});
                        else if(describe_status == 503)
                            reply(c, cseq, "503 Service Unavailable", {});
                        else reply(c, cseq, "200 OK", {"Content-Base: " + base() + "/"}, (require && offer_backchannel) ? REOLINK_SDP : REOLINK_SDP_PLAIN);
                    }
                    else if(method == "SETUP")
                        reply(c, cseq, "200 OK", {"Session: 1234ABCD;timeout=60", "Transport: RTP/AVP/TCP;unicast;interleaved=0-1"});
                    else if(method == "PLAY")
                    {
                        reply(c, cseq, "200 OK", {"Session: 1234ABCD"});
                        // Something on the other channel, as a camera's RTCP would be.
                        string rtcp = string("$\x01\x00\x08", 4) + string(8, '\x80');
                        r_networking::r_send(c, rtcp.data(), rtcp.size(), 2000);
                    }
                    else if(method == "TEARDOWN")
                    {
                        {
                            lock_guard<mutex> g(lock);
                            ++teardowns;
                        }
                        reply(c, cseq, "200 OK", {});
                    }
                    else reply(c, cseq, "200 OK", {});
                }
            }
        }
        catch(...) {}
    }

    size_t rtp_count() { lock_guard<mutex> g(lock); return rtp.size(); }
    int teardown_count() { lock_guard<mutex> g(lock); return teardowns; }
};

// A camera that does what each test tells it: handle runs once per connection, on its own thread.
struct scripted_camera
{
    function<void(scripted_camera&, r_socket&)> handle;
    int port {0};
    r_socket listener;
    atomic<bool> stopping {false};
    atomic<int> connections {0};
    mutex lock;
    vector<string> requests;        // each request's head, in order
    thread accept_thread;
    vector<thread> clients;

    string base() const { return "rtsp://127.0.0.1:" + to_string(port) + "/Preview_01_main"; }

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
            throw runtime_error("scripted_camera: no free port");
        accept_thread = thread([this]() {
            while(!stopping)
            {
                uint64_t wait = 50;
                if(!listener.wait_till_recv_wont_block(wait))
                    continue;
                try
                {
                    auto c = make_shared<r_socket>(listener.accept());
                    ++connections;
                    lock_guard<mutex> g(lock);
                    clients.emplace_back([this, c]() { try { handle(*this, *c); } catch(...) {} });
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

    ~scripted_camera() { stop(); }

    // The next request's head (without its blank line), or "" when the client went away or the camera is stopping.
    string next_request(r_socket& c, string& buf)
    {
        while(!stopping)
        {
            auto end = buf.find("\r\n\r\n");
            if(end != string::npos)
            {
                auto head = buf.substr(0, end);
                buf.erase(0, end + 4);
                lock_guard<mutex> g(lock);
                requests.push_back(head);
                return head;
            }
            uint64_t wait = 50;
            if(!c.wait_till_recv_wont_block(wait))
                continue;
            char chunk[8192];
            int n = c.recv(chunk, sizeof(chunk));
            if(n <= 0)
                return string();
            buf.append(chunk, (size_t)n);
        }
        return string();
    }

    static string cseq_of(const string& head)
    {
        return fake_camera::header(r_string_utils::split(head, "\r\n"), "CSeq");
    }

    // Sends until the client goes away or the camera stops: how a hostile camera floods.
    void flood(r_socket& c, const string& chunk)
    {
        while(!stopping)
            if(r_networking::r_send(c, chunk.data(), chunk.size(), 500) != (int)chunk.size())
                return;
    }

    // Holds the connection without answering, until the client goes away.
    void hold(r_socket& c)
    {
        while(!stopping)
        {
            uint64_t wait = 50;
            if(!c.wait_till_recv_wont_block(wait))
                continue;
            char chunk[8192];
            if(c.recv(chunk, sizeof(chunk)) <= 0)
                return;
        }
    }

    // DESCRIBE (with the backchannel), SETUP and PLAY answered without a login, as an open camera would.
    void answer_through_play(r_socket& c, string& buf)
    {
        for(int i = 0; i < 3; ++i)
        {
            auto head = next_request(c, buf);
            if(head.empty())
                return;
            string r = "RTSP/1.0 200 OK\r\nCSeq: " + cseq_of(head) + "\r\n";
            if(r_string_utils::starts_with(head, "DESCRIBE"))
                r += "Content-Base: " + base() + "/\r\nContent-Length: " + to_string(strlen(REOLINK_SDP)) + "\r\n\r\n" + REOLINK_SDP;
            else if(r_string_utils::starts_with(head, "SETUP"))
                r += "Session: 1;timeout=60\r\nTransport: RTP/AVP/TCP;unicast;interleaved=0-1\r\n\r\n";
            else r += "Session: 1\r\n\r\n";
            r_networking::r_send(c, r.data(), r.size(), 2000);
        }
    }
};

uint64_t elapsed_ms(chrono::steady_clock::time_point since)
{
    return (uint64_t)chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now() - since).count();
}

r_disco::r_camera doorbell(const fake_camera& cam, const string& id = "door")
{
    r_disco::r_camera c;
    c.id = id;
    c.kind.set_value("doorbell");
    c.rtsp_url.set_value(cam.base());
    c.rtsp_username.set_value(cam.user);
    c.rtsp_password.set_value(cam.password);
    return c;
}

}

void test_r_talk::test_g711_matches_ffmpeg()
{
    // The standard values: silence, and the loudest each way.
    RTF_ASSERT(linear_to_ulaw(0) == 0xFF);
    RTF_ASSERT(linear_to_alaw(0) == 0xD5);
    RTF_ASSERT(linear_to_ulaw(32767) == 0x80);
    RTF_ASSERT(linear_to_ulaw(-32768) == 0x00);
    RTF_ASSERT(linear_to_alaw(32767) == 0xAA);
    RTF_ASSERT(linear_to_alaw(-32768) == 0x2A);

    // Every 16th sample value, through our encoder and FFmpeg's decoder, comes back within G.711's step for its size.
    vector<int16_t> in;
    for(int v = -32768; v <= 32767; v += 16)
        in.push_back((int16_t)v);
    vector<uint8_t> u, a;
    for(auto s : in)
    {
        u.push_back(linear_to_ulaw(s));
        a.push_back(linear_to_alaw(s));
    }
    auto ud = ffmpeg_g711_decode(AV_CODEC_ID_PCM_MULAW, u);
    auto ad = ffmpeg_g711_decode(AV_CODEC_ID_PCM_ALAW, a);
    RTF_ASSERT(ud.size() == in.size());
    RTF_ASSERT(ad.size() == in.size());
    for(size_t i = 0; i < in.size(); ++i)
    {
        // A segment's step is 1/16 of its size: the error is at most about 1/32 of the value, plus the smallest step.
        int limit = abs((int)in[i]) / 16 + 40;
        RTF_ASSERT(abs((int)ud[i] - (int)in[i]) <= limit);
        RTF_ASSERT(abs((int)ad[i] - (int)in[i]) <= limit);
    }
}

void test_r_talk::test_pick_backchannel_track()
{
    auto base = string("rtsp://10.0.0.9:554/Preview_01_main/");
    auto t = pick_backchannel_track(REOLINK_SDP, base);
    RTF_ASSERT(!t.is_null());
    RTF_ASSERT(t.value().control == "rtsp://10.0.0.9:554/Preview_01_main/track3");
    RTF_ASSERT(t.value().payload_type == 0);
    RTF_ASSERT(t.value().codec == "PCMU");
    RTF_ASSERT(t.value().rate == 8000);

    // A base without the trailing slash gets one; an absolute control is kept.
    RTF_ASSERT(pick_backchannel_track(REOLINK_SDP, "rtsp://h/s").value().control == "rtsp://h/s/track3");
    string absolute = "m=audio 0 RTP/AVP 0\r\na=sendonly\r\na=control:rtsp://h/back\r\n";
    RTF_ASSERT(pick_backchannel_track(absolute, "rtsp://h/s").value().control == "rtsp://h/back");

    // No sendonly audio: nothing. recvonly or sendrecv audio isn't a backchannel.
    RTF_ASSERT(pick_backchannel_track(REOLINK_SDP_PLAIN, base).is_null());
    RTF_ASSERT(pick_backchannel_track("m=audio 0 RTP/AVP 0\r\na=recvonly\r\na=control:t\r\n", base).is_null());
    RTF_ASSERT(pick_backchannel_track("m=audio 0 RTP/AVP 0\r\na=control:t\r\n", base).is_null());

    // A static payload type without an rtpmap: 8 is PCMA at 8000.
    auto a = pick_backchannel_track("m=audio 0 RTP/AVP 8\r\na=sendonly\r\na=control:back\r\n", base);
    RTF_ASSERT(!a.is_null());
    RTF_ASSERT(a.value().codec == "PCMA" && a.value().payload_type == 8 && a.value().rate == 8000);

    // PCMU is picked over PCMA wherever it is: another track, or later in the same one.
    string both = "m=audio 0 RTP/AVP 8\r\na=sendonly\r\na=control:a\r\nm=audio 0 RTP/AVP 0\r\na=sendonly\r\na=control:u\r\n";
    RTF_ASSERT(pick_backchannel_track(both, base).value().control == base + "u");
    string one = "m=audio 0 RTP/AVP 8 0\r\na=sendonly\r\na=control:x\r\n";
    RTF_ASSERT(pick_backchannel_track(one, base).value().payload_type == 0);

    // A dynamic type named PCMU at 16000 is taken at that rate; a codec we can't send (AAC) isn't.
    auto w = pick_backchannel_track("m=audio 0 RTP/AVP 101\r\na=rtpmap:101 pcmu/16000\r\na=sendonly\r\na=control:w\r\n", base);
    RTF_ASSERT(!w.is_null() && w.value().rate == 16000 && w.value().payload_type == 101);
    RTF_ASSERT(pick_backchannel_track("m=audio 0 RTP/AVP 97\r\na=rtpmap:97 MPEG4-GENERIC/16000/1\r\na=sendonly\r\na=control:x\r\n", base).is_null());

    // sendonly at the session level applies to a section without its own direction.
    RTF_ASSERT(!pick_backchannel_track("v=0\r\na=sendonly\r\nm=audio 0 RTP/AVP 0\r\na=control:s\r\n", base).is_null());
}

void test_r_talk::test_encoder_pcm_to_pcmu()
{
    r_talk_encoder enc("PCMU", 8000);
    RTF_ASSERT(enc.samples_per_payload() == 160);

    // 400 ms of a 1 kHz tone at 48 kHz, pushed in 20 ms packets.
    auto tone = s16_tone(48000, 1000, 400);
    size_t step = 48000 / 50 * 2;
    for(size_t at = 0; at < tone.size(); at += step)
        RTF_ASSERT(enc.push("s16le", 48000, tone.data() + at, min(step, tone.size() - at)));
    auto payloads = enc.take();
    // 20 payloads, less what the resampler still holds.
    RTF_ASSERT(payloads.size() >= 18 && payloads.size() <= 20);
    vector<uint8_t> all;
    for(auto& p : payloads)
    {
        RTF_ASSERT(p.size() == 160);
        all.insert(all.end(), p.begin(), p.end());
    }
    RTF_ASSERT(enc.take().empty());

    auto back = ffmpeg_g711_decode(AV_CODEC_ID_PCM_MULAW, all);
    // Past the resampler's start: still a 1 kHz tone at about its level.
    vector<int16_t> steady(back.begin() + 400, back.end());
    auto hz = tone_hz(steady, 8000);
    RTF_ASSERT(hz > 950 && hz < 1050);
    int peak = 0;
    for(auto s : steady)
        peak = max(peak, abs((int)s));
    RTF_ASSERT(peak > 6500 && peak < 9500);

    // 8 kHz in needs no resampling: 160 samples are one payload.
    r_talk_encoder same("PCMU", 8000);
    auto t8 = s16_tone(8000, 1000, 20);
    RTF_ASSERT(same.push("s16le", 8000, t8.data(), t8.size()));
    RTF_ASSERT(same.take().size() == 1);
}

void test_r_talk::test_encoder_opus_to_pcma()
{
    // Opus as WebRTC would send it: revere's own transcoder makes it from a second of a 1 kHz mu-law tone.
    string caps = "audio/x-mulaw, rate=(int)8000, channels=(int)1";
    r_opus_transcoder tc("PCMU", "encoded_audio_sample_caps=" + r_string_utils::to_base64(caps.data(), caps.size()));
    if(!tc.ok())
    {
        printf("test_encoder_opus_to_pcma: no Opus encoder here (%s); skipped\n", tc.why_not().c_str());
        return;
    }
    vector<vector<uint8_t>> opus;
    for(int at = 0; at < 8000; at += 160)
    {
        vector<uint8_t> f(160);
        for(int k = 0; k < 160; ++k)
            f[k] = linear_to_ulaw((int16_t)(8000 * sin(2 * PI * 1000 * (at + k) / 8000)));
        tc.push(f.data(), f.size(), at / 8);
        this_thread::sleep_for(chrono::milliseconds(20));
        for(auto& p : tc.take())
            opus.push_back(p);
    }
    for(int i = 0; i < 10; ++i)
        for(auto& p : tc.take(100))
            opus.push_back(p);
    RTF_ASSERT(opus.size() >= 40);

    r_talk_encoder enc("PCMA", 8000);
    for(auto& p : opus)
        RTF_ASSERT(enc.push("opus", 48000, p.data(), p.size()));
    auto payloads = enc.take();
    // Each 20 ms Opus packet is a 20 ms payload, give or take the resampler.
    RTF_ASSERT(payloads.size() + 2 >= opus.size() && payloads.size() <= opus.size());
    vector<uint8_t> all;
    for(auto& p : payloads)
        all.insert(all.end(), p.begin(), p.end());
    auto back = ffmpeg_g711_decode(AV_CODEC_ID_PCM_ALAW, all);
    vector<int16_t> steady(back.begin() + back.size() / 4, back.end() - back.size() / 4);
    auto hz = tone_hz(steady, 8000);
    RTF_ASSERT(hz > 950 && hz < 1050);
}

void test_r_talk::test_encoder_refuses()
{
    bool threw = false;
    try { r_talk_encoder("MPEG4-GENERIC", 16000); } catch(...) { threw = true; }
    RTF_ASSERT(threw);
    RTF_ASSERT(r_talk_encoder::can_send("PCMU") && r_talk_encoder::can_send("PCMA") && !r_talk_encoder::can_send("G726"));

    r_talk_encoder enc("PCMU", 8000);
    uint8_t three[3] = {1, 2, 3};
    RTF_ASSERT(!enc.push("aac", 16000, three, 3));
    RTF_ASSERT(!enc.push("s16le", 8000, three, 3));       // an odd number of bytes
    RTF_ASSERT(!enc.push("s16le", 4000, three, 2));       // a rate we don't take
    RTF_ASSERT(!enc.push("s16le", 8000, nullptr, 0));
    RTF_ASSERT(enc.take().empty());
}

void test_r_talk::test_backchannel_session()
{
    fake_camera cam;
    cam.start();
    {
        r_backchannel bc(cam.base(), cam.user, cam.password, 2000);
        auto track = bc.describe();
        RTF_ASSERT(!track.is_null());
        RTF_ASSERT(track.value().control == cam.base() + "/track3");
        bc.start(track.value());
        RTF_ASSERT(bc.started());
        RTF_ASSERT(bc.session_timeout_s() == 60);
        // Each payload goes out as it's sent, not held back to go with the next (Nagle's algorithm is off).
        RTF_ASSERT(bc.sends_at_once());

        vector<uint8_t> payload(160, 0xFF);
        bc.send(payload.data(), payload.size(), 160, true);
        bc.send(payload.data(), payload.size(), 160, false);
        bc.skip(800);
        bc.send(payload.data(), payload.size(), 160, true);
        bc.keep_alive();
        RTF_ASSERT(wait_for([&]() { return cam.rtp_count() == 3; }, 2000));
        bc.stop();
        RTF_ASSERT(!bc.started());
    }
    RTF_ASSERT(wait_for([&]() { return cam.teardown_count() == 1; }, 2000));

    lock_guard<mutex> g(cam.lock);
    // The login took one 401: DESCRIBE again with Digest. Every request asked for the backchannel.
    vector<string> want = {"DESCRIBE " + cam.base(), "DESCRIBE " + cam.base(), "SETUP " + cam.base() + "/track3",
                           "PLAY " + cam.base(), "OPTIONS " + cam.base(), "TEARDOWN " + cam.base()};
    RTF_ASSERT(cam.requests == want);
    for(auto& r : cam.requires_seen)
        RTF_ASSERT(r == "www.onvif.org/ver20/backchannel");
    RTF_ASSERT(cam.bad_logins == 0);
    // Only the backchannel was set up: no video, no camera audio.
    for(auto& r : cam.requests)
        RTF_ASSERT(r.find("track1") == string::npos && r.find("track2") == string::npos);

    // PCMU on channel 0, one SSRC, sequence numbers in order, and the clock: 160 a packet, plus the skipped 800.
    auto& p = cam.rtp;
    RTF_ASSERT(p.size() == 3);
    for(auto& x : p)
    {
        RTF_ASSERT(x.pt == 0 && x.payload == 160 && x.channel == 0 && x.ssrc == p[0].ssrc);
    }
    RTF_ASSERT(p[0].marker && !p[1].marker && p[2].marker);
    RTF_ASSERT((uint16_t)(p[1].seq - p[0].seq) == 1 && (uint16_t)(p[2].seq - p[1].seq) == 1);
    RTF_ASSERT(p[1].ts - p[0].ts == 160 && p[2].ts - p[1].ts == 960);
}

void test_r_talk::test_backchannel_none_or_refused()
{
    fake_camera cam;
    cam.offer_backchannel = false;
    cam.start();
    RTF_ASSERT(probe_backchannel(cam.base(), cam.user, cam.password, 2000).is_null());

    fake_camera refuses;
    refuses.describe_status = 551;
    refuses.start();
    RTF_ASSERT(probe_backchannel(refuses.base(), refuses.user, refuses.password, 2000).is_null());

    // The login in the address is used when none is given, and isn't sent in the request line.
    auto with_login = "rtsp://" + cam.user + ":" + cam.password + "@127.0.0.1:" + to_string(cam.port) + "/Preview_01_main";
    RTF_ASSERT(probe_backchannel(with_login, "", "", 2000).is_null());
    lock_guard<mutex> g(cam.lock);
    for(auto& r : cam.requests)
        RTF_ASSERT(r.find(cam.password) == string::npos);
    RTF_ASSERT(cam.bad_logins == 0);
}

void test_r_talk::test_backchannel_wrong_login()
{
    fake_camera cam;
    cam.start();
    bool threw = false;
    try { probe_backchannel(cam.base(), cam.user, "wrong", 2000); } catch(const std::exception&) { threw = true; }
    RTF_ASSERT(threw);
    lock_guard<mutex> g(cam.lock);
    // One try with the login, not a loop of them.
    RTF_ASSERT(cam.bad_logins == 1);

    // Nothing listening: it throws.
    bool unreachable = false;
    try { probe_backchannel("rtsp://127.0.0.1:1/x", "a", "b", 500); } catch(const std::exception&) { unreachable = true; }
    RTF_ASSERT(unreachable);
}

void test_r_talk::test_backchannel_bounds_what_a_camera_sends()
{
    // Each answers DESCRIBE with something no camera should send. The client gives up at once (well inside its 5 s
    // timeout), having held only so much.
    auto answer_describe_with = [](const string& head_tail, const string& then) {
        return [head_tail, then](scripted_camera& cam, r_socket& c) {
            string buf;
            auto head = cam.next_request(c, buf);
            if(head.empty())
                return;
            string r = "RTSP/1.0 200 OK\r\nCSeq: " + scripted_camera::cseq_of(head) + "\r\n" + head_tail;
            r_networking::r_send(c, r.data(), r.size(), 2000);
            if(!then.empty())
                cam.flood(c, then);
            else cam.hold(c);
        };
    };
    auto describe_throws_soon = [](scripted_camera& cam) {
        auto started = chrono::steady_clock::now();
        bool threw = false;
        try { probe_backchannel(cam.base(), "", "", 5000); } catch(const std::exception&) { threw = true; }
        return threw && elapsed_ms(started) < 2000;
    };

    {
        // A head that never ends.
        scripted_camera cam;
        cam.handle = answer_describe_with("Server: x\r\n", string(16384, 'A'));
        cam.start();
        RTF_ASSERT(describe_throws_soon(cam));
    }
    {
        // A head just over the cap, then its blank line: too long, even though it ends.
        scripted_camera cam;
        cam.handle = answer_describe_with("X-Pad: " + string(r_backchannel::MAX_HEAD, 'a') + "\r\n\r\n", string());
        cam.start();
        RTF_ASSERT(describe_throws_soon(cam));
    }
    {
        // A Content-Length near SIZE_MAX, which wrapped end + 4 + length before.
        scripted_camera cam;
        cam.handle = answer_describe_with("Content-Length: 18446744073709551615\r\n\r\nv=0\r\n", string());
        cam.start();
        RTF_ASSERT(describe_throws_soon(cam));
    }
    {
        // A body over the cap, and one that isn't a number.
        scripted_camera cam;
        cam.handle = answer_describe_with("Content-Length: " + to_string(r_backchannel::MAX_BODY + 1) + "\r\n\r\n", string(8192, 'v'));
        cam.start();
        RTF_ASSERT(describe_throws_soon(cam));
        scripted_camera nan;
        nan.handle = answer_describe_with("Content-Length: -5\r\n\r\n", string());
        nan.start();
        RTF_ASSERT(describe_throws_soon(nan));
        // Read as a number's start, "0x10" would be an empty body: it's refused instead.
        scripted_camera hex;
        hex.handle = answer_describe_with("Content-Length: 0x10\r\n\r\n0123456789abcdef", string());
        hex.start();
        RTF_ASSERT(describe_throws_soon(hex));
    }
    {
        // At the caps exactly is still an answer: a head of MAX_HEAD with a body of MAX_BODY (with no backchannel in it).
        string tail = "Content-Length: " + to_string(r_backchannel::MAX_BODY) + "\r\n";
        string start = "RTSP/1.0 200 OK\r\nCSeq: 1\r\n";
        size_t pad = r_backchannel::MAX_HEAD - start.size() - tail.size() - strlen("X-Pad: ");
        scripted_camera cam;
        cam.handle = [&](scripted_camera& self, r_socket& c) {
            string buf;
            auto head = self.next_request(c, buf);
            if(head.empty())
                return;
            string r = "RTSP/1.0 200 OK\r\nCSeq: " + scripted_camera::cseq_of(head) + "\r\n" + tail + "X-Pad: " + string(pad, 'a') +
                       "\r\n\r\n" + string(r_backchannel::MAX_BODY, 'v');
            r_networking::r_send(c, r.data(), r.size(), 2000);
            self.hold(c);
        };
        cam.start();
        bool threw = false;
        r_nullable<r_backchannel_track> track;
        try { track = probe_backchannel(cam.base(), "", "", 2000); } catch(const std::exception&) { threw = true; }
        RTF_ASSERT(!threw && track.is_null());
    }
    {
        // After PLAY, a camera that sends without end. Interleaved frames: each send() still goes out promptly.
        scripted_camera cam;
        string frame = string("$\x01\xff\xff", 4) + string(65535, '\x80');
        cam.handle = [&](scripted_camera& self, r_socket& c) {
            string buf;
            self.answer_through_play(c, buf);
            self.flood(c, frame);
        };
        cam.start();
        r_backchannel bc(cam.base(), "", "", 5000);
        auto track = bc.describe();
        RTF_ASSERT(!track.is_null());
        bc.start(track.value());
        vector<uint8_t> payload(160, 0xFF);
        auto started = chrono::steady_clock::now();
        for(int i = 0; i < 20; ++i)
            bc.send(payload.data(), payload.size(), 160, i == 0);
        RTF_ASSERT(elapsed_ms(started) < 2000);
        bc.interrupt();
    }
    {
        // Bytes that never make a head or a frame: send() throws instead of holding them.
        scripted_camera cam;
        cam.handle = [&](scripted_camera& self, r_socket& c) {
            string buf;
            self.answer_through_play(c, buf);
            self.flood(c, string(16384, 'A'));
        };
        cam.start();
        r_backchannel bc(cam.base(), "", "", 5000);
        bc.start(bc.describe().value());
        vector<uint8_t> payload(160, 0xFF);
        bool threw = false;
        auto started = chrono::steady_clock::now();
        try
        {
            for(int i = 0; i < 500; ++i)
            {
                bc.send(payload.data(), payload.size(), 160, i == 0);
                this_thread::sleep_for(chrono::milliseconds(5));
            }
        }
        catch(const std::exception&) { threw = true; }
        RTF_ASSERT(threw && elapsed_ms(started) < 2000);
    }
}

void test_r_talk::test_backchannel_basic_only_when_asked()
{
    // A 401 with no challenge we know: no login is sent at all (Basic would send it in the clear).
    auto challenge_with = [](const string& challenge) {
        return [challenge](scripted_camera& cam, r_socket& c) {
            string buf;
            while(true)
            {
                auto head = cam.next_request(c, buf);
                if(head.empty())
                    return;
                string r;
                if(head.find("Authorization: Basic " + r_string_utils::to_base64("admin:secret", 12)) != string::npos)
                    r = "RTSP/1.0 551 Option not supported\r\nCSeq: " + scripted_camera::cseq_of(head) + "\r\n\r\n";
                else r = "RTSP/1.0 401 Unauthorized\r\nCSeq: " + scripted_camera::cseq_of(head) + "\r\n" + challenge + "\r\n";
                r_networking::r_send(c, r.data(), r.size(), 2000);
            }
        };
    };
    {
        scripted_camera cam;
        cam.handle = challenge_with("");
        cam.start();
        bool threw = false;
        try { probe_backchannel(cam.base(), "admin", "secret", 2000); } catch(const std::exception&) { threw = true; }
        RTF_ASSERT(threw);
        lock_guard<mutex> g(cam.lock);
        RTF_ASSERT(cam.requests.size() == 1);
        RTF_ASSERT(cam.requests[0].find("Authorization") == string::npos);
    }
    {
        scripted_camera cam;
        cam.handle = challenge_with("WWW-Authenticate: Bearer realm=\"x\"\r\n");
        cam.start();
        bool threw = false;
        try { probe_backchannel(cam.base(), "admin", "secret", 2000); } catch(const std::exception&) { threw = true; }
        RTF_ASSERT(threw);
        lock_guard<mutex> g(cam.lock);
        RTF_ASSERT(cam.requests.size() == 1);
    }
    {
        // A camera that asks for Basic gets it (and here answers 551: no backchannel, not an error).
        scripted_camera cam;
        cam.handle = challenge_with("WWW-Authenticate: Basic realm=\"cam\"\r\n");
        cam.start();
        RTF_ASSERT(probe_backchannel(cam.base(), "admin", "secret", 2000).is_null());
        lock_guard<mutex> g(cam.lock);
        RTF_ASSERT(cam.requests.size() == 2);
    }
}

void test_r_talk::test_capability_probe()
{
    fake_camera cam, plain, refusing;
    plain.offer_backchannel = false;
    refusing.describe_status = 551;     // "Option not supported": the backchannel Require refused
    cam.start();
    plain.start();
    refusing.start();

    vector<r_disco::r_camera> cameras;
    cameras.push_back(doorbell(cam, "door"));
    cameras.push_back(doorbell(plain, "plain"));
    // Cameras that aren't doorbells are asked too: one with a speaker (a backchannel), one without, one that refuses
    // the DESCRIBE, and one that doesn't answer.
    auto as_camera = [](r_disco::r_camera c) { c.kind.set_value("camera"); return c; };
    cameras.push_back(as_camera(doorbell(cam, "garage")));
    auto away = doorbell(cam, "away");
    away.rtsp_url.set_value("rtsp://127.0.0.1:1/x");
    cameras.push_back(away);
    cameras.push_back(as_camera(doorbell(plain, "porch")));
    cameras.push_back(as_camera(doorbell(refusing, "cats")));
    auto street = as_camera(doorbell(cam, "street"));
    street.rtsp_url.set_value("rtsp://127.0.0.1:1/x");
    cameras.push_back(street);
    mutex m;

    r_talk_manager::options o;
    o.io_timeout_ms = 1000;
    r_talk_manager tm(
        [&](const string& id) {
            lock_guard<mutex> g(m);
            for(auto& c : cameras)
                if(c.id == id)
                    return r_nullable<r_disco::r_camera>(c);
            return r_nullable<r_disco::r_camera>();
        },
        [&]() { lock_guard<mutex> g(m); return cameras; }, o);

    RTF_ASSERT(tm.talk_capable("door") == -1);
    tm.probe_now();
    RTF_ASSERT(tm.talk_capable("door") == 1);
    RTF_ASSERT(tm.talk_capable("plain") == 0);
    RTF_ASSERT(tm.talk_capable("garage") == 1);     // a camera with a speaker
    RTF_ASSERT(tm.talk_capable("porch") == 0);      // a camera without one
    RTF_ASSERT(tm.talk_capable("cats") == 0);       // a camera that refused: can't
    RTF_ASSERT(tm.talk_capable("street") == 0);     // a camera that didn't answer: can't
    RTF_ASSERT(tm.talk_capable("away") == -1);      // a doorbell that didn't answer: not known
    RTF_ASSERT(tm.talk_capable("unknown") == -1);

    // A camera that said it can talks.
    {
        int error = 0;
        auto t = tm.open("garage", error);
        RTF_ASSERT(t != 0 && error == 0);
        tm.close(t);
        RTF_ASSERT(tm.open("porch", error) == 0 && error == R_TALK_UNSUPPORTED);
        RTF_ASSERT(tm.open("street", error) == 0 && error == R_TALK_UNSUPPORTED);
    }

    // Asked once: a second pass sends nothing while nothing changed.
    size_t asked = 0, refused = 0;
    {
        lock_guard<mutex> g(cam.lock);
        asked = cam.requests.size();
    }
    {
        lock_guard<mutex> g(refusing.lock);
        refused = refusing.requests.size();
        RTF_ASSERT(refused > 0);
    }
    tm.probe_now();
    {
        lock_guard<mutex> g(cam.lock);
        RTF_ASSERT(cam.requests.size() == asked);
    }
    {
        // A camera that refused isn't asked again.
        lock_guard<mutex> g(refusing.lock);
        RTF_ASSERT(refusing.requests.size() == refused);
    }
    RTF_ASSERT(tm.talk_capable("street") == 0);

    // A changed kind or login is asked again; a camera that's gone is forgotten.
    {
        lock_guard<mutex> g(m);
        cameras[1].rtsp_url.set_value(cam.base());     // "plain" now points at a camera with a backchannel
        cameras[2].kind.set_value("doorbell");          // the garage is now a doorbell
        cameras.erase(cameras.begin());                 // "door" removed
    }
    tm.probe_now();
    RTF_ASSERT(tm.talk_capable("plain") == 1);
    RTF_ASSERT(tm.talk_capable("garage") == 1);
    RTF_ASSERT(tm.talk_capable("door") == -1);

}

void test_r_talk::test_talk_opens_on_audio_and_closes_idle()
{
    fake_camera cam;
    cam.start();
    auto c = doorbell(cam);
    r_talk_manager::options o;
    o.idle_close_ms = 400;
    o.io_timeout_ms = 2000;
    r_talk_manager tm([&](const string&) { return r_nullable<r_disco::r_camera>(c); },
                      [&]() { return vector<r_disco::r_camera>{c}; }, o);
    tm.probe_now();

    int error = -1;
    auto t = tm.open("door", error);
    RTF_ASSERT(t != 0 && error == 0);

    // Open: the backchannel opens at once, so the first words go out without waiting for it; with nothing sent it
    // closes after idle_close_ms (the doorbell doesn't stay in talk mode).
    RTF_ASSERT(wait_for([&]() { return tm.backchannel_open(t); }, 2000));
    RTF_ASSERT(tm.backchannel_sessions(t) == 1);
    RTF_ASSERT(wait_for([&]() { return cam.teardown_count() == 1; }, 2000));
    RTF_ASSERT(wait_for([&]() { return !tm.backchannel_open(t); }, 1000));
    size_t probe_requests = 0;
    {
        lock_guard<mutex> g(cam.lock);
        probe_requests = cam.requests.size();
    }

    // 200 ms of audio: it opens and sends about 10 payloads.
    auto tone = s16_tone(8000, 500, 200);
    for(size_t at = 0; at < tone.size(); at += 320)
    {
        RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data() + at, 320) == 0);
        this_thread::sleep_for(chrono::milliseconds(20));
    }
    RTF_ASSERT(wait_for([&]() { return cam.rtp_count() == 10; }, 2000));
    RTF_ASSERT(tm.backchannel_open(t));
    RTF_ASSERT(tm.backchannel_sessions(t) == 2);

    // Quiet for idle_close_ms: torn down, the talk still open.
    RTF_ASSERT(wait_for([&]() { return cam.teardown_count() == 2; }, 2000));
    RTF_ASSERT(wait_for([&]() { return !tm.backchannel_open(t); }, 1000));

    // More audio opens another session.
    for(size_t at = 0; at < tone.size(); at += 320)
        RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data() + at, 320) == 0);
    RTF_ASSERT(wait_for([&]() { return cam.rtp_count() == 20; }, 2000));
    RTF_ASSERT(tm.backchannel_sessions(t) == 3);

    // Closing tears it down at once, and the talk is gone.
    tm.close(t);
    RTF_ASSERT(wait_for([&]() { return cam.teardown_count() == 3; }, 1000));
    RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data(), 320) == R_TALK_ENDED_CLOSED);
    tm.close(t);    // again: fine

    lock_guard<mutex> g(cam.lock);
    // Each session started with a fresh SETUP of the backchannel only.
    int setups = 0;
    for(size_t i = probe_requests; i < cam.requests.size(); ++i)
        if(r_string_utils::starts_with(cam.requests[i], "SETUP "))
        {
            ++setups;
            RTF_ASSERT(cam.requests[i] == "SETUP " + cam.base() + "/track3");
        }
    RTF_ASSERT(setups == 2);
    // The second session's first packet starts a talk spurt.
    RTF_ASSERT(cam.rtp[0].marker && cam.rtp[10].marker);
}

void test_r_talk::test_one_talker_per_camera()
{
    fake_camera cam, plain;
    plain.offer_backchannel = false;
    cam.start();
    plain.start();
    vector<r_disco::r_camera> cameras = {doorbell(cam, "door"), doorbell(plain, "plain")};
    // A camera (not a doorbell) without a speaker.
    auto garage = doorbell(plain, "garage");
    garage.kind.set_value("camera");
    cameras.push_back(garage);
    r_talk_manager tm(
        [&](const string& id) {
            for(auto& c : cameras)
                if(c.id == id)
                    return r_nullable<r_disco::r_camera>(c);
            return r_nullable<r_disco::r_camera>();
        },
        [&]() { return cameras; });

    // Before it has said it can, a camera that isn't a doorbell is refused.
    int error = 0;
    RTF_ASSERT(tm.open("garage", error) == 0 && error == R_TALK_UNSUPPORTED);
    RTF_ASSERT(tm.talk_capable("garage") == -1);
    tm.probe_now();

    auto first = tm.open("door", error);
    RTF_ASSERT(first != 0);
    RTF_ASSERT(tm.open("door", error) == 0 && error == R_TALK_BUSY);
    RTF_ASSERT(tm.open("plain", error) == 0 && error == R_TALK_UNSUPPORTED);
    RTF_ASSERT(tm.open("garage", error) == 0 && error == R_TALK_UNSUPPORTED);
    RTF_ASSERT(tm.open("nowhere", error) == 0 && error == R_TALK_UNAVAILABLE);

    // Once closed, the next person can talk.
    tm.close(first);
    auto second = tm.open("door", error);
    RTF_ASSERT(second != 0 && second != first && error == 0);
    tm.stop();
    RTF_ASSERT(tm.push(second, "s16le", 8000, nullptr, 0) == R_TALK_ENDED_CLOSED);
}

void test_r_talk::test_talk_cap()
{
    fake_camera cam;
    cam.start();
    auto c = doorbell(cam);
    r_talk_manager::options o;
    o.max_talk_ms = 500;
    r_talk_manager tm([&](const string&) { return r_nullable<r_disco::r_camera>(c); },
                      [&]() { return vector<r_disco::r_camera>{c}; }, o);
    int error = 0;
    auto t = tm.open("door", error);
    RTF_ASSERT(t != 0);
    auto tone = s16_tone(8000, 500, 20);
    RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data(), tone.size()) == 0);
    RTF_ASSERT(wait_for([&]() { return tm.push(t, "s16le", 8000, tone.data(), tone.size()) == R_TALK_ENDED_CAP; }, 2000));
    RTF_ASSERT(wait_for([&]() { return cam.teardown_count() == 1; }, 1000));

    // An ended talk still holds the camera until it's closed, but a new open replaces it, and the old one is closed
    // then: its id is unknown from there on.
    auto again = tm.open("door", error);
    RTF_ASSERT(again != 0 && error == 0);
    RTF_ASSERT(tm.push(t, "s16le", 8000, nullptr, 0) == R_TALK_ENDED_CLOSED);
    tm.close(t);
    tm.close(again);
}

void test_r_talk::test_talk_camera_unreachable()
{
    r_disco::r_camera c;
    c.id = "door";
    c.kind.set_value("doorbell");
    c.rtsp_url.set_value("rtsp://127.0.0.1:1/x");
    r_talk_manager::options o;
    o.io_timeout_ms = 500;
    r_talk_manager tm([&](const string&) { return r_nullable<r_disco::r_camera>(c); },
                      [&]() { return vector<r_disco::r_camera>{c}; }, o);
    int error = 0;
    auto t = tm.open("door", error);
    RTF_ASSERT(t != 0);
    auto tone = s16_tone(8000, 500, 20);
    // The talk connects on its own thread, and a refused connection can end it before the first push.
    auto first = tm.push(t, "s16le", 8000, tone.data(), tone.size());
    RTF_ASSERT(first == 0 || first == R_TALK_ENDED_CAMERA_UNREACHABLE);
    RTF_ASSERT(wait_for([&]() { return tm.push(t, "s16le", 8000, tone.data(), tone.size()) == R_TALK_ENDED_CAMERA_UNREACHABLE; }, 3000));
    tm.close(t);
}

void test_r_talk::test_talk_ends_when_the_camera_changes()
{
    fake_camera cam, other;
    cam.start();
    other.start();
    mutex m;
    auto now = doorbell(cam);
    bool present = true;
    r_talk_manager::options o;
    o.idle_close_ms = 300;
    o.io_timeout_ms = 2000;
    r_talk_manager tm([&](const string&) { lock_guard<mutex> g(m); return present ? r_nullable<r_disco::r_camera>(now) : r_nullable<r_disco::r_camera>(); },
                      [&]() { lock_guard<mutex> g(m); return present ? vector<r_disco::r_camera>{now} : vector<r_disco::r_camera>(); }, o);
    auto tone = s16_tone(8000, 500, 20);

    // Moved (another address) between two bursts: the second doesn't go to either address.
    int error = 0;
    auto t = tm.open("door", error);
    RTF_ASSERT(t != 0);
    RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data(), tone.size()) == 0);
    RTF_ASSERT(wait_for([&]() { return cam.rtp_count() == 1; }, 2000));
    RTF_ASSERT(wait_for([&]() { return !tm.backchannel_open(t) && cam.teardown_count() == 1; }, 2000));
    {
        lock_guard<mutex> g(m);
        now.rtsp_url.set_value(other.base());
    }
    size_t before = 0;
    {
        lock_guard<mutex> g(cam.lock);
        before = cam.requests.size();
    }
    RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data(), tone.size()) == 0);
    RTF_ASSERT(wait_for([&]() { return tm.push(t, "s16le", 8000, nullptr, 0) == R_TALK_ENDED_CAMERA_UNREACHABLE; }, 2000));
    RTF_ASSERT(tm.backchannel_sessions(t) == 1);
    {
        lock_guard<mutex> g(cam.lock);
        RTF_ASSERT(cam.requests.size() == before);
    }
    RTF_ASSERT(other.rtp_count() == 0);
    {
        lock_guard<mutex> g(other.lock);
        RTF_ASSERT(other.requests.empty());
    }
    tm.close(t);

    // A new login is a change too; removed is the camera gone.
    t = tm.open("door", error);
    RTF_ASSERT(t != 0);
    // The backchannel opens at the talk's start, to the camera as it was; changed while it's closed, the next audio's
    // reopen finds it.
    RTF_ASSERT(wait_for([&]() { return tm.backchannel_sessions(t) == 1; }, 2000));
    RTF_ASSERT(wait_for([&]() { return !tm.backchannel_open(t); }, 2000));
    {
        lock_guard<mutex> g(m);
        now.rtsp_password.set_value("changed");
    }
    RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data(), tone.size()) == 0);
    RTF_ASSERT(wait_for([&]() { return tm.push(t, "s16le", 8000, nullptr, 0) == R_TALK_ENDED_CAMERA_UNREACHABLE; }, 2000));
    tm.close(t);
    {
        lock_guard<mutex> g(m);
        now.rtsp_password.set_value(cam.password);
        now.rtsp_url.set_value(cam.base());
    }
    t = tm.open("door", error);
    RTF_ASSERT(t != 0);
    RTF_ASSERT(wait_for([&]() { return tm.backchannel_sessions(t) == 1; }, 2000));
    RTF_ASSERT(wait_for([&]() { return !tm.backchannel_open(t); }, 2000));
    {
        lock_guard<mutex> g(m);
        present = false;
    }
    RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data(), tone.size()) == 0);
    RTF_ASSERT(wait_for([&]() { return tm.push(t, "s16le", 8000, nullptr, 0) == R_TALK_ENDED_CAMERA_UNREACHABLE; }, 2000));
    tm.close(t);
    RTF_ASSERT(other.rtp_count() == 0);
}

// One that is open ends as well, soon after the camera may no longer be contacted, and nothing more is sent: no audio, no
// TEARDOWN.
void test_r_talk::test_an_open_talk_ends_when_the_camera_may_not_be_contacted()
{
    for(const bool moved : {false, true})
    {
        fake_camera cam;
        cam.start();
        mutex m;
        auto now = doorbell(cam);
        bool contact = true;
        r_talk_manager::options o;
        o.camera_check_ms = 100;
        o.io_timeout_ms = 2000;
        r_talk_manager tm([&](const string&) { lock_guard<mutex> g(m); return contact ? r_nullable<r_disco::r_camera>(now) : r_nullable<r_disco::r_camera>(); },
                          [&]() { lock_guard<mutex> g(m); return vector<r_disco::r_camera>{now}; }, o);
        auto tone = s16_tone(8000, 500, 20);
        int error = 0;
        auto t = tm.open("door", error);
        RTF_ASSERT(t != 0);
        RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data(), tone.size()) == 0);
        RTF_ASSERT(wait_for([&]() { return cam.rtp_count() == 1; }, 2000));
        // Checked a few times by now, and still open.
        this_thread::sleep_for(chrono::milliseconds(400));
        RTF_ASSERT(tm.backchannel_open(t));
        size_t before = 0;
        {
            lock_guard<mutex> g(cam.lock);
            before = cam.requests.size();
        }
        {
            lock_guard<mutex> g(m);
            if(moved)
                now.rtsp_url.set_value("rtsp://127.0.0.1:1/x");
            else contact = false;
        }
        RTF_ASSERT(wait_for([&]() { return tm.push(t, "s16le", 8000, nullptr, 0) == R_TALK_ENDED_CAMERA_UNREACHABLE; }, 2000));
        RTF_ASSERT(wait_for([&]() { return !tm.backchannel_open(t); }, 2000));
        tm.close(t);
        RTF_ASSERT(cam.teardown_count() == 0 && cam.rtp_count() == 1);
        lock_guard<mutex> g(cam.lock);
        RTF_ASSERT(cam.requests.size() == before);
    }
}

void test_r_talk::test_close_and_stop_dont_wait_on_the_camera()
{
    // A doorbell that takes the connection and never answers: the 5 s timeout would be waited out without interrupts.
    scripted_camera silent;
    silent.handle = [](scripted_camera& cam, r_socket& c) { cam.hold(c); };
    silent.start();
    r_disco::r_camera c;
    c.id = "door";
    c.kind.set_value("doorbell");
    c.rtsp_url.set_value(silent.base());
    r_talk_manager::options o;
    o.io_timeout_ms = 5000;
    o.probe_every_ms = 60000;
    {
        r_talk_manager tm([&](const string&) { return r_nullable<r_disco::r_camera>(c); },
                          [&]() { return vector<r_disco::r_camera>{c}; }, o);
        int error = 0;
        auto t = tm.open("door", error);
        RTF_ASSERT(t != 0);
        auto tone = s16_tone(8000, 500, 20);
        RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data(), tone.size()) == 0);
        RTF_ASSERT(wait_for([&]() { return silent.connections == 1; }, 2000));
        this_thread::sleep_for(chrono::milliseconds(100));
        auto started = chrono::steady_clock::now();
        tm.close(t);
        RTF_ASSERT(elapsed_ms(started) < 1000);
    }
    {
        // The background probe's DESCRIBE, and a talk's, both waiting: stop() ends them at once.
        r_talk_manager tm([&](const string&) { return r_nullable<r_disco::r_camera>(c); },
                          [&]() { return vector<r_disco::r_camera>{c}; }, o);
        tm.start();
        RTF_ASSERT(wait_for([&]() { return silent.connections == 2; }, 2000));
        int error = 0;
        auto t = tm.open("door", error);
        RTF_ASSERT(t != 0);
        auto tone = s16_tone(8000, 500, 20);
        RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data(), tone.size()) == 0);
        RTF_ASSERT(wait_for([&]() { return silent.connections == 3; }, 2000));
        this_thread::sleep_for(chrono::milliseconds(100));
        auto started = chrono::steady_clock::now();
        tm.stop();
        RTF_ASSERT(elapsed_ms(started) < 1000);
        // Interrupted isn't an answer: still not known.
        RTF_ASSERT(tm.talk_capable("door") == -1);
    }
}

void test_r_talk::test_talk_stats()
{
    r_talk_stats s;
    // Nothing yet.
    RTF_ASSERT_EQUAL(s.line(), string("in 0, sent 0, dropped 0, undecodable 0, queue max 0, wait max 0 ms, send max 0 ms, send total 0 ms, trimmed 0, made 0, left in queue 0, left to send 0"));

    s.queued(1); s.queued(2); s.queued(3);
    s.dropped();
    s.taken(12); s.taken(40); s.taken(7);
    s.undecodable();
    s.sent(2); s.sent(9); s.sent(1);
    RTF_ASSERT_EQUAL(s.line(), string("in 3, sent 3, dropped 1, undecodable 1, queue max 3, wait max 40 ms, send max 9 ms, send total 12 ms, trimmed 0, made 0, left in queue 0, left to send 0"));

    // The window starts again after each line; the total goes on.
    s.queued(1);
    s.taken(5);
    s.sent(4);
    RTF_ASSERT_EQUAL(s.line(), string("in 1, sent 1, dropped 0, undecodable 0, queue max 1, wait max 5 ms, send max 4 ms, send total 4 ms, trimmed 0, made 0, left in queue 0, left to send 0"));
    RTF_ASSERT_EQUAL(s.line(true), string("in 4, sent 4, dropped 1, undecodable 1, queue max 3, wait max 40 ms, send max 9 ms, send total 16 ms, trimmed 0, made 0, left in queue 0, left to send 0"));
    // Reading the total leaves both as they were.
    RTF_ASSERT_EQUAL(s.total.in, (uint64_t)4);
    RTF_ASSERT_EQUAL(s.line(), string("in 0, sent 0, dropped 0, undecodable 0, queue max 0, wait max 0 ms, send max 0 ms, send total 0 ms, trimmed 0, made 0, left in queue 0, left to send 0"));
}

void test_r_talk::test_talk_logs_its_stats()
{
    // What the talk logs as it ends: what came in and was sent, as the camera got it.
    mutex m;
    vector<string> lines;
    r_utils::r_logger::set_log_callback([&](r_utils::r_logger::LOG_LEVEL, const string& line) {
        lock_guard<mutex> g(m);
        lines.push_back(line);
    });
    {
        fake_camera cam;
        cam.start();
        auto c = doorbell(cam);
        r_talk_manager tm([&](const string&) { return r_nullable<r_disco::r_camera>(c); },
                          [&]() { return vector<r_disco::r_camera>{c}; });
        int error = 0;
        auto t = tm.open("door", error);
        RTF_ASSERT(t != 0);
        // 200 ms of audio in 20 ms packets: 10 in, 10 payloads sent.
        auto tone = s16_tone(8000, 500, 200);
        for(size_t at = 0; at < tone.size(); at += 320)
        {
            RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data() + at, 320) == 0);
            this_thread::sleep_for(chrono::milliseconds(20));
        }
        RTF_ASSERT(wait_for([&]() { return cam.rtp_count() == 10; }, 2000));
        tm.close(t);
    }
    r_utils::r_logger::clear_log_callback();

    lock_guard<mutex> g(m);
    auto all = find_if(lines.begin(), lines.end(), [](const string& l) { return l.find("talk[door]: talk ") != string::npos && l.find(" in all: ") != string::npos; });
    RTF_ASSERT(all != lines.end());
    RTF_ASSERT(all->find("in all: in 10, sent 10, dropped 0, undecodable 0, ") != string::npos);
}

void test_r_talk::test_talk_stats_count_what_it_dropped()
{
    // A burst that comes while the backchannel is still opening, into a queue of 3: what didn't fit is dropped, and the
    // talk's stats say how much.
    mutex m;
    vector<string> lines;
    r_utils::r_logger::set_log_callback([&](r_utils::r_logger::LOG_LEVEL, const string& line) {
        lock_guard<mutex> g(m);
        lines.push_back(line);
    });
    {
        fake_camera cam;
        cam.start();
        auto c = doorbell(cam);
        r_talk_manager::options o;
        o.max_queued_packets = 3;
        r_talk_manager tm([&](const string&) { return r_nullable<r_disco::r_camera>(c); },
                          [&]() { return vector<r_disco::r_camera>{c}; }, o);
        int error = 0;
        auto t = tm.open("door", error);
        RTF_ASSERT(t != 0);
        auto tone = s16_tone(8000, 500, 200);
        for(size_t at = 0; at < tone.size(); at += 320)
            RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data() + at, 320) == 0);
        RTF_ASSERT(wait_for([&]() { return tm.backchannel_open(t) && cam.rtp_count() >= 1; }, 2000));
        this_thread::sleep_for(chrono::milliseconds(200));
        tm.close(t);
    }
    r_utils::r_logger::clear_log_callback();

    lock_guard<mutex> g(m);
    auto all = find_if(lines.begin(), lines.end(), [](const string& l) { return l.find("talk[door]: talk ") != string::npos && l.find(" in all: ") != string::npos; });
    RTF_ASSERT(all != lines.end());
    // The number after each name in the line ("in 10, sent 9, dropped 1, ...").
    auto count = [&](const string& name) {
        auto at = all->find(name + " ", all->find(" in all: ") + 9);
        RTF_ASSERT(at != string::npos);
        return stoull(all->substr(at + name.size() + 1));
    };
    const auto in = count("in"), sent = count("sent"), dropped = count("dropped");
    RTF_ASSERT_EQUAL(in, 10ULL);
    RTF_ASSERT(dropped >= 1);
    RTF_ASSERT_EQUAL(sent + dropped, 10ULL);
    // The counts add up: every payload made was sent, trimmed or left to send.
    RTF_ASSERT_EQUAL(count("made"), sent + count("trimmed") + count("left to send"));
}

namespace
{
vector<uint8_t> pl(uint8_t n) { return vector<uint8_t>(160, n); }
}

void test_r_talk::test_pacer_paces()
{
    r_talk_pacer p(20);   // 60 ms target, 300 ms most
    // Nothing waiting: nothing due, and nothing to wake for.
    RTF_ASSERT(p.next(0).is_null());
    RTF_ASSERT_EQUAL(p.ms_until_due(0), (int64_t)-1);

    // A burst of 5 at once (as the network hands them over): the first goes when 3 are in hand, then one every 20 ms.
    for(uint8_t i = 1; i <= 5; ++i)
        RTF_ASSERT_EQUAL(p.push(pl(i), 1000), (size_t)0);
    auto a = p.next(1000);
    RTF_ASSERT(!a.is_null() && a.value().payload[0] == 1 && a.value().spurt_start);
    RTF_ASSERT(p.next(1000).is_null());          // the second is not sent with the first
    RTF_ASSERT_EQUAL(p.ms_until_due(1005), (int64_t)15);
    RTF_ASSERT(p.next(1019).is_null());
    auto b = p.next(1020);
    RTF_ASSERT(!b.is_null() && b.value().payload[0] == 2 && !b.value().spurt_start);
    RTF_ASSERT(p.next(1039).is_null());
    RTF_ASSERT(!p.next(1040).is_null());
    RTF_ASSERT(!p.next(1060).is_null());
    RTF_ASSERT(!p.next(1080).is_null());
    RTF_ASSERT_EQUAL(p.waiting(), (size_t)0);

    // A caller that's late by more than a payload: one goes now, and the clock starts again from now (no burst).
    r_talk_pacer q(20);
    for(uint8_t i = 1; i <= 6; ++i)
        q.push(pl(i), 0);
    RTF_ASSERT(!q.next(0).is_null());
    RTF_ASSERT(!q.next(100).is_null());
    RTF_ASSERT(q.next(100).is_null());
    RTF_ASSERT(q.next(119).is_null());
    RTF_ASSERT(!q.next(120).is_null());
}

void test_r_talk::test_pacer_keeps_up_with_a_coarse_clock()
{
    // A 10 ms packet time, woken only every 16 ms (Windows' timer): it keeps to its schedule, sending two at a wake when
    // two are due, and drops nothing.
    r_talk_pacer p(10, 30, 300);
    size_t dropped = 0, sent = 0, pushed = 0;
    int64_t last_sent_at = 0;
    for(int64_t now = 0; now <= 2000; now += 16)
    {
        // Audio arrives at the pace it plays: one every 10 ms.
        for(; (int64_t)pushed * 10 <= now; ++pushed)
            dropped += p.push(pl((uint8_t)pushed), now);
        for(auto o = p.next(now); !o.is_null(); o = p.next(now))
        {
            ++sent;
            last_sent_at = now;
        }
    }
    RTF_ASSERT_EQUAL(dropped, (size_t)0);
    RTF_ASSERT(p.waiting() <= 5);
    RTF_ASSERT(sent >= 190);
    RTF_ASSERT(last_sent_at >= 1980);
}

void test_r_talk::test_talk_closes_soon_when_nobody_speaks()
{
    // Opened and nobody speaks: the backchannel goes after first_idle_close_ms, not idle_close_ms. Once audio has come,
    // idle_close_ms is the wait.
    fake_camera cam;
    cam.start();
    auto c = doorbell(cam);
    r_talk_manager::options o;
    o.first_idle_close_ms = 300;
    o.idle_close_ms = 3000;
    r_talk_manager tm([&](const string&) { return r_nullable<r_disco::r_camera>(c); },
                      [&]() { return vector<r_disco::r_camera>{c}; }, o);
    int error = 0;
    auto t = tm.open("door", error);
    RTF_ASSERT(t != 0);
    RTF_ASSERT(wait_for([&]() { return tm.backchannel_open(t); }, 2000));
    const auto opened = chrono::steady_clock::now();
    RTF_ASSERT(wait_for([&]() { return !tm.backchannel_open(t); }, 2000));
    RTF_ASSERT(chrono::steady_clock::now() - opened < chrono::milliseconds(1500));

    // Audio: it opens again, and now stays for idle_close_ms after the last.
    auto tone = s16_tone(8000, 500, 60);
    for(size_t at = 0; at < tone.size(); at += 320)
        RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data() + at, 320) == 0);
    RTF_ASSERT(wait_for([&]() { return cam.rtp_count() == 3; }, 2000));
    this_thread::sleep_for(chrono::milliseconds(1000));
    RTF_ASSERT(tm.backchannel_open(t));
    tm.close(t);
}

void test_r_talk::test_pacer_bounds_the_delay()
{
    // More than 300 ms waiting (15 payloads of 20 ms): the oldest go, down to the 60 ms target.
    r_talk_pacer p(20);
    size_t dropped = 0;
    for(uint8_t i = 1; i <= 15; ++i)
        dropped += p.push(pl(i), 0);
    RTF_ASSERT_EQUAL(dropped, (size_t)0);
    RTF_ASSERT_EQUAL(p.waiting(), (size_t)15);
    RTF_ASSERT_EQUAL(p.push(pl(16), 0), (size_t)13);
    RTF_ASSERT_EQUAL(p.waiting(), (size_t)3);
    // The newest are what's left.
    RTF_ASSERT_EQUAL((int)p.next(0).value().payload[0], 14);

    // Other packet times keep the same limits in time.
    r_talk_pacer q(40);   // 2 payloads target, 7 most
    for(uint8_t i = 1; i <= 7; ++i)
        RTF_ASSERT_EQUAL(q.push(pl(i), 0), (size_t)0);
    RTF_ASSERT_EQUAL(q.push(pl(8), 0), (size_t)6);
    RTF_ASSERT_EQUAL(q.ptime_ms(), 40);
}

void test_r_talk::test_pacer_spurts()
{
    r_talk_pacer p(20);
    // One payload alone: it waits for the target, or for 60 ms after it came, whichever is sooner.
    p.push(pl(1), 0);
    RTF_ASSERT(p.next(59).is_null());
    RTF_ASSERT_EQUAL(p.ms_until_due(40), (int64_t)20);
    auto a = p.next(60);
    RTF_ASSERT(!a.is_null() && a.value().spurt_start);
    // Ran dry: the spurt ends once its last payload's time has passed, and the next one starts a new spurt.
    RTF_ASSERT(p.next(80).is_null());
    for(uint8_t i = 2; i <= 4; ++i)
        p.push(pl(i), 500);
    auto b = p.next(500);
    RTF_ASSERT(!b.is_null() && b.value().spurt_start && b.value().payload[0] == 2);
    auto c = p.next(520);
    RTF_ASSERT(!c.is_null() && !c.value().spurt_start);
    // More arriving while it plays goes on in the same spurt.
    p.push(pl(5), 525);
    RTF_ASSERT(!p.next(540).is_null());
    auto e = p.next(560);
    RTF_ASSERT(!e.is_null() && !e.value().spurt_start && e.value().payload[0] == 5);
    // Run dry, but the last payload's time not over yet: one that comes in time goes on in the same spurt, on time.
    RTF_ASSERT(p.next(565).is_null());
    p.push(pl(6), 570);
    RTF_ASSERT(p.next(575).is_null());
    auto f = p.next(580);
    RTF_ASSERT(!f.is_null() && !f.value().spurt_start && f.value().payload[0] == 6);
}

void test_r_talk::test_talk_rtp_time_across_a_pause()
{
    // Two bursts of speech with a pause between: the second starts a new spurt (marked), and its RTP time has moved on
    // by the pause, no more: the gap in timestamps is about the time between the two (not a payload's worth over it).
    fake_camera cam;
    cam.start();
    auto c = doorbell(cam);
    r_talk_manager tm([&](const string&) { return r_nullable<r_disco::r_camera>(c); },
                      [&]() { return vector<r_disco::r_camera>{c}; });
    int error = 0;
    auto t = tm.open("door", error);
    RTF_ASSERT(t != 0);
    auto tone = s16_tone(8000, 500, 100);   // 5 payloads
    for(size_t at = 0; at < tone.size(); at += 320)
        RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data() + at, 320) == 0);
    RTF_ASSERT(wait_for([&]() { return cam.rtp_count() == 5; }, 3000));
    this_thread::sleep_for(chrono::milliseconds(500));
    for(size_t at = 0; at < tone.size(); at += 320)
        RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data() + at, 320) == 0);
    RTF_ASSERT(wait_for([&]() { return cam.rtp_count() == 10; }, 3000));
    tm.close(t);

    lock_guard<mutex> g(cam.lock);
    const auto& r = cam.rtp;
    RTF_ASSERT(r[0].marker && r[5].marker);
    for(size_t i = 1; i < 5; ++i)
        RTF_ASSERT(!r[i].marker && !r[5 + i].marker);
    // The RTP gap between the spurts, against the time between their sends (8 samples a ms): within a payload.
    const int64_t rtp_ms = (int64_t)(uint32_t)(r[5].ts - r[4].ts) / 8;
    const int64_t wall_ms = r[5].at_ms - r[4].at_ms;
    RTF_ASSERT(wall_ms >= 400);
    RTF_ASSERT(rtp_ms >= wall_ms - 20 && rtp_ms <= wall_ms + 10);
}

void test_r_talk::test_backchannel_packet_time()
{
    const string base = "rtsp://h/";
    auto pt = [&](const string& extra) {
        auto t = pick_backchannel_track("m=audio 0 RTP/AVP 0\r\n" + extra + "a=sendonly\r\na=control:back\r\n", base);
        RTF_ASSERT(!t.is_null());
        return t.value().ptime_ms;
    };
    RTF_ASSERT_EQUAL(pt(""), 20);
    RTF_ASSERT_EQUAL(pt("a=ptime:40\r\n"), 40);
    RTF_ASSERT_EQUAL(pt("a=ptime:40\r\na=maxptime:30\r\n"), 30);
    RTF_ASSERT_EQUAL(pt("a=maxptime:10\r\n"), 10);
    RTF_ASSERT_EQUAL(pt("a=ptime:25\r\n"), 20);   // whole 10 ms
    RTF_ASSERT_EQUAL(pt("a=ptime:100\r\n"), 60);  // at most 60
    RTF_ASSERT_EQUAL(pt("a=ptime:5\r\n"), 10);    // at least 10
    RTF_ASSERT_EQUAL(pt("a=ptime:x\r\n"), 20);
    // The encoder makes payloads of that time.
    RTF_ASSERT_EQUAL(r_talk_encoder("PCMU", 8000, 40).samples_per_payload(), (size_t)320);
    RTF_ASSERT_EQUAL(r_talk_encoder("PCMU", 16000, 20).samples_per_payload(), (size_t)320);
    RTF_ASSERT_EQUAL(r_talk_encoder("PCMU", 8000).samples_per_payload(), (size_t)160);
    RTF_ASSERT_THROWS(r_talk_encoder("PCMU", 8000, 5), std::exception);
}

void test_r_talk::test_talk_sends_at_the_pace_it_plays()
{
    // 200 ms of audio handed over at once (a burst off the network): it reaches the camera spread over about 200 ms,
    // one payload every 20 ms, with RTP times 160 apart and only the first marked.
    fake_camera cam;
    cam.start();
    auto c = doorbell(cam);
    r_talk_manager tm([&](const string&) { return r_nullable<r_disco::r_camera>(c); },
                      [&]() { return vector<r_disco::r_camera>{c}; });
    int error = 0;
    auto t = tm.open("door", error);
    RTF_ASSERT(t != 0);
    auto tone = s16_tone(8000, 500, 200);
    for(size_t at = 0; at < tone.size(); at += 320)
        RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data() + at, 320) == 0);
    RTF_ASSERT(wait_for([&]() { return cam.rtp_count() == 10; }, 3000));
    tm.close(t);

    lock_guard<mutex> g(cam.lock);
    const auto& r = cam.rtp;
    RTF_ASSERT_EQUAL(r.size(), (size_t)10);
    // Sent as it plays, not all at once: the last about 180 ms after the first.
    const auto spread = r.back().at_ms - r.front().at_ms;
    RTF_ASSERT(spread >= 150 && spread <= 400);
    for(size_t i = 1; i < r.size(); ++i)
    {
        RTF_ASSERT(r[i].at_ms - r[i - 1].at_ms >= 5);   // never two together
        RTF_ASSERT_EQUAL(r[i].ts - r[i - 1].ts, (uint32_t)160);
        RTF_ASSERT_EQUAL((uint16_t)(r[i].seq - r[i - 1].seq), (uint16_t)1);
        RTF_ASSERT(!r[i].marker);
    }
    RTF_ASSERT(r.front().marker);
}

void test_r_talk::test_talk_stats_count_what_was_left()
{
    // Closed while payloads are still waiting their turn to go: they count as left to send, and the counts add up.
    mutex m;
    vector<string> lines;
    r_utils::r_logger::set_log_callback([&](r_utils::r_logger::LOG_LEVEL, const string& line) {
        lock_guard<mutex> g(m);
        lines.push_back(line);
    });
    {
        fake_camera cam;
        cam.start();
        auto c = doorbell(cam);
        r_talk_manager tm([&](const string&) { return r_nullable<r_disco::r_camera>(c); },
                          [&]() { return vector<r_disco::r_camera>{c}; });
        int error = 0;
        auto t = tm.open("door", error);
        RTF_ASSERT(t != 0);
        RTF_ASSERT(wait_for([&]() { return tm.backchannel_open(t); }, 2000));
        auto tone = s16_tone(8000, 500, 200);   // 10 payloads, paced over 200 ms
        for(size_t at = 0; at < tone.size(); at += 320)
            RTF_ASSERT(tm.push(t, "s16le", 8000, tone.data() + at, 320) == 0);
        RTF_ASSERT(wait_for([&]() { return cam.rtp_count() >= 1; }, 2000));
        tm.close(t);
    }
    r_utils::r_logger::clear_log_callback();

    lock_guard<mutex> g(m);
    auto all = find_if(lines.begin(), lines.end(), [](const string& l) { return l.find("talk[door]: talk ") != string::npos && l.find(" in all: ") != string::npos; });
    RTF_ASSERT(all != lines.end());
    auto count = [&](const string& name) {
        auto at = all->find(name + " ", all->find(" in all: ") + 9);
        RTF_ASSERT(at != string::npos);
        return stoull(all->substr(at + name.size() + 1));
    };
    const auto left = count("left to send");
    RTF_ASSERT(left >= 1);
    RTF_ASSERT_EQUAL(count("made"), count("sent") + count("trimmed") + left);
    RTF_ASSERT_EQUAL(count("in"), 10ULL);
}

void test_r_talk::test_camera_that_didnt_answer_is_asked_again()
{
    // A camera (not a doorbell) still starting after a power cut: it doesn't answer at first, then does.
    fake_camera booting;
    booting.describe_status = 503;
    booting.start();
    auto c = doorbell(booting, "cats");
    c.kind.set_value("camera");
    r_talk_manager::options o;
    o.io_timeout_ms = 1000;
    o.camera_retry_ms = {300, 600};
    r_talk_manager tm([&](const string&) { return r_nullable<r_disco::r_camera>(c); },
                      [&]() { return vector<r_disco::r_camera>{c}; }, o);
    auto asked = [&]() { lock_guard<mutex> g(booting.lock); return booting.requests.size(); };

    tm.probe_now();
    RTF_ASSERT(tm.talk_capable("cats") == 0);
    auto first = asked();
    RTF_ASSERT(first > 0);
    tm.probe_now();
    RTF_ASSERT(asked() == first);                   // not before its first wait
    this_thread::sleep_for(chrono::milliseconds(400));
    tm.probe_now();
    auto second = asked();
    RTF_ASSERT(second > first);                     // asked again after it
    RTF_ASSERT(tm.talk_capable("cats") == 0);
    this_thread::sleep_for(chrono::milliseconds(400));
    tm.probe_now();
    RTF_ASSERT(asked() == second);                  // the next wait is longer
    booting.describe_status = 200;                  // it's up
    this_thread::sleep_for(chrono::milliseconds(300));
    tm.probe_now();
    RTF_ASSERT(tm.talk_capable("cats") == 1);
}

void test_r_talk::test_camera_is_asked_within_the_probe_timeout()
{
    // A camera (not a doorbell) that takes the connection and never answers: asked within probe_timeout_ms, not the
    // 5 s io_timeout_ms a doorbell gets.
    scripted_camera silent;
    silent.handle = [](scripted_camera& cam, r_socket& c) { cam.hold(c); };
    silent.start();
    r_disco::r_camera c;
    c.id = "garage";
    c.kind.set_value("camera");
    c.rtsp_url.set_value(silent.base());
    r_talk_manager::options o;
    o.io_timeout_ms = 5000;
    o.probe_timeout_ms = 300;
    r_talk_manager tm([&](const string&) { return r_nullable<r_disco::r_camera>(c); },
                      [&]() { return vector<r_disco::r_camera>{c}; }, o);
    auto start = chrono::steady_clock::now();
    tm.probe_now();
    auto took = chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now() - start).count();
    RTF_ASSERT(took < 2500);
    RTF_ASSERT(tm.talk_capable("garage") == 0);
}

void test_r_talk::test_capability_is_kept_from_pairing()
{
    // Whether a camera can talk is asked when it's paired and kept (cameras.db, here a map): a restart asks nothing it
    // answers; another address, login or model asks again; one that didn't answer is kept as nothing.
    fake_camera cam, plain;
    plain.offer_backchannel = false;
    cam.start();
    plain.start();
    vector<r_disco::r_camera> cameras = {doorbell(cam, "door"), doorbell(plain, "porch")};
    cameras[1].kind.set_value("camera");
    auto away = doorbell(cam, "away");
    away.kind.set_value("camera");
    away.rtsp_url.set_value("rtsp://127.0.0.1:1/x");
    cameras.push_back(away);
    mutex m;
    map<string, r_disco::r_camera_talk> store;
    int saves = 0;
    auto make = [&](r_talk_manager::options o) {
        auto tm = make_unique<r_talk_manager>(
            [&](const string& id) {
                lock_guard<mutex> g(m);
                for(auto& c : cameras)
                    if(c.id == id)
                        return r_nullable<r_disco::r_camera>(c);
                return r_nullable<r_disco::r_camera>();
            },
            [&]() { lock_guard<mutex> g(m); return cameras; }, o);
        tm->set_store([&]() { return store; },
                      [&](const string& id, const r_disco::r_camera_talk& t) { store[id] = t; ++saves; });
        return tm;
    };
    auto asked = [](fake_camera& f) { lock_guard<mutex> g(f.lock); return f.requests.size(); };
    r_talk_manager::options o;
    o.io_timeout_ms = 1000;

    {
        auto tm = make(o);
        tm->probe_now();
        RTF_ASSERT(tm->talk_capable("door") == 1);
        RTF_ASSERT(tm->talk_capable("porch") == 0);
        RTF_ASSERT(tm->talk_capable("away") == 0);
    }
    RTF_ASSERT(store.size() == 2);
    RTF_ASSERT(store["door"].can == 1 && store["door"].codec == "PCMU" && store["door"].rate == 8000);
    RTF_ASSERT(store["porch"].can == 0);
    RTF_ASSERT(store.count("away") == 0);              // didn't answer: nothing kept

    // A restart: what's kept is used, nothing is asked again but the one that didn't answer.
    auto porch_asked = asked(plain);
    saves = 0;
    {
        auto tm = make(o);
        tm->probe_now();
        RTF_ASSERT(tm->talk_capable("door") == 1);
        RTF_ASSERT(tm->talk_capable("porch") == 0);
        RTF_ASSERT(asked(plain) == porch_asked);
        RTF_ASSERT(saves == 0);
        int error = 0;
        auto t = tm->open("door", error);
        RTF_ASSERT(t != 0);
        tm->close(t);
    }
    RTF_ASSERT(asked(plain) == porch_asked);

    // Its kind changing asks nothing (a speaker is the hardware's); another model or address does.
    {
        lock_guard<mutex> g(m);
        cameras[0].kind.set_value("camera");
        cameras[1].model.set_value("RLC-510A");
    }
    {
        auto tm = make(o);
        tm->probe_now();
        RTF_ASSERT(tm->talk_capable("door") == 1);
        RTF_ASSERT(asked(plain) > porch_asked);         // the porch's new model: asked again
        RTF_ASSERT(saves == 1);
        {
            lock_guard<mutex> g(m);
            cameras[0].rtsp_url.set_value(plain.base());  // the door moved to a camera without a backchannel
        }
        tm->probe_now();
        RTF_ASSERT(tm->talk_capable("door") == 0);
        RTF_ASSERT(store["door"].can == 0);
        // A firmware update asks again, once.
        auto before = asked(plain);
        {
            lock_guard<mutex> g(m);
            cameras[1].firmware_version.set_value("v3.1.0");
        }
        tm->probe_now();
        RTF_ASSERT(asked(plain) > before);
        before = asked(plain);
        tm->probe_now();
        RTF_ASSERT(asked(plain) == before);
    }
}
