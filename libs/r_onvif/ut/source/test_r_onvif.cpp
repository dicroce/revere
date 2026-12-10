
#include "test_r_onvif.h"
#include "r_onvif/r_onvif_session.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_sha1.h"
#include "r_utils/r_uuid.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_std_utils.h"
#include <string.h>
#include <map>
#include <chrono>
#include "r_utils/r_udp_socket.h"
#include <atomic>
#include <thread>

using namespace std;
using namespace r_onvif;
using namespace r_utils;

REGISTER_TEST_FIXTURE(test_r_onvif);

void test_r_onvif::setup()
{
    r_raw_socket::socket_startup();
}

void test_r_onvif::teardown()
{
}

// A live test against real cameras: it needs REVERE_TEST_CAMERA_USERNAME and REVERE_TEST_CAMERA_PASSWORD
// (never put a camera's credentials in this file) and is skipped without them.
void test_r_onvif::test_r_onvif_session_basic()
{
    auto user = r_std_utils::get_env("REVERE_TEST_CAMERA_USERNAME");
    auto pass = r_std_utils::get_env("REVERE_TEST_CAMERA_PASSWORD");
    if(user.empty() || pass.empty())
    {
        printf("skipped: set REVERE_TEST_CAMERA_USERNAME and REVERE_TEST_CAMERA_PASSWORD to run\n");
        return;
    }

    auto discovered = r_onvif::discover(r_uuid::generate());

    auto filtered = r_onvif::filter_discovered(discovered);

    for(auto& di : filtered)
    {
        printf("%s\n", di.camera_name.c_str());
        r_nullable<string> username, password;
        username = user;
        password = pass;
        r_onvif_cam cam(di.host, di.port, di.protocol, di.uri, username, password);

        auto caps = cam.get_camera_capabilities();

        auto oms = cam.get_media_service(caps);

        printf("onvif media service url=%s\n", oms.c_str());

        auto profile_tokens = cam.get_profile_tokens(oms);

        for(auto& pt : profile_tokens)
        {
            printf("profile_token=%s, encoding=%s, width=%d, height=%d\n", pt.token.c_str(), pt.encoding.c_str(), pt.width, pt.height);
        }










    }

//    r_onvif_session session;

//    auto discovered2= session.discover();

//    printf("discovered2.size()=%ld\n", discovered2.size());

//    bool foundSomething = false;
//    for(auto& di : discovered2)
//    {
//    }

#if 0
    struct keys
    {
        string username;
        string password;
    };

    map<string, keys> key_map;

    {
        // reolink rlc810a
        keys k;
        k.username = "login";
        k.password = "password";
        key_map.insert(make_pair("urn:uuid:2419d68a-2dd2-21b2-a205-ec:71:db:16:b1:12",k));
    }

    {
        // axis m-3075
        keys k;
        k.username = "login";
        k.password = "password";
        key_map.insert(make_pair("urn:uuid:e58f6613-b3bf-4aa0-90da-250d77bb2fda",k));
    }

    r_onvif_session session;

    auto discovered = session.discover();

    bool foundSomething = false;
    for(auto& di : discovered)
    {
        if(key_map.find(di.address) != key_map.end())
        {
            auto keys = key_map.at(di.address);

            auto rdi = session.get_rtsp_url(
                di.camera_name,
                di.ipv4,
                di.xaddrs,
                di.address,
                keys.username,
                keys.password
            );

            if(!rdi.is_null())
            {
                foundSomething = true;
                RTF_ASSERT(rdi.value().rtsp_url.find("rtsp://") != string::npos);
                printf("camera_name=%s, rtsp_url=%s\n", di.camera_name.c_str(), rdi.value().rtsp_url.c_str());
                fflush(stdout);
            }
        }
    }

    RTF_ASSERT(foundSomething);
#endif
}

// A stop request ends a probe before it sends anything, so a shutdown never
// waits on a send or a receive timeout (r_agent::stop() joins this thread).
void test_r_onvif::test_r_onvif_probes_stop_at_once()
{
    auto stopped = []{ return false; };

    auto started = std::chrono::steady_clock::now();
    auto unicast = r_onvif::discover_unicast(r_uuid::generate(), {"127.0.0.1", "127.0.0.2", "127.0.0.3"}, stopped);
    auto unicast_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    RTF_ASSERT(unicast.empty());
    RTF_ASSERT(unicast_ms < 500);

    started = std::chrono::steady_clock::now();
    auto multicast = r_onvif::discover(r_uuid::generate(), stopped);
    auto multicast_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    RTF_ASSERT(multicast.empty());
    RTF_ASSERT(multicast_ms < 500);
}

