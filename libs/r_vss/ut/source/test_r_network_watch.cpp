#include "test_r_network_watch.h"
#include "r_vss/r_network_watch.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_string_utils.h"
#include <map>
#include <memory>
#include <set>

using namespace std;
using namespace std::chrono;
using namespace r_vss;

REGISTER_TEST_FIXTURE(test_r_network_watch);

namespace
{
const auto T0 = r_network_watch::clock::time_point(hours(100));
r_network_watch::clock::time_point at(int ms) { return T0 + milliseconds(ms); }

// A network the test changes by hand, and how many times it was looked at.
struct fake_network
{
    string sig;
    int looked {0};
    string operator()() { ++looked; return sig; }
};

// A stream that only knows whether its video comes and that it was dropped.
struct fake_stream
{
    bool video {true};
    int drops {0};
    bool receiving_video() const { return video; }
    void drop() { ++drops; }
};
}

void test_r_network_watch::test_the_first_signature_is_not_a_change()
{
    r_network_watch w;
    fake_network n;
    n.sig = "en0=192.168.1.5/255.255.255.0;";
    for(int ms = 0; ms <= 10000; ms += 1000)
        RTF_ASSERT(!w.poll(at(ms), [&]{ return n(); }));
}

void test_r_network_watch::test_a_change_counts_once_it_has_held()
{
    // Wi-Fi to Ethernet: the new signature must stay the same for HOLD (3 s) before it is a change, and it is one once.
    r_network_watch w;
    fake_network n;
    n.sig = "en0=192.168.1.5/255.255.255.0;";
    RTF_ASSERT(!w.poll(at(0), [&]{ return n(); }));
    n.sig = "en7=192.168.1.9/255.255.255.0;";
    RTF_ASSERT(!w.poll(at(1000), [&]{ return n(); }));      // first seen
    RTF_ASSERT(!w.poll(at(2000), [&]{ return n(); }));      // held 1 s
    RTF_ASSERT(!w.poll(at(3000), [&]{ return n(); }));      // held 2 s
    RTF_ASSERT(w.poll(at(4000), [&]{ return n(); }));       // held 3 s
    RTF_ASSERT(!w.poll(at(5000), [&]{ return n(); }));
    n.sig = "en0=192.168.1.5/255.255.255.0;";
    RTF_ASSERT(!w.poll(at(6000), [&]{ return n(); }));
    RTF_ASSERT(!w.poll(at(8000), [&]{ return n(); }));
    RTF_ASSERT(w.poll(at(9000), [&]{ return n(); }));
}

void test_r_network_watch::test_a_flap_is_not_a_change()
{
    // An address that comes and goes, or a different one each time, never holds for HOLD.
    r_network_watch w;
    fake_network n;
    n.sig = "a";
    RTF_ASSERT(!w.poll(at(0), [&]{ return n(); }));
    int ms = 1000;
    for(auto s : {"b", "a", "b", "c", "a", "b", "c", "a"})
    {
        n.sig = s;
        RTF_ASSERT(!w.poll(at(ms), [&]{ return n(); }));
        ms += 1000;
    }
}

void test_r_network_watch::test_losing_and_regaining_the_network_are_changes()
{
    r_network_watch w;
    fake_network n;
    n.sig = "en0=10.0.0.2/255.0.0.0;";
    RTF_ASSERT(!w.poll(at(0), [&]{ return n(); }));
    n.sig = "";
    bool changed = false;
    for(int ms = 1000; ms <= 5000; ms += 1000)
        changed = changed || w.poll(at(ms), [&]{ return n(); });
    RTF_ASSERT(changed);                                    // no network at all
    n.sig = "en0=10.0.0.2/255.0.0.0;";
    changed = false;
    for(int ms = 6000; ms <= 10000; ms += 1000)
        changed = changed || w.poll(at(ms), [&]{ return n(); });
    RTF_ASSERT(changed);                                    // and back
}

