#include "test_r_plugin_setup_routing.h"
#include "r_vss/r_system_plugin_host.h"
#include "plugin_host_dirs.h"
#include "r_vss/r_plugin_setup_request.h"
#include "r_vss/r_frame_feeds.h"
#include "r_http/r_http_exception.h"
#include "r_utils/r_logger.h"
#include "r_utils/3rdparty/json/json.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

// A plugin's setup changes, routed by the host (change_plugin_setup, plugin_action) to a real plugin (the frames test
// plugin, which notes each JSON action it is given), and the /system_plugin_setup routes.

using namespace r_vss;
using namespace r_http;
using namespace r_utils;
using namespace std;
namespace fs = std::filesystem;
using json = nlohmann::json;

REGISTER_TEST_FIXTURE(test_r_plugin_setup_routing);

namespace
{

const string PLUGIN_GUID = "com.revere.test.frames";

const string SETUP = R"J({
  "settings": [
    {"id": "broker", "scope": "plugin", "type": "text", "format": "url", "name": "Broker address", "max": 300, "remote": false},
    {"id": "password", "scope": "plugin", "type": "secret", "name": "Password", "max": 40, "remote": false},
    {"id": "prefix", "scope": "plugin", "type": "text", "name": "Topic prefix", "max": 10, "pattern": "[a-z/]*"},
    {"id": "mode", "scope": "camera", "type": "choice", "name": "Apple Home", "options": "state"}
  ],
  "actions": [
    {"id": "test", "scope": "plugin", "name": "Send a test message"},
    {"id": "unpair", "scope": "camera", "name": "Remove from Apple Home", "danger": true}
  ]
})J";

const string STATE = R"J({"v":2,"cameras":{"cam1":{"values":{"mode":"live"},"options":{"mode":[{"value":"live","name":"Live"},{"value":"off","name":"Off"}]}}}})J";

vector<string> _lines(const string& path)
{
    ifstream f(path);
    vector<string> out;
    string l;
    while(getline(f, l))
        out.push_back(l);
    return out;
}

string _name()
{
    return fs::path(TEST_FRAMES_PLUGIN).stem().string();
}

string _plugin_path(const string& top, const char* plugin)
{
    return (fs::path(top) / "system_plugins" / fs::path(plugin).filename()).string();
}

void _manifest(const string& top, const char* plugin, const string& extra)
{
    ofstream(plugin_manifest_path(_plugin_path(top, plugin))) << "{\"format\":1" << extra << "}";
}

void _with_setup(const string& top, const string& api = "1.0", const string& setup = SETUP)
{
    _manifest(top, TEST_FRAMES_PLUGIN, ",\"setup_api\":\"" + api + "\",\"setup\":" + setup);
}

// The JSON actions the frames plugin was given, in order.
vector<string> _given(const string& top)
{
    vector<string> out;
    for(const auto& l : _lines(top + "/frames.txt"))
        if(l.rfind("json action ", 0) == 0)
            out.push_back(l.substr(12));
    return out;
}

// Past the rate window, so the next change counts from none (each call that reaches the check counts, refused or not).
void _next_window()
{
    this_thread::sleep_for(chrono::milliseconds(r_system_plugin_host::SETUP_CHANGE_WINDOW_MS + 50));
}

// A host with the frames plugin given its functions, its state set, and revere's cameras cam1 and cam2.
struct running
{
    r_frame_feeds feeds;
    r_system_plugin_host host;
    explicit running(const string& top, const string& state = STATE) : host(top, test_plugin_dirs(top), false)
    {
        host.set_camera_lookup([](const string& id) { return id == "cam1" || id == "cam2"; });
        host.set_frame_source(&feeds, [](const string&) { return false; });
        if(!state.empty())
            host.run_plugin_action(_name(), "state:" + state);
    }
};

}

void test_r_plugin_setup_routing::setup()
{
    _top = (fs::temp_directory_path() / ("r_vss_plugin_setup_" + to_string(random_device()()))).string();
    fs::create_directories(fs::path(_top) / "system_plugins");
    fs::copy_file(TEST_FRAMES_PLUGIN, _plugin_path(_top, TEST_FRAMES_PLUGIN));
}

void test_r_plugin_setup_routing::teardown()
{
    r_logger::clear_log_callback();
    error_code ec;
    fs::remove_all(_top, ec);
}