// A sweep's probes go out a few at a time: 321 targets are 20 pauses of 50 ms,
// then the 2 s wait for replies.
void test_r_onvif::test_unicast_probes_are_paced()
{
    std::vector<std::string> targets(321, "127.0.0.1");
    auto started = std::chrono::steady_clock::now();
    r_onvif::discover_unicast(r_uuid::generate(), targets);
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    RTF_ASSERT(ms >= 2900);
}

namespace
{
std::string probe_match(const std::string& xaddrs, const std::string& address = "urn:uuid:11111111-2222-3333-4444-555555555555")
{
    return
        "<?xml version=\"1.0\"?>"
        "<s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\" xmlns:a=\"http://schemas.xmlsoap.org/ws/2004/08/addressing\""
        " xmlns:d=\"http://schemas.xmlsoap.org/ws/2005/04/discovery\"><s:Body><d:ProbeMatches><d:ProbeMatch>"
        "<a:EndpointReference><a:Address>" + address + "</a:Address></a:EndpointReference>"
        "<d:Scopes>onvif://www.onvif.org/name/Porch</d:Scopes>"
        "<d:XAddrs>" + xaddrs + "</d:XAddrs>"
        "</d:ProbeMatch></d:ProbeMatches></s:Body></s:Envelope>";
}
}

// A reply is used only for services on the host that sent it: one naming
// another host's address is dropped.
void test_r_onvif::test_discovery_uses_only_the_senders_services()
{
    auto own = filter_discovered({{"10.0.0.5", probe_match("http://10.0.0.5/onvif/device_service")}});
    RTF_ASSERT(own.size() == 1);
    RTF_ASSERT(own[0].host == "10.0.0.5");

    auto other = filter_discovered({{"10.0.0.66", probe_match("http://10.0.0.5/onvif/device_service")}});
    RTF_ASSERT(other.empty());

    // Of several addresses, only the sender's.
    auto mixed = filter_discovered({{"10.0.0.5", probe_match("http://10.0.0.99/onvif/device_service http://10.0.0.5:8000/onvif/device_service")}});
    RTF_ASSERT(mixed.size() == 1);
    RTF_ASSERT(mixed[0].host == "10.0.0.5" && mixed[0].port == 8000);

    auto unknown_sender = filter_discovered({{"", probe_match("http://10.0.0.5/onvif/device_service")}});
    RTF_ASSERT(unknown_sender.empty());
}

void test_r_onvif::test_redirects_stay_on_host()
{
    RTF_ASSERT(redirect_stays_on_host("10.0.0.5", "/onvif/device_service"));
    RTF_ASSERT(redirect_stays_on_host("10.0.0.5", "device_service"));
    RTF_ASSERT(redirect_stays_on_host("10.0.0.5", "http://10.0.0.5:8080/onvif/device_service"));
    RTF_ASSERT(redirect_stays_on_host("Camera.local", "https://camera.LOCAL/onvif/device_service"));
    RTF_ASSERT(!redirect_stays_on_host("10.0.0.5", "http://10.0.0.66/onvif/device_service"));
    RTF_ASSERT(!redirect_stays_on_host("10.0.0.5", "http://10.0.0.5.example.com/x"));
    RTF_ASSERT(!redirect_stays_on_host("10.0.0.5", "http:///x"));
}