void test_r_network_watch::test_polls_between_checks_do_not_look_at_the_network()
{
    // The keeper's loop wakes for every command: ten passes within a second are one look at the network.
    r_network_watch w;
    fake_network n;
    n.sig = "a";
    for(int ms = 0; ms < 1000; ms += 100)
        w.poll(at(ms), [&]{ return n(); });
    RTF_ASSERT_EQUAL(n.looked, 1);
    w.poll(at(1000), [&]{ return n(); });
    RTF_ASSERT_EQUAL(n.looked, 2);

    // And a change seen on two passes a few ms apart is not "held".
    n.sig = "b";
    RTF_ASSERT(!w.poll(at(2000), [&]{ return n(); }));
    RTF_ASSERT(!w.poll(at(2010), [&]{ return n(); }));
    RTF_ASSERT(!w.poll(at(2020), [&]{ return n(); }));
}

namespace
{
// The keeper's pass over fake streams once a second, on a computer with these addresses of its own.
struct fake_keeper
{
    map<string, shared_ptr<fake_stream>> streams;
    set<string> own;                // this computer's addresses
    map<string, string> ways;       // a camera's address -> the one of them on the way there
    int looked {0};                 // up a way
    r_camera_network_watches watches;
    int ms {0};

    string way(const string& address) { ++looked; return ways[address]; }
    bool here(const string& from) const
    {
        for(auto& ip : r_utils::r_string_utils::split(from, ','))
            if(own.count(ip) > 0)
                return true;
        return false;
    }
    // As the keeper does: the watch first, then the stream.
    void start(const string& id, const string& address, bool video = true)
    {
        watches.starting(at(ms), id, address, [this](const string& a){ return way(a); });
        streams[id] = make_shared<fake_stream>();
        streams[id]->video = video;
    }
    size_t pass()
    {
        return watches.drop_changed(at(ms), streams, [this](const string& a){ return way(a); }, [this](const string& f){ return here(f); });
    }
    size_t run(int seconds)
    {
        size_t dropped = 0;
        for(int i = 0; i < seconds; ++i, ms += 1000)
            dropped += pass();
        return dropped;
    }
};
}

void test_r_network_watch::test_only_the_cameras_whose_address_went_are_dropped()
{
    // Two cameras over Wi-Fi, one over a cable of its own. The Wi-Fi gets a new address.
    fake_keeper k;
    k.own = {"192.168.1.5", "10.0.0.1"};
    k.ways = {{"192.168.1.20", "192.168.1.5"}, {"192.168.1.21", "192.168.1.5"}, {"10.0.0.20", "10.0.0.1"}};
    k.start("a", "192.168.1.20");
    k.start("b", "192.168.1.21");
    k.start("c", "10.0.0.20");
    RTF_ASSERT_EQUAL(k.run(10), (size_t)0);

    k.own = {"192.168.1.9", "10.0.0.1"};
    k.ways["192.168.1.20"] = k.ways["192.168.1.21"] = "192.168.1.9";
    RTF_ASSERT_EQUAL(k.run(3), (size_t)0);          // seen, held 1 s, held 2 s
    RTF_ASSERT_EQUAL(k.run(1), (size_t)2);          // held 3 s
    RTF_ASSERT_EQUAL(k.run(10), (size_t)0);         // once
    RTF_ASSERT_EQUAL(k.streams["a"]->drops, 1);
    RTF_ASSERT_EQUAL(k.streams["b"]->drops, 1);
    RTF_ASSERT_EQUAL(k.streams["c"]->drops, 0);
}

void test_r_network_watch::test_an_address_that_was_gone_counts_once_it_has_held()
{
    // Gone for a second and back: nothing. Gone for longer: the session is made again.
    fake_keeper k;
    k.own = {"192.168.1.5"};
    k.ways["192.168.1.20"] = "192.168.1.5";
    k.start("a", "192.168.1.20");
    RTF_ASSERT_EQUAL(k.run(3), (size_t)0);

    k.own.clear();
    k.ways["192.168.1.20"] = "";
    RTF_ASSERT_EQUAL(k.run(1), (size_t)0);
    k.own = {"192.168.1.5"};
    k.ways["192.168.1.20"] = "192.168.1.5";
    RTF_ASSERT_EQUAL(k.run(10), (size_t)0);

    k.own.clear();
    k.ways["192.168.1.20"] = "";
    RTF_ASSERT_EQUAL(k.run(3), (size_t)0);
    RTF_ASSERT_EQUAL(k.run(1), (size_t)1);
}