void test_r_plugin_setup_routing::test_a_change_from_this_recorder_is_checked_and_queued()
{
    _with_setup(_top);
    running r(_top);

    auto c = r.host.change_plugin_setup(_name(), R"({"set":"prefix","value":"home/cameras"})", false);
    RTF_ASSERT(!c.queued);   // over the max of 10
    RTF_ASSERT_EQUAL(c.status, 400);

    c = r.host.change_plugin_setup(_name(), R"({"set":"prefix","value":"home"})", false);
    RTF_ASSERT(c.queued);
    RTF_ASSERT_EQUAL(c.status, 200);
    RTF_ASSERT(c.error.empty());
    // Queued for the UI's thread, not given yet.
    RTF_ASSERT(_given(_top).empty());
    RTF_ASSERT_EQUAL(r.host.run_queued_plugin_actions(), (size_t)1);
    auto g = _given(_top);
    RTF_ASSERT_EQUAL(g.size(), (size_t)1);
    RTF_ASSERT_EQUAL(g[0], string(R"({"from":"local","set":"prefix","value":"home"})"));

    // A recorder-only setting may be changed here; a camera's setting to one of its state's options; an action.
    RTF_ASSERT(r.host.change_plugin_setup(_name(), R"({"set":"broker","value":"mqtt://10.0.0.2"})", false).queued);
    RTF_ASSERT(r.host.change_plugin_setup(_name(), R"({"set":"mode","camera":"cam1","value":"off"})", false).queued);
    RTF_ASSERT(r.host.change_plugin_setup(_name(), R"({"do":"unpair","camera":"cam2"})", false).queued);
    RTF_ASSERT_EQUAL(r.host.run_queued_plugin_actions(), (size_t)3);
    g = _given(_top);
    RTF_ASSERT_EQUAL(g.size(), (size_t)4);
    RTF_ASSERT_EQUAL(g[1], string(R"({"from":"local","set":"broker","value":"mqtt://10.0.0.2"})"));
    RTF_ASSERT_EQUAL(g[2], string(R"({"camera":"cam1","from":"local","set":"mode","value":"off"})"));
    RTF_ASSERT_EQUAL(g[3], string(R"({"camera":"cam2","do":"unpair","from":"local"})"));
}

void test_r_plugin_setup_routing::test_a_change_from_the_cloud_says_so_and_keeps_to_remote()
{
    _with_setup(_top);
    running r(_top);

    // Through the host API's plugin_action: "from" is "remote", whatever the caller said.
    RTF_ASSERT_EQUAL(r.host.plugin_action(PLUGIN_GUID, R"({"set":"prefix","value":"a","from":"local"})"), string("{\"ok\":true}"));
    RTF_ASSERT_EQUAL(r.host.plugin_action(PLUGIN_GUID, R"({"set":"mode","camera":"cam1","value":"live"})"), string("{\"ok\":true}"));
    // A recorder-only setting isn't changed from the cloud, and its answer says why.
    RTF_ASSERT_EQUAL(r.host.plugin_action(PLUGIN_GUID, R"({"set":"broker","value":"mqtt://evil"})"),
                     string(R"({"error":"Broker address is changed on the recorder only","ok":false})"));
    RTF_ASSERT_EQUAL(r.host.plugin_action(PLUGIN_GUID, R"({"set":"password","value":"x"})"),
                     string(R"({"error":"Password is changed on the recorder only","ok":false})"));
    // A camera revere doesn't have.
    RTF_ASSERT_EQUAL(r.host.plugin_action(PLUGIN_GUID, R"({"do":"unpair","camera":"cam9"})"),
                     string(R"({"error":"revere has no such camera","ok":false})"));
    // The same through change_plugin_setup with from_cloud.
    _next_window();
    auto c = r.host.change_plugin_setup(_name(), R"({"set":"broker","value":"mqtt://evil"})", true);
    RTF_ASSERT(!c.queued);
    RTF_ASSERT_EQUAL(c.status, 400);

    RTF_ASSERT_EQUAL(r.host.run_queued_plugin_actions(), (size_t)2);
    auto g = _given(_top);
    RTF_ASSERT_EQUAL(g.size(), (size_t)2);
    RTF_ASSERT_EQUAL(g[0], string(R"({"from":"remote","set":"prefix","value":"a"})"));
    RTF_ASSERT_EQUAL(g[1], string(R"({"camera":"cam1","from":"remote","set":"mode","value":"live"})"));
}

void test_r_plugin_setup_routing::test_what_a_change_is_refused_for()
{
    fs::copy_file(TEST_ACTION_PLUGIN, _plugin_path(_top, TEST_ACTION_PLUGIN));
    _with_setup(_top);
    running r(_top);
    const auto action_plugin = fs::path(TEST_ACTION_PLUGIN).stem().string();

    auto refused = [&](const string& name, const string& change, int status) {
        auto c = r.host.change_plugin_setup(name, change, false);
        return !c.queued && c.status == status && !c.error.empty();
    };
    // No such plugin; one that declares no setup.
    RTF_ASSERT(refused("nobody", R"({"do":"test"})", 404));
    RTF_ASSERT(refused(action_plugin, R"({"do":"test"})", 404));
    // What the check refuses: not JSON, nothing it declares, an option not in the state, a camera it doesn't have, a
    // "from" (the host says where it came from, not the caller).
    RTF_ASSERT(refused(_name(), "nope", 400));
    RTF_ASSERT(refused(_name(), R"({"set":"volume","value":1})", 400));
    RTF_ASSERT(refused(_name(), R"({"set":"mode","camera":"cam1","value":"record"})", 400));
    RTF_ASSERT(refused(_name(), R"({"set":"mode","camera":"cam9","value":"live"})", 400));
    RTF_ASSERT(refused(_name(), R"({"set":"prefix","value":"a","from":"remote"})", 400));
    RTF_ASSERT_EQUAL(r.host.run_queued_plugin_actions(), (size_t)0);

    // Off: nothing is queued for it.
    _next_window();
    r.host.set_plugin_enabled(_name(), false);
    RTF_ASSERT(refused(_name(), R"({"do":"test"})", 409));
    RTF_ASSERT_EQUAL(r.host.plugin_action(PLUGIN_GUID, R"({"do":"test"})"), string(R"({"error":"the plugin is off","ok":false})"));
    r.host.set_plugin_enabled(_name(), true);
    RTF_ASSERT(r.host.change_plugin_setup(_name(), R"({"do":"test"})", false).queued);
    RTF_ASSERT_EQUAL(r.host.run_queued_plugin_actions(), (size_t)1);
}

void test_r_plugin_setup_routing::test_older_actions_still_pass()
{
    fs::copy_file(TEST_ACTION_PLUGIN, _plugin_path(_top, TEST_ACTION_PLUGIN));
    _with_setup(_top);
    running r(_top);
    // To a plugin that declares a setup, an action that isn't a setup change passes as before (the cloud's older shape).
    RTF_ASSERT_EQUAL(r.host.plugin_action(PLUGIN_GUID, R"({"action":"set_mode","camera":"c1","mode":"live"})"), string("{\"ok\":true}"));
    // To one that declares none, a setup change passes as before too: there's nothing to check it against.
    RTF_ASSERT_EQUAL(r.host.plugin_action("com.revere.test.action", R"({"set":"anything","value":"x"})"), string("{\"ok\":true}"));
    RTF_ASSERT_EQUAL(r.host.run_queued_plugin_actions(), (size_t)2);
    auto g = _given(_top);
    RTF_ASSERT_EQUAL(g.size(), (size_t)1);
    RTF_ASSERT_EQUAL(g[0], string(R"({"action":"set_mode","camera":"c1","from":"remote","mode":"live"})"));
    auto a = _lines(_top + "/actions.txt");
    RTF_ASSERT_EQUAL(a.size(), (size_t)1);
    RTF_ASSERT_EQUAL(a[0], string(R"({"from":"remote","set":"anything","value":"x"})"));
}

void test_r_plugin_setup_routing::test_changes_are_rate_limited()
{
    _with_setup(_top);
    running r(_top);
    const string change = R"({"do":"test"})";
    for(size_t i = 0; i < r_system_plugin_host::SETUP_CHANGES_PER_WINDOW; ++i)
        RTF_ASSERT(r.host.change_plugin_setup(_name(), change, false).queued);
    auto c = r.host.change_plugin_setup(_name(), change, false);
    RTF_ASSERT(!c.queued);
    RTF_ASSERT_EQUAL(c.status, 429);
    // The cloud's are counted apart: this recorder being over its rate doesn't get the cloud's refused, and the cloud
    // then going over its own doesn't either way.
    for(size_t i = 0; i < r_system_plugin_host::SETUP_CHANGES_PER_WINDOW; ++i)
        RTF_ASSERT_EQUAL(r.host.plugin_action(PLUGIN_GUID, change), string("{\"ok\":true}"));
    RTF_ASSERT_EQUAL(r.host.plugin_action(PLUGIN_GUID, change), string(R"({"error":"too many changes at once; try again in a moment","ok":false})"));
    RTF_ASSERT_EQUAL(r.host.change_plugin_setup(_name(), change, false).status, 429);
    RTF_ASSERT_EQUAL(r.host.run_queued_plugin_actions(), 2 * r_system_plugin_host::SETUP_CHANGES_PER_WINDOW);
    // Once the window has passed, it takes changes again.
    _next_window();
    RTF_ASSERT(r.host.change_plugin_setup(_name(), change, false).queued);
    RTF_ASSERT_EQUAL(r.host.plugin_action(PLUGIN_GUID, change), string("{\"ok\":true}"));
}

void test_r_plugin_setup_routing::test_refused_changes_count_toward_the_rate()
{
    _with_setup(_top);
    running r(_top);
    // A change the check refuses still counts: a loop of bad changes is slowed like any other.
    const string bad = R"({"set":"volume","value":1})";
    for(size_t i = 0; i < r_system_plugin_host::SETUP_CHANGES_PER_WINDOW; ++i)
        RTF_ASSERT_EQUAL(r.host.change_plugin_setup(_name(), bad, false).status, 400);
    RTF_ASSERT_EQUAL(r.host.change_plugin_setup(_name(), bad, false).status, 429);
    // And a good one after them waits for the window too.
    RTF_ASSERT_EQUAL(r.host.change_plugin_setup(_name(), R"({"do":"test"})", false).status, 429);
    RTF_ASSERT_EQUAL(r.host.run_queued_plugin_actions(), (size_t)0);
    _next_window();
    RTF_ASSERT(r.host.change_plugin_setup(_name(), R"({"do":"test"})", false).queued);
}

void test_r_plugin_setup_routing::test_no_value_reaches_the_log()
{
    fs::copy_file(TEST_ACTION_PLUGIN, _plugin_path(_top, TEST_ACTION_PLUGIN));
    _with_setup(_top);
    mutex lock;
    vector<string> logged;
    r_logger::set_log_callback([&](r_logger::LOG_LEVEL, const string& msg) {
        lock_guard<mutex> g(lock);
        logged.push_back(msg);
    });
    running r(_top);
    const string secret = "pw-4f1c9e2a-never-logged";

    // Set and run here; refused from the cloud; refused by its pattern; an older action, and an undeclared plugin's
    // setup change: each with the value in it.
    RTF_ASSERT(r.host.change_plugin_setup(_name(), R"({"set":"password","value":")" + secret + R"("})", false).queued);
    RTF_ASSERT(!r.host.change_plugin_setup(_name(), R"({"set":"password","value":")" + secret + R"("})", true).queued);
    RTF_ASSERT(!r.host.change_plugin_setup(_name(), R"({"set":"prefix","value":")" + secret + R"("})", false).queued);
    RTF_ASSERT(r.host.plugin_action(PLUGIN_GUID, R"({"action":"set_mode","camera":"c1","mode":")" + secret + R"("})") == "{\"ok\":true}");
    RTF_ASSERT(r.host.plugin_action("com.revere.test.action", R"({"set":"password","value":")" + secret + R"("})") == "{\"ok\":true}");
    RTF_ASSERT_EQUAL(r.host.run_queued_plugin_actions(), (size_t)3);
    RTF_ASSERT_EQUAL(_given(_top).size(), (size_t)2);
    RTF_ASSERT(_given(_top)[0].find(secret) != string::npos);   // the plugin was given it

    r_logger::clear_log_callback();
    lock_guard<mutex> g(lock);
    bool queued_line = false, ran_line = false;
    for(const auto& l : logged)
    {
        RTF_ASSERT(l.find(secret) == string::npos);
        queued_line = queued_line || l.find("queued setup change set password from this recorder") != string::npos;
        ran_line = ran_line || l.find("action set password from local") != string::npos;
    }
    // What is logged: the kind and the id.
    RTF_ASSERT(queued_line);
    RTF_ASSERT(ran_line);
}

void test_r_plugin_setup_routing::test_a_malformed_setup_is_not_loaded()
{
    auto loaded = [&]() {
        r_system_plugin_host host(_top, test_plugin_dirs(_top), false);
        auto l = host.get_loaded_plugins();
        auto skipped = host.get_skipped_plugins();
        bool malformed = any_of(skipped.begin(), skipped.end(), [](const r_skipped_system_plugin& s) {
            return s.name == _name() && s.check.status == r_plugin_check::malformed;
        });
        return make_pair(find(l.begin(), l.end(), _name()) != l.end(), malformed);
    };
    // A setup without its setup_api; a setup_api without its setup; a setup the parser refuses.
    _manifest(_top, TEST_FRAMES_PLUGIN, R"(,"setup":{"actions":[]})");
    RTF_ASSERT((loaded() == make_pair(false, true)));
    _manifest(_top, TEST_FRAMES_PLUGIN, R"(,"setup_api":"1.0")");
    RTF_ASSERT((loaded() == make_pair(false, true)));
    _manifest(_top, TEST_FRAMES_PLUGIN, R"(,"setup_api":"1.0","setup":{"actions":[{"id":"Test"}]})");
    RTF_ASSERT((loaded() == make_pair(false, true)));
    // No setup at all, or a manifest that isn't JSON: loaded, with none.
    _manifest(_top, TEST_FRAMES_PLUGIN, "");
    RTF_ASSERT((loaded() == make_pair(true, false)));
    ofstream(plugin_manifest_path(_plugin_path(_top, TEST_FRAMES_PLUGIN))) << "not json";
    RTF_ASSERT((loaded() == make_pair(true, false)));
    _with_setup(_top);
    RTF_ASSERT((loaded() == make_pair(true, false)));
}

void test_r_plugin_setup_routing::test_get_plugin_setup()
{
    fs::copy_file(TEST_ACTION_PLUGIN, _plugin_path(_top, TEST_ACTION_PLUGIN));
    _with_setup(_top);
    running r(_top, "");
    RTF_ASSERT(r.host.get_plugin_setup("nobody").empty());
    RTF_ASSERT(r.host.get_plugin_setup(fs::path(TEST_ACTION_PLUGIN).stem().string()).empty());

    auto j = json::parse(r.host.get_plugin_setup(_name()));
    RTF_ASSERT_EQUAL(j["name"].get<string>(), _name());
    RTF_ASSERT_EQUAL(j["setup_api"].get<string>(), string("1.0"));
    RTF_ASSERT(j["understood"].get<bool>());
    RTF_ASSERT(j["setup"] == json::parse(SETUP));
    RTF_ASSERT(j["state"].is_null());

    r.host.run_plugin_action(_name(), "state:" + STATE);
    j = json::parse(r.host.get_plugin_setup(_name()));
    RTF_ASSERT(j["state"] == json::parse(STATE));
}

void test_r_plugin_setup_routing::test_another_setup_major_is_kept_but_changes_are_refused()
{
    _with_setup(_top, "2.0", R"({"widgets":[{"id":"x"}]})");
    running r(_top);
    auto j = json::parse(r.host.get_plugin_setup(_name()));
    RTF_ASSERT_EQUAL(j["setup_api"].get<string>(), string("2.0"));
    RTF_ASSERT(!j["understood"].get<bool>());
    RTF_ASSERT(j["setup"] == json::parse(R"({"widgets":[{"id":"x"}]})"));
    auto c = r.host.change_plugin_setup(_name(), R"({"do":"test"})", false);
    RTF_ASSERT(!c.queued);
    RTF_ASSERT_EQUAL(c.status, 400);
    RTF_ASSERT(c.error.find("update revere") != string::npos);
    // From the cloud too, even a shape it would once have passed on.
    RTF_ASSERT(r.host.plugin_action(PLUGIN_GUID, R"({"set":"x","value":1})").find("\"ok\":false") != string::npos);
    RTF_ASSERT_EQUAL(r.host.run_queued_plugin_actions(), (size_t)0);
}

namespace
{

const string TOKEN = string(64, 'c');

class fake_socket : public r_socket_base
{
public:
    explicit fake_socket(const string& bytes) : _bytes(bytes) {}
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
    string get_peer_ip() const override { return "127.0.0.1"; }

private:
    string _bytes;
    size_t _pos {0};
    bool _closed {false};
};

// The status the route answers, or the status of what it throws, with the body it sent.
pair<int, json> _call(bool post, const string& target, const string& body, r_ws_auth& auth, const plugin_setup_host& host, const string& token = TOKEN)
{
    string raw = string(post ? "POST " : "GET ") + target + " HTTP/1.1\r\nHost: localhost\r\n";
    if(!token.empty())
        raw += "Authorization: Bearer " + token + "\r\n";
    if(post)
        raw += "Content-Type: application/json\r\nContent-Length: " + to_string(body.size()) + "\r\n";
    raw += "\r\n" + body;
    fake_socket sok(raw);
    r_server_request request;
    request.read_request(sok);
    try
    {
        auto response = post ? post_system_plugin_setup(request, auth, host) : get_system_plugin_setup(request, auth, host);
        return {(int)response.get_status_code(), json::parse(response.get_body_as_string(), nullptr, false)};
    }
    catch(const r_http_exception& ex)
    {
        return {ex.get_status(), json()};
    }
}

}

void test_r_plugin_setup_routing::test_the_web_routes()
{
    _with_setup(_top);
    running r(_top);
    r_ws_auth auth;
    auth.set_local_token(TOKEN);
    plugin_setup_host host;
    host.setup = [&](const string& name) { return r.host.get_plugin_setup(name); };
    host.change = [&](const string& name, const string& change) { return r.host.change_plugin_setup(name, change, false); };

    // GET: the setup and state; no token, no name, no such plugin.
    auto got = _call(false, "/system_plugin_setup?name=" + _name(), "", auth, host);
    RTF_ASSERT_EQUAL(got.first, 200);
    RTF_ASSERT(got.second["setup"] == json::parse(SETUP));
    RTF_ASSERT(got.second["state"] == json::parse(STATE));
    RTF_ASSERT_EQUAL(_call(false, "/system_plugin_setup?name=" + _name(), "", auth, host, "").first, 401);
    RTF_ASSERT_EQUAL(_call(false, "/system_plugin_setup?name=" + _name(), "", auth, host, string(64, 'd')).first, 401);
    RTF_ASSERT_EQUAL(_call(false, "/system_plugin_setup", "", auth, host).first, 400);
    RTF_ASSERT_EQUAL(_call(false, "/system_plugin_setup?name=nobody", "", auth, host).first, 404);

    // POST: from this recorder, so a recorder-only setting may be changed.
    auto post = [&](const json& body, const string& token = TOKEN) { return _call(true, "/system_plugin_setup", body.dump(), auth, host, token); };
    got = post(json{{"name", _name()}, {"change", json{{"set", "broker"}, {"value", "mqtt://10.0.0.3"}}}});
    RTF_ASSERT_EQUAL(got.first, 200);
    RTF_ASSERT(got.second == (json{{"name", _name()}, {"queued", true}}));
    RTF_ASSERT_EQUAL(r.host.run_queued_plugin_actions(), (size_t)1);
    RTF_ASSERT_EQUAL(_given(_top).back(), string(R"({"from":"local","set":"broker","value":"mqtt://10.0.0.3"})"));

    RTF_ASSERT_EQUAL(post(json{{"name", _name()}, {"change", json{{"do", "test"}}}}, "").first, 401);
    RTF_ASSERT_EQUAL(post(json{{"name", _name()}}).first, 400);
    got = post(json{{"name", _name()}, {"change", "{\"do\":\"test\"}"}});   // a string, not an object
    RTF_ASSERT_EQUAL(got.first, 400);
    RTF_ASSERT_EQUAL(got.second["error"].get<string>(), string("Expected {\"name\": ..., \"change\": {...}}."));
    RTF_ASSERT_EQUAL(_call(true, "/system_plugin_setup", "not json", auth, host).first, 400);
    got = post(json{{"name", _name()}, {"change", json{{"set", "nothing"}, {"value", 1}}}});
    RTF_ASSERT_EQUAL(got.first, 400);
    RTF_ASSERT(got.second["error"].is_string());
    RTF_ASSERT_EQUAL(post(json{{"name", "nobody"}, {"change", json{{"do", "test"}}}}).first, 404);
    r.host.set_plugin_enabled(_name(), false);
    RTF_ASSERT_EQUAL(post(json{{"name", _name()}, {"change", json{{"do", "test"}}}}).first, 409);
    r.host.set_plugin_enabled(_name(), true);
    // Over the rate: 429.
    _next_window();
    vector<int> codes;
    for(size_t i = 0; i <= r_system_plugin_host::SETUP_CHANGES_PER_WINDOW; ++i)
        codes.push_back(post(json{{"name", _name()}, {"change", json{{"do", "test"}}}}).first);
    RTF_ASSERT_EQUAL(codes.back(), 429);
    RTF_ASSERT_EQUAL(count(codes.begin(), codes.end(), 200), (long)r_system_plugin_host::SETUP_CHANGES_PER_WINDOW);
    RTF_ASSERT_EQUAL(r.host.run_queued_plugin_actions(), r_system_plugin_host::SETUP_CHANGES_PER_WINDOW);
}