void test_r_onvif::test_url_on_host()
{
    // Already on the camera's host: unchanged.
    RTF_ASSERT(url_on_host("rtsp://10.0.0.5:554/h264?ch=1", "10.0.0.5") == "rtsp://10.0.0.5:554/h264?ch=1");
    RTF_ASSERT(url_on_host("rtsp://Camera.LOCAL/live", "camera.local") == "rtsp://Camera.LOCAL/live");
    RTF_ASSERT(url_on_host("rtsp://admin:pw@10.0.0.5/live", "10.0.0.5") == "rtsp://admin:pw@10.0.0.5/live");

    // Another host: moved to the camera's, port, path and query kept.
    RTF_ASSERT(url_on_host("rtsp://10.0.0.66:8554/h264?ch=1", "10.0.0.5") == "rtsp://10.0.0.5:8554/h264?ch=1");
    RTF_ASSERT(url_on_host("http://127.0.0.1/onvif/media", "10.0.0.5") == "http://10.0.0.5/onvif/media");
    RTF_ASSERT(url_on_host("rtsp://10.0.0.5.example.com/live", "10.0.0.5") == "rtsp://10.0.0.5/live");
    RTF_ASSERT(url_on_host("rtsp://evil.example", "10.0.0.5") == "rtsp://10.0.0.5");
    RTF_ASSERT(url_on_host("rtsp://10.0.0.66?x=1", "10.0.0.5") == "rtsp://10.0.0.5?x=1");

    // A user part never decides the host, and is dropped with it.
    RTF_ASSERT(url_on_host("rtsp://10.0.0.5@10.0.0.66:554/live", "10.0.0.5") == "rtsp://10.0.0.5:554/live");
    RTF_ASSERT(url_on_host("rtsp://u:p@10.0.0.66/live", "10.0.0.5") == "rtsp://10.0.0.5/live");

    // IPv6, either side.
    RTF_ASSERT(url_on_host("rtsp://[fe80::1]:554/live", "10.0.0.5") == "rtsp://10.0.0.5:554/live");
    RTF_ASSERT(url_on_host("rtsp://10.0.0.66:554/live", "fd00::5") == "rtsp://[fd00::5]:554/live");
    RTF_ASSERT(url_on_host("rtsp://[FD00::5]:554/live", "fd00::5") == "rtsp://[FD00::5]:554/live");

    // Not a URL: left alone.
    RTF_ASSERT(url_on_host("/onvif/media", "10.0.0.5") == "/onvif/media");
}

// A camera on 127.0.0.1 whose media service address and stream URI name other hosts. The media call still reaches
// it (127.0.0.2 is loopback too, but nothing listens there), and the stream URI comes back on its address.
void test_r_onvif::test_camera_addresses_stay_on_its_host()
{
    int port = RTF_NEXT_PORT();
    r_socket listener;
    listener.bind(port, "127.0.0.1");
    listener.listen();

    // The client runs on its own thread; this one plays the camera until the client is done.
    std::atomic<bool> done{false};
    string uri;
    std::thread client([&]() {
        try
        {
            r_onvif_cam cam("127.0.0.1", port, "http", "/onvif/device_service",
                            r_nullable<string>("admin"), r_nullable<string>("pw"));
            uri = cam.get_stream_uri("http://127.0.0.2:" + to_string(port) + "/onvif/media", "profile_1");
        }
        catch (...) {}
        done = true;
    });

    int media_calls = 0;
    bool credentials_seen = false;
    for (int i = 0; i < 200 && !done; ++i)
    {
        uint64_t wait = 50;
        if (!listener.wait_till_recv_wont_block(wait))
            continue;
        auto conn = listener.accept();
        string request;
        char buf[4096];
        for (int reads = 0; reads < 100; ++reads)
        {
            auto header_end = request.find("\r\n\r\n");
            if (header_end != string::npos)
            {
                auto cl = r_string_utils::to_lower(request).find("content-length:");
                size_t len = cl == string::npos ? 0 : (size_t)stoi(request.substr(cl + 15));
                if (request.size() >= header_end + 4 + len)
                    break;
            }
            uint64_t w = 2000;
            if (!conn.wait_till_recv_wont_block(w))
                break;
            auto n = conn.recv(buf, sizeof(buf));
            if (n <= 0)
                break;
            request.append(buf, n);
        }
        string body;
        if (request.find("GetSystemDateAndTime") != string::npos)
            body = "<tds:GetSystemDateAndTimeResponse><tds:SystemDateAndTime><tt:UTCDateTime>"
                   "<tt:Date><tt:Year>2026</tt:Year><tt:Month>12</tt:Month><tt:Day>9</tt:Day></tt:Date>"
                   "<tt:Time><tt:Hour>20</tt:Hour><tt:Minute>0</tt:Minute><tt:Second>0</tt:Second></tt:Time>"
                   "</tt:UTCDateTime></tds:SystemDateAndTime></tds:GetSystemDateAndTimeResponse>";
        else if (request.find("GetStreamUri") != string::npos)
        {
            ++media_calls;
            credentials_seen = request.find("UsernameToken") != string::npos;
            body = "<trt:GetStreamUriResponse><trt:MediaUri><tt:Uri>rtsp://10.9.9.9:8554/live?ch=1</tt:Uri>"
                   "</trt:MediaUri></trt:GetStreamUriResponse>";
        }
        string envelope = "<?xml version=\"1.0\"?><s:Envelope xmlns:s=\"http://www.w3.org/2003/05/soap-envelope\" "
                          "xmlns:tds=\"http://www.onvif.org/ver10/device/wsdl\" xmlns:trt=\"http://www.onvif.org/ver10/media/wsdl\" "
                          "xmlns:tt=\"http://www.onvif.org/ver10/schema\"><s:Body>" + body + "</s:Body></s:Envelope>";
        string response = "HTTP/1.1 200 OK\r\nContent-Type: application/soap+xml\r\nConnection: close\r\nContent-Length: " +
                          to_string(envelope.size()) + "\r\n\r\n" + envelope;
        conn.send(response.c_str(), response.size());
        conn.close();
    }
    client.join();
    listener.close();

    RTF_ASSERT(media_calls == 1);
    RTF_ASSERT(credentials_seen);
    RTF_ASSERT(uri == "rtsp://127.0.0.1:8554/live?ch=1");
}