void test_r_network_watch::test_a_vpn_or_a_second_adapter_ends_no_recording()
{
    fake_keeper k;
    k.own = {"192.168.1.5"};
    k.ways["192.168.1.20"] = "192.168.1.5";
    k.start("a", "192.168.1.20");
    RTF_ASSERT_EQUAL(k.run(3), (size_t)0);

    // A VPN takes over the way to the camera, and goes away again.
    k.own.insert("10.8.0.6");
    k.ways["192.168.1.20"] = "10.8.0.6";
    RTF_ASSERT_EQUAL(k.run(60), (size_t)0);
    k.own.erase("10.8.0.6");
    k.ways["192.168.1.20"] = "192.168.1.5";
    RTF_ASSERT_EQUAL(k.run(10), (size_t)0);

    // A cable next to the Wi-Fi: the recording goes on over the Wi-Fi, until that goes.
    k.own.insert("192.168.1.9");
    k.ways["192.168.1.20"] = "192.168.1.9";
    RTF_ASSERT_EQUAL(k.run(60), (size_t)0);
    k.own.erase("192.168.1.5");
    RTF_ASSERT_EQUAL(k.run(3), (size_t)0);
    RTF_ASSERT_EQUAL(k.run(1), (size_t)1);
}

void test_r_network_watch::test_a_camera_behind_a_vpn()
{
    // The VPN gets a new address: the old one is gone, and the camera's session with it.
    fake_keeper k;
    k.own = {"192.168.1.5", "10.8.0.6"};
    k.ways["10.20.0.20"] = "10.8.0.6";
    k.start("a", "10.20.0.20");
    RTF_ASSERT_EQUAL(k.run(3), (size_t)0);
    k.own = {"192.168.1.5", "10.8.0.7"};
    k.ways["10.20.0.20"] = "10.8.0.7";
    RTF_ASSERT_EQUAL(k.run(4), (size_t)1);
}

void test_r_network_watch::test_a_change_right_after_the_start_counts()
{
    // Between two checks a stream is made, and its address goes before the next one.
    fake_keeper k;
    k.own = {"192.168.1.5"};
    k.ways["192.168.1.20"] = "192.168.1.5";
    k.start("a", "192.168.1.20");
    k.pass();
    k.ms += 200;
    k.start("a", "192.168.1.20");
    k.own = {"192.168.1.9"};
    k.ways["192.168.1.20"] = "192.168.1.9";
    k.ms += 800;
    RTF_ASSERT_EQUAL(k.run(6), (size_t)1);

    // The stream made after that starts from the new address, whatever the one before it had pending.
    k.start("a", "192.168.1.20");
    RTF_ASSERT_EQUAL(k.run(10), (size_t)0);

    // While it has no stream, its address changes once more: nothing to end, and the next stream starts from that one.
    k.streams.erase("a");
    k.own = {"192.168.1.7"};
    k.ways["192.168.1.20"] = "192.168.1.7";
    RTF_ASSERT_EQUAL(k.run(5), (size_t)0);
    k.start("a", "192.168.1.20");
    RTF_ASSERT_EQUAL(k.run(10), (size_t)0);
}

void test_r_network_watch::test_without_video_any_other_way_counts()
{
    // Made while a VPN had the way, and no video came: it has nothing to lose, and is made again once the VPN is off.
    fake_keeper k;
    k.own = {"192.168.1.5", "10.8.0.6"};
    k.ways["192.168.1.20"] = "10.8.0.6";
    k.start("a", "192.168.1.20", false);
    RTF_ASSERT_EQUAL(k.run(5), (size_t)0);
    k.ways["192.168.1.20"] = "192.168.1.5";         // the VPN's address may stay for a while
    RTF_ASSERT_EQUAL(k.run(3), (size_t)0);
    RTF_ASSERT_EQUAL(k.run(1), (size_t)1);

    // Its video comes while the change is held: it's a recording now, and its address is still here.
    k.start("a", "192.168.1.20", false);
    RTF_ASSERT_EQUAL(k.run(3), (size_t)0);
    k.ways["192.168.1.20"] = "10.8.0.6";
    RTF_ASSERT_EQUAL(k.run(2), (size_t)0);
    k.streams["a"]->video = true;
    RTF_ASSERT_EQUAL(k.run(10), (size_t)0);
}

