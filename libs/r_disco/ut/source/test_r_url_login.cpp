#include "test_r_url_login.h"
#include "r_disco/r_url_login.h"

using namespace r_disco;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_url_login);

void test_r_url_login::test_the_login_comes_out()
{
    auto s = split_url_login("rtsp://admin:secret@10.0.0.5:554/Streaming/101?transport=tcp");
    RTF_ASSERT(s.had_login);
    RTF_ASSERT(s.url == "rtsp://10.0.0.5:554/Streaming/101?transport=tcp");
    RTF_ASSERT(s.username == "admin");
    RTF_ASSERT(s.password == "secret");

    // Up to a query with no path.
    s = split_url_login("rtsp://admin:secret@10.0.0.5?channel=1");
    RTF_ASSERT(s.url == "rtsp://10.0.0.5?channel=1");

    // A user with no password.
    s = split_url_login("rtsp://admin@10.0.0.5/s");
    RTF_ASSERT(s.had_login && s.username == "admin" && s.password.empty());
    RTF_ASSERT(s.url == "rtsp://10.0.0.5/s");
}

void test_r_url_login::test_a_url_without_a_login_is_unchanged()
{
    for(auto url : {"rtsp://10.0.0.5:554/stream1", "rtsp://10.0.0.5/live@main", "rtsp://10.0.0.5/s?user=a@b",
                    "10.0.0.5/stream1", "", "rtsp://"})
    {
        auto s = split_url_login(url);
        RTF_ASSERT(!s.had_login);
        RTF_ASSERT(s.url == url);
    }
}

void test_r_url_login::test_logins_are_decoded_and_kept_whole()
{
    // Percent-encoded, as the stream source decodes it.
    auto s = split_url_login("rtsp://ad%20min:p%40ss%3Aw@cam.local/s");
    RTF_ASSERT(s.username == "ad min");
    RTF_ASSERT(s.password == "p@ss:w");
    RTF_ASSERT(s.url == "rtsp://cam.local/s");

    // An '@' or ':' typed into the password as it is.
    s = split_url_login("rtsp://admin:p@ss:w@cam.local/s");
    RTF_ASSERT(s.username == "admin");
    RTF_ASSERT(s.password == "p@ss:w");
    RTF_ASSERT(s.url == "rtsp://cam.local/s");

    // A '%' that isn't an escape stays.
    s = split_url_login("rtsp://admin:100%zz@cam.local/s");
    RTF_ASSERT(s.password == "100%zz");
}

static r_camera camera(const string& url)
{
    r_camera c;
    c.id = "cam-1";
    c.rtsp_url.set_value(url);
    return c;
}

void test_r_url_login::test_a_camera_without_credentials_takes_the_urls()
{
    auto c = camera("rtsp://admin:secret@10.0.0.5/s");
    RTF_ASSERT(move_url_login(c));
    RTF_ASSERT(c.rtsp_url.value() == "rtsp://10.0.0.5/s");
    RTF_ASSERT(c.rtsp_username.value() == "admin");
    RTF_ASSERT(c.rtsp_password.value() == "secret");

    // Nothing to move the second time, or ever without a login.
    RTF_ASSERT(!move_url_login(c));
    auto plain = camera("rtsp://10.0.0.5/s");
    RTF_ASSERT(!move_url_login(plain));
    RTF_ASSERT(plain.rtsp_username.is_null());

    // An empty user name isn't one.
    auto empty = camera("rtsp://:secret@10.0.0.5/s");
    RTF_ASSERT(move_url_login(empty));
    RTF_ASSERT(empty.rtsp_url.value() == "rtsp://10.0.0.5/s");
    RTF_ASSERT(empty.rtsp_username.is_null() && empty.rtsp_password.is_null());
}

void test_r_url_login::test_an_onvif_camera_keeps_its_own()
{
    auto c = camera("rtsp://viewer:other@10.0.0.5/s");
    c.xaddrs.set_value("http://10.0.0.5/onvif/device_service");
    c.rtsp_username.set_value("admin");
    c.rtsp_password.set_value("secret");
    RTF_ASSERT(move_url_login(c));
    RTF_ASSERT(c.rtsp_url.value() == "rtsp://10.0.0.5/s");
    RTF_ASSERT(c.rtsp_username.value() == "admin");
    RTF_ASSERT(c.rtsp_password.value() == "secret");
}

void test_r_url_login::test_a_manual_camera_takes_the_urls()
{
    auto c = camera("rtsp://viewer:other@10.0.0.5/s");
    c.rtsp_username.set_value("admin");
    c.rtsp_password.set_value("secret");
    RTF_ASSERT(move_url_login(c));
    RTF_ASSERT(c.rtsp_url.value() == "rtsp://10.0.0.5/s");
    RTF_ASSERT(c.rtsp_username.value() == "viewer");
    RTF_ASSERT(c.rtsp_password.value() == "other");
}

void test_r_url_login::test_the_smaller_streams_url()
{
    // Its login is taken out too, and used when the main URL has none.
    auto c = camera("rtsp://10.0.0.5/main");
    c.sub_rtsp_url.set_value("rtsp://admin:secret@10.0.0.5/sub");
    RTF_ASSERT(move_url_login(c));
    RTF_ASSERT(c.rtsp_url.value() == "rtsp://10.0.0.5/main");
    RTF_ASSERT(c.sub_rtsp_url.value() == "rtsp://10.0.0.5/sub");
    RTF_ASSERT(c.rtsp_username.value() == "admin");

    // The main URL's comes first.
    auto both = camera("rtsp://main:one@10.0.0.5/main");
    both.sub_rtsp_url.set_value("rtsp://sub:two@10.0.0.5/sub");
    RTF_ASSERT(move_url_login(both));
    RTF_ASSERT(both.rtsp_username.value() == "main" && both.rtsp_password.value() == "one");
    RTF_ASSERT(both.sub_rtsp_url.value() == "rtsp://10.0.0.5/sub");
}

void test_r_url_login::test_the_host_a_url_names()
{
    struct { const char* url; const char* host; const char* moved; } cases[] = {
        {"rtsp://10.0.0.5:554/main", "10.0.0.5", "rtsp://10.0.0.9:554/main"},
        {"rtsp://10.0.0.5", "10.0.0.5", "rtsp://10.0.0.9"},
        {"rtsp://10.0.0.5?ip=10.0.0.5", "10.0.0.5", "rtsp://10.0.0.9?ip=10.0.0.5"},
        {"rtsp://admin:p@ss:word@10.0.0.5:8554/a@b:c", "10.0.0.5", "rtsp://admin:p@ss:word@10.0.0.9:8554/a@b:c"},
        {"rtsps://camera.local/live", "camera.local", "rtsps://10.0.0.9/live"},
        {"rtsp://[fe80::1]:554/main", "fe80::1", "rtsp://10.0.0.9:554/main"},
    };
    for(auto& c : cases)
    {
        RTF_ASSERT(url_host(c.url) == c.host);
        RTF_ASSERT(url_with_host(c.url, "10.0.0.9") == c.moved);
    }
    RTF_ASSERT(url_with_host("rtsp://10.0.0.5:554/main", "fe80::1") == "rtsp://[fe80::1]:554/main");
    // Nothing that names a host: nothing to change.
    for(const char* url : {"", "10.0.0.5/main", "rtsp://", "rtsp:///main", "rtsp://admin:pass@/main", "rtsp://[fe80::1/main"})
    {
        RTF_ASSERT(url_host(url).empty());
        RTF_ASSERT(url_with_host(url, "10.0.0.9") == url);
    }
}