// Something that answers a probe without end: the socket never goes quiet, so reading stops at a number of replies,
// or after a time, whichever comes first.
void test_r_onvif::test_probe_replies_stop_at_a_limit()
{
    int port = RTF_NEXT_PORT();
    r_udp_socket sock;
    sock.set_recv_timeout(std::chrono::milliseconds(2000));
    sock.bind(port, "127.0.0.1");

    std::atomic<bool> stop{false};
    std::thread flood([&]() {
        try
        {
            r_udp_socket out;
            out.set_send_timeout(std::chrono::milliseconds(200));
            out.bind(0, "127.0.0.1");
            r_socket_address to(port, "127.0.0.1");
            const std::string reply = "reply";
            while (!stop)
            {
                out.sendto((const uint8_t*)reply.c_str(), reply.size(), to, true);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
        catch (...) {}
    });

    auto ms_since = [](std::chrono::steady_clock::time_point t) {
        return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t).count();
    };

    // By count.
    std::vector<discovery_reply> by_count;
    auto started = std::chrono::steady_clock::now();
    read_probe_replies(sock, 1, {}, by_count, 50, std::chrono::milliseconds(8000));
    auto count_ms = ms_since(started);

    // By time.
    std::vector<discovery_reply> by_time;
    started = std::chrono::steady_clock::now();
    read_probe_replies(sock, 1, {}, by_time, 1000000, std::chrono::milliseconds(500));
    auto time_ms = ms_since(started);

    stop = true;
    flood.join();

    RTF_ASSERT(by_count.size() == 50);
    RTF_ASSERT(count_ms < 4000);
    RTF_ASSERT(!by_time.empty());
    RTF_ASSERT(time_ms >= 450 && time_ms < 2000);

    // Quiet again, it ends on the socket's timeout as before, well inside the limits.
    std::vector<discovery_reply> quiet;
    uint8_t drain[64];
    r_socket_address from(0);
    sock.set_recv_timeout(std::chrono::milliseconds(100));
    while (sock.recvfrom(drain, sizeof(drain), from) > 0) {}
    started = std::chrono::steady_clock::now();
    read_probe_replies(sock, 2, {}, quiet);
    RTF_ASSERT(quiet.empty());
    RTF_ASSERT(ms_since(started) < 1000);
}

// A camera that says gigabytes are coming and then sends none. Each call fails when the headers are in. Without the
// limit each would wait out its 30 second read, and the first contact makes several.
void test_r_onvif::test_an_oversized_reply_is_refused_at_once()
{
    int port = RTF_NEXT_PORT();
    r_socket listener;
    listener.bind(port, "127.0.0.1");
    listener.listen();

    std::atomic<bool> done{false};
    int64_t ms = 0;
    bool time_known = true;
    std::thread client([&]() {
        auto started = std::chrono::steady_clock::now();
        try
        {
            r_onvif_cam cam("127.0.0.1", port, "http", "/onvif/device_service", r_nullable<string>(), r_nullable<string>());
            time_known = !cam.clock_offset_seconds().is_null();
        }
        catch (...) {}
        ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
        done = true;
    });

    int requests = 0;
    std::vector<r_socket> held;
    while (!done)
    {
        uint64_t wait = 20;
        if (!listener.wait_till_recv_wont_block(wait))
            continue;
        held.push_back(listener.accept());
        ++requests;
        const string reply = "HTTP/1.1 200 OK\r\nContent-Type: application/soap+xml\r\nContent-Length: 2147483647\r\n\r\n<";
        held.back().send(reply.c_str(), reply.size());
    }
    client.join();
    for (auto& c : held)
        c.close();
    listener.close();

    RTF_ASSERT(requests >= 2);
    RTF_ASSERT(!time_known);
    RTF_ASSERT(ms < 15000);
}