void test_r_network_watch::test_a_way_that_came_after_the_start()
{
    // No way there as the stream was made, and up a moment later: video comes, and nothing is ended for it.
    fake_keeper k;
    k.start("a", "192.168.1.20");
    k.own = {"192.168.1.5"};
    k.ways["192.168.1.20"] = "192.168.1.5";
    RTF_ASSERT_EQUAL(k.run(10), (size_t)0);
    // From there on its address counts.
    k.own = {"192.168.1.9"};
    k.ways["192.168.1.20"] = "192.168.1.9";
    RTF_ASSERT_EQUAL(k.run(4), (size_t)1);
}

void test_r_network_watch::test_a_camera_known_only_by_name()
{
    // Which address its session uses isn't known: it's left alone while one of those it may use is here.
    fake_keeper k;
    k.own = {"192.168.1.5", "192.168.1.9"};
    k.ways[""] = "192.168.1.5,192.168.1.9";
    k.start("a", "");
    k.start("b", "", false);
    RTF_ASSERT_EQUAL(k.run(3), (size_t)0);
    // One more, then one less.
    k.own.insert("172.16.0.2");
    k.ways[""] = "172.16.0.2,192.168.1.5,192.168.1.9";
    RTF_ASSERT_EQUAL(k.run(10), (size_t)1);         // only the one without video
    RTF_ASSERT_EQUAL(k.streams["b"]->drops, 1);
    k.streams.erase("b");
    k.own.erase("192.168.1.5");
    k.ways[""] = "172.16.0.2,192.168.1.9";
    RTF_ASSERT_EQUAL(k.run(10), (size_t)0);
    // None left of those it started with.
    k.own.erase("192.168.1.9");
    k.ways[""] = "172.16.0.2";
    RTF_ASSERT_EQUAL(k.run(4), (size_t)1);
}

void test_r_network_watch::test_ways_are_looked_up_once_for_each_check()
{
    // The keeper's loop wakes for every command: ten passes within a second look up each way once, and cameras at the same
    // address (or all those known only by name) share it.
    fake_keeper k;
    k.own = {"192.168.1.5"};
    k.ways = {{"192.168.1.20", "192.168.1.5"}, {"", "192.168.1.5"}};
    k.start("a", "192.168.1.20");
    k.start("b", "");
    k.start("c", "");
    k.looked = 0;
    for(; k.ms < 1000; k.ms += 100)
        k.pass();
    RTF_ASSERT_EQUAL(k.looked, 2);
    k.pass();
    RTF_ASSERT_EQUAL(k.looked, 4);
}

void test_r_network_watch::test_the_address_a_stream_comes_from()
{
    auto camera = [](const char* url, const char* ipv4){
        r_disco::r_camera c;
        if(url)
            c.rtsp_url.set_value(url);
        if(ipv4)
            c.ipv4.set_value(ipv4);
        return c;
    };
    RTF_ASSERT_EQUAL(stream_address(camera("rtsp://192.168.1.20:554/h264", "192.168.1.30")), string("192.168.1.20"));
    RTF_ASSERT_EQUAL(stream_address(camera("rtsp://192.168.1.20", nullptr)), string("192.168.1.20"));
    RTF_ASSERT_EQUAL(stream_address(camera("rtsp://192.168.1.20?channel=1", nullptr)), string("192.168.1.20"));
    // A login with an '@' and another address in it.
    RTF_ASSERT_EQUAL(stream_address(camera("rtsp://me:p@10.0.0.1:x@192.168.1.20/live", nullptr)), string("192.168.1.20"));
    // A name, IPv6, or no URL: the stored address, when there is one.
    RTF_ASSERT_EQUAL(stream_address(camera("rtsp://camera.local:554/live", "192.168.1.30")), string("192.168.1.30"));
    RTF_ASSERT_EQUAL(stream_address(camera("rtsp://[fe80::1]:554/live", "192.168.1.30")), string("192.168.1.30"));
    RTF_ASSERT_EQUAL(stream_address(camera(nullptr, "192.168.1.30")), string("192.168.1.30"));
    RTF_ASSERT(stream_address(camera("rtsp://camera.local/live", nullptr)).empty());
    RTF_ASSERT(stream_address(camera("rtsp://camera.local/live", "camera.local")).empty());
    RTF_ASSERT(stream_address(camera("not a url", nullptr)).empty());
    RTF_ASSERT(stream_address(camera(nullptr, nullptr)).empty());

    // Not an address for the route lookup.
    RTF_ASSERT(stream_address(camera("rtsp://192.168.001.020/live", nullptr)).empty());
    RTF_ASSERT_EQUAL(stream_address(camera("rtsp://192.168.001.020/live", "192.168.1.20")), string("192.168.1.20"));

    // A camera on this computer is reached without the network.
    RTF_ASSERT(way_to("127.0.0.1").empty());
    // With no address to look up: what this computer has now, each of them its own.
    auto all = way_to("");
    RTF_ASSERT(all.empty() == r_utils::r_networking::r_network_signature().empty());
    if(!all.empty())
        for(auto& ip : r_utils::r_string_utils::split(all, ','))
            RTF_ASSERT(any_still_here(ip));
    RTF_ASSERT(any_still_here("127.0.0.1"));
    RTF_ASSERT(any_still_here("192.0.2.1,127.0.0.1"));
    RTF_ASSERT(!any_still_here("192.0.2.1"));       // an address for documentation (RFC 5737)
    RTF_ASSERT(!any_still_here(""));
}

void test_r_network_watch::test_vpn_and_vm_links_are_not_the_cameras_network()
{
    using r_utils::r_networking::r_adapter_info;
    using r_utils::r_networking::r_network_signature_of;
    auto adapter = [](const char* name, const char* ip, const char* mask){
        r_adapter_info a;
        a.name = name;
        a.ipv4_addr = ip;
        a.ipv4_netmask = mask;
        return a;
    };
    vector<r_adapter_info> lan = { adapter("en0", "192.168.68.87", "255.255.252.0") };
    auto base = r_network_signature_of(lan);
    RTF_ASSERT(base == "en0=192.168.68.87/255.255.252.0;");

    // A Mac with Tailscale and a running VM: its signature is the LAN's alone.
    vector<r_adapter_info> busy = lan;
    busy.push_back(adapter("utun6", "100.107.210.6", "255.255.255.255"));
    busy.push_back(adapter("bridge100", "192.168.64.1", "255.255.255.0"));
    busy.push_back(adapter("tailscale0", "100.64.0.2", "255.192.0.0"));
    busy.push_back(adapter("wg0", "10.9.0.2", "255.255.255.0"));
    busy.push_back(adapter("tun0", "10.8.0.6", "255.255.255.0"));
    busy.push_back(adapter("ppp0", "10.7.0.2", "255.255.255.0"));
    busy.push_back(adapter("vEthernet (WSL)", "172.20.0.1", "255.255.240.0"));
    busy.push_back(adapter("Tailscale", "100.64.0.3", "255.192.0.0"));
    busy.push_back(adapter("Ethernet 2", "10.1.1.1", "255.255.255.255"));
    RTF_ASSERT(r_network_signature_of(busy) == base);

    // Each skipped name on its own, with an ordinary netmask, so the name is what keeps it out (not the /32 rule).
    for(auto name : {"utun3", "tun0", "tap1", "wg0", "tailscale0", "ppp0", "ipsec0", "gif0", "stf0", "awdl0", "llw0", "bridge100",
                     "Tailscale", "WireGuard Tunnel", "OpenVPN TAP-Windows6", "vEthernet (Default Switch)"})
    {
        vector<r_adapter_info> with = lan;
        with.push_back(adapter(name, "10.50.0.2", "255.255.255.0"));
        RTF_ASSERT(r_network_signature_of(with) == base);
    }

    // A real second interface is a change.
    vector<r_adapter_info> two = lan;
    two.push_back(adapter("en7", "192.168.1.9", "255.255.255.0"));
    RTF_ASSERT(r_network_signature_of(two) != base);
    // Wi-Fi to Ethernet too (a Windows name).
    RTF_ASSERT(r_network_signature_of({adapter("Wi-Fi", "192.168.1.5", "255.255.255.0")}) !=
               r_network_signature_of({adapter("Ethernet", "192.168.1.9", "255.255.255.0")}));
}
