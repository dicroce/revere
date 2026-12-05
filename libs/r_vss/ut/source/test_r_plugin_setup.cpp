#include "test_r_plugin_setup.h"
#include "r_vss/r_plugin_setup.h"
#include "r_vss/r_plugin_manifest.h"
#include "r_utils/r_exception.h"
#include <set>
#include <string>

using namespace r_vss;
using namespace r_utils;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_plugin_setup);

// A declaration with one of everything.
static const string SETUP = R"J({
  "settings": [
    {"id": "broker", "scope": "plugin", "type": "text", "format": "url", "name": "Broker address", "max": 300, "remote": false},
    {"id": "password", "scope": "plugin", "type": "secret", "name": "Password", "max": 20, "remote": false},
    {"id": "prefix", "scope": "plugin", "type": "text", "name": "Topic prefix", "max": 10, "pattern": "[a-z/]*"},
    {"id": "snapshots", "scope": "plugin", "type": "switch", "name": "Send pictures"},
    {"id": "quality", "scope": "plugin", "type": "number", "name": "Quality", "min": 10, "max": 90, "step": 5},
    {"id": "lan_address", "scope": "plugin", "type": "choice", "name": "Network address", "options": "state"},
    {"id": "events", "scope": "plugin", "type": "choice", "name": "Events", "multiple": true, "max": 2,
     "options": [{"value": "all", "name": "Everything"}, {"value": "person", "name": "People"}, {"value": "car", "name": "Cars"}]},
    {"id": "mode", "scope": "camera", "type": "choice", "name": "Apple Home", "options": "state"},
    {"id": "publish", "scope": "camera", "type": "switch", "name": "Publish this camera"},
    {"id": "hooks", "scope": "plugin", "type": "group", "name": "Webhooks", "max": 2, "fields": [
      {"id": "url", "type": "text", "format": "url", "name": "Address", "remote": false},
      {"id": "events", "type": "choice", "name": "Events", "multiple": true, "options": "state"},
      {"id": "picture", "type": "switch", "name": "Send a picture"},
      {"id": "secret", "type": "secret", "name": "Signing secret", "remote": false}]}
  ],
  "actions": [
    {"id": "test", "scope": "plugin", "name": "Send a test message"},
    {"id": "unpair", "scope": "camera", "name": "Remove from Apple Home", "confirm": "Sure?", "danger": true},
    {"id": "forget", "scope": "plugin", "name": "Forget", "danger": true, "value": {"type": "text", "max": 40}},
    {"id": "reset", "scope": "plugin", "name": "Reset", "remote": false}
  ],
  "status": {"rows": true, "summary": true}
})J";

static const string STATE = R"J({
  "v": 2,
  "values": {"broker": "mqtt://10.0.0.2", "hooks": [{"id": "hook-1", "label": "Home", "summary": "10.0.0.9"}]},
  "options": {"lan_address": [{"value": "10.0.0.5", "name": "10.0.0.5 (en0)"}],
              "hooks.events": [{"value": "person", "name": "People"}, {"value": "ring", "name": "Rings"}]},
  "cameras": {"cam1": {"values": {"mode": "live"},
                       "options": {"mode": [{"value": "live", "name": "Live"}, {"value": "record", "name": "Record"}]}}}
})J";

static r_plugin_setup _setup()
{
    return parse_plugin_setup("1.0", SETUP);
}

static r_setup_context _context(bool from_cloud = false, const string& state = STATE)
{
    r_setup_context c;
    c.state_json = state;
    c.camera_exists = [](const string& id) { return id == "cam1" || id == "cam2"; };
    c.from_cloud = from_cloud;
    return c;
}

static r_setup_change _check(const string& change, bool from_cloud = false)
{
    return check_setup_change(_setup(), change, _context(from_cloud));
}

static bool _ok(const string& change, bool from_cloud = false)
{
    return _check(change, from_cloud).ok;
}

static bool _ok_with(const r_plugin_setup& s, const string& change, bool from_cloud)
{
    return check_setup_change(s, change, _context(from_cloud)).ok;
}

static bool _malformed(const string& setup, const string& api = "1.0")
{
    try
    {
        parse_plugin_setup(api, setup);
        return false;
    }
    catch(const r_invalid_argument_exception&)
    {
        return true;
    }
}

void test_r_plugin_setup::test_parse()
{
    auto s = _setup();
    RTF_ASSERT(s.understood);
    RTF_ASSERT_EQUAL(s.api, (uint32_t)0x10000);
    RTF_ASSERT_EQUAL(s.settings.size(), (size_t)10);
    RTF_ASSERT_EQUAL(s.actions.size(), (size_t)4);
    RTF_ASSERT(s.status_rows && s.status_summary);

    auto broker = s.find_setting("broker");
    RTF_ASSERT(broker != nullptr);
    RTF_ASSERT(broker->type == r_setup_type::text);
    RTF_ASSERT(broker->format == r_setup_format::url);
    RTF_ASSERT_EQUAL(broker->max_length, (size_t)300);
    RTF_ASSERT(!broker->remote);
    RTF_ASSERT(broker->scope == r_setup_scope::plugin);

    RTF_ASSERT(s.find_setting("snapshots")->remote);   // remote defaults to true
    RTF_ASSERT_EQUAL(s.find_setting("prefix")->pattern, string("[a-z/]*"));
    RTF_ASSERT(s.find_setting("lan_address")->options_from_state);
    auto events = s.find_setting("events");
    RTF_ASSERT(events->multiple);
    RTF_ASSERT_EQUAL(events->max_choices, (size_t)2);
    RTF_ASSERT_EQUAL(events->options.size(), (size_t)3);
    RTF_ASSERT_EQUAL(events->options[1].value, string("person"));
    RTF_ASSERT_EQUAL(events->options[1].name, string("People"));
    RTF_ASSERT(s.find_setting("mode")->scope == r_setup_scope::camera);
    auto q = s.find_setting("quality");
    RTF_ASSERT(q->has_min && q->has_max && q->has_step);
    RTF_ASSERT_EQUAL(q->step, 5.0);

    auto hooks = s.find_setting("hooks");
    RTF_ASSERT(hooks->type == r_setup_type::group);
    RTF_ASSERT_EQUAL(hooks->max_items, (size_t)2);
    RTF_ASSERT_EQUAL(hooks->fields.size(), (size_t)4);
    RTF_ASSERT(!hooks->fields[0].remote);
    RTF_ASSERT(hooks->fields[3].type == r_setup_type::secret);

    auto unpair = s.find_action("unpair");
    RTF_ASSERT(unpair->danger);
    RTF_ASSERT_EQUAL(unpair->confirm, string("Sure?"));
    RTF_ASSERT(!unpair->takes_value);
    auto forget = s.find_action("forget");
    RTF_ASSERT(forget->takes_value);
    RTF_ASSERT(forget->value.type == r_setup_type::text);
    RTF_ASSERT_EQUAL(forget->value.max_length, (size_t)40);
    RTF_ASSERT(!s.find_action("reset")->remote);
    RTF_ASSERT(s.find_action("broker") == nullptr);
    RTF_ASSERT(s.find_setting("test") == nullptr);

    // Kept compact, for the screens.
    RTF_ASSERT(s.json.find("\"Broker address\"") != string::npos);
    RTF_ASSERT(s.json.find('\n') == string::npos);

    // Text defaults to 256 characters; nothing at all is a declaration with nothing in it.
    auto t = parse_plugin_setup("1.0", R"({"settings": [{"id": "a", "scope": "plugin", "type": "text", "name": "A"}]})");
    RTF_ASSERT_EQUAL(t.settings[0].max_length, (size_t)256);
    auto empty = parse_plugin_setup("1.0", "{}");
    RTF_ASSERT(empty.understood && empty.settings.empty() && empty.actions.empty());
}

void test_r_plugin_setup::test_parse_rejects()
{
    auto one = [](const string& setting) { return string(R"({"settings": [)") + setting + "]}"; };
    RTF_ASSERT(_malformed("not json"));
    RTF_ASSERT(_malformed("[]"));
    RTF_ASSERT(_malformed(R"({"settings": {}})"));
    RTF_ASSERT(_malformed(R"({"settings": [], "colour": "red"})"));
    RTF_ASSERT(_malformed(R"({"status": {"rows": "yes"}})"));
    RTF_ASSERT(_malformed(R"({"status": {"columns": true}})"));
    RTF_ASSERT(_malformed("{}", "1"));
    RTF_ASSERT(_malformed("{}", "one.zero"));

    // A setting's id, scope, name and type.
    RTF_ASSERT(_malformed(one(R"({"scope": "plugin", "type": "switch", "name": "A"})")));
    RTF_ASSERT(_malformed(one(R"({"id": "Big", "scope": "plugin", "type": "switch", "name": "A"})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a-b", "scope": "plugin", "type": "switch", "name": "A"})")));
    RTF_ASSERT(_malformed(one(R"({"id": ")" + string(65, 'a') + R"(", "scope": "plugin", "type": "switch", "name": "A"})")));
    RTF_ASSERT(!_malformed(one(R"({"id": ")" + string(64, 'a') + R"(", "scope": "plugin", "type": "switch", "name": "A"})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "gateway", "type": "switch", "name": "A"})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "type": "switch", "name": "A"})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "switch"})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "switch", "name": ""})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "switch", "name": "A\u0007"})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "slider", "name": "A"})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "switch", "name": "A", "remote": "no"})")));
    // A key another type takes, or a typo.
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "switch", "name": "A", "max": 3})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "text", "name": "A", "maximum": 3})")));
    // The same id twice, also across settings and actions.
    RTF_ASSERT(_malformed(R"({"settings": [{"id": "a", "scope": "plugin", "type": "switch", "name": "A"},
                                           {"id": "a", "scope": "plugin", "type": "switch", "name": "B"}]})"));
    RTF_ASSERT(_malformed(R"({"settings": [{"id": "a", "scope": "plugin", "type": "switch", "name": "A"}],
                              "actions": [{"id": "a", "scope": "plugin", "name": "B"}]})"));

    // Choices.
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "choice", "name": "A"})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "choice", "name": "A", "options": []})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "choice", "name": "A", "options": "later"})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "choice", "name": "A", "options": ["x"]})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "choice", "name": "A",
                                  "options": [{"value": "x", "name": "X"}, {"value": "x", "name": "Y"}]})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "choice", "name": "A", "max": 1,
                                  "options": [{"value": "x", "name": "X"}]})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "choice", "name": "A", "multiple": true, "max": 0,
                                  "options": [{"value": "x", "name": "X"}]})")));

    // Text and numbers.
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "text", "name": "A", "max": 0})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "text", "name": "A", "max": 4097})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "text", "name": "A", "max": -1})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "text", "name": "A", "pattern": "("})")));
    // A pattern keeps its values short: max at most 256 with one.
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "text", "name": "A", "pattern": "[a-z]*", "max": 257})")));
    RTF_ASSERT(!_malformed(one(R"({"id": "a", "scope": "plugin", "type": "text", "name": "A", "pattern": "[a-z]*", "max": 256})")));
    RTF_ASSERT(!_malformed(one(R"({"id": "a", "scope": "plugin", "type": "text", "name": "A", "max": 4096})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "text", "name": "A", "format": "email"})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "number", "name": "A", "min": 5, "max": 1})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "number", "name": "A", "step": 0})")));
    RTF_ASSERT(_malformed(one(R"({"id": "a", "scope": "plugin", "type": "number", "name": "A", "min": "low"})")));

    // Groups.
    RTF_ASSERT(_malformed(one(R"({"id": "g", "scope": "plugin", "type": "group", "name": "G"})")));
    RTF_ASSERT(_malformed(one(R"({"id": "g", "scope": "plugin", "type": "group", "name": "G", "fields": []})")));
    RTF_ASSERT(_malformed(one(R"({"id": "g", "scope": "plugin", "type": "group", "name": "G", "max": 65,
                                  "fields": [{"id": "a", "type": "switch", "name": "A"}]})")));
    RTF_ASSERT(_malformed(one(R"({"id": "g", "scope": "plugin", "type": "group", "name": "G",
                                  "fields": [{"id": "h", "type": "group", "name": "H", "fields": [{"id": "a", "type": "switch", "name": "A"}]}]})")));
    RTF_ASSERT(_malformed(one(R"({"id": "g", "scope": "plugin", "type": "group", "name": "G",
                                  "fields": [{"id": "a", "type": "switch", "name": "A"}, {"id": "a", "type": "switch", "name": "B"}]})")));
    // A field takes its group's scope.
    RTF_ASSERT(_malformed(one(R"({"id": "g", "scope": "plugin", "type": "group", "name": "G",
                                  "fields": [{"id": "a", "scope": "camera", "type": "switch", "name": "A"}]})")));

    // Actions.
    RTF_ASSERT(_malformed(R"({"actions": [{"id": "a", "scope": "plugin"}]})"));
    RTF_ASSERT(_malformed(R"({"actions": [{"id": "a", "scope": "plugin", "name": "A", "danger": 1}]})"));
    RTF_ASSERT(_malformed(R"({"actions": [{"id": "a", "scope": "plugin", "name": "A", "value": "text"}]})"));
    RTF_ASSERT(_malformed(R"({"actions": [{"id": "a", "scope": "plugin", "name": "A", "value": {"type": "group", "fields": []}}]})"));
    RTF_ASSERT(_malformed(R"({"actions": [{"id": "a", "scope": "plugin", "name": "A", "confirm": ")" + string(501, 'x') + R"("}]})"));
}

void test_r_plugin_setup::test_versions()
{
    // Another major: kept, not understood, and nothing in it is read (it may be nothing like version 1).
    auto two = parse_plugin_setup("2.0", R"({"panels": [1, 2, 3]})");
    RTF_ASSERT(!two.understood);
    RTF_ASSERT(two.settings.empty());
    RTF_ASSERT_EQUAL(two.api, (uint32_t)0x20000);
    auto c = check_setup_change(two, R"({"do": "test"})", _context());
    RTF_ASSERT(!c.ok);
    RTF_ASSERT(c.error.find("setup version") != string::npos);
    // It still has to be an object.
    RTF_ASSERT(_malformed("[1]", "2.0"));

    // A later minor: a type, a format and keys this revere doesn't know are kept and skipped, not refused.
    auto later = parse_plugin_setup("1.3", R"({
      "settings": [
        {"id": "colour", "scope": "plugin", "type": "colour", "name": "Colour", "palette": "warm"},
        {"id": "mail", "scope": "plugin", "type": "text", "format": "email", "name": "Mail"},
        {"id": "on", "scope": "plugin", "type": "switch", "name": "On", "icon": "power"}],
      "layout": "tabs"})");
    RTF_ASSERT(later.understood);
    RTF_ASSERT_EQUAL(later.settings.size(), (size_t)3);
    RTF_ASSERT(later.settings[0].type == r_setup_type::unknown);
    RTF_ASSERT_EQUAL(later.settings[0].type_name, string("colour"));
    RTF_ASSERT(later.settings[1].type == r_setup_type::unknown);
    RTF_ASSERT(later.settings[2].type == r_setup_type::switch_value);
    // Those it can't check, it never changes; the rest it does.
    auto colour = check_setup_change(later, R"({"set": "colour", "value": "red"})", _context());
    RTF_ASSERT(!colour.ok);
    RTF_ASSERT(colour.error.find("update") != string::npos);
    RTF_ASSERT(!check_setup_change(later, R"({"set": "mail", "value": "a@b.c"})", _context()).ok);
    RTF_ASSERT(check_setup_change(later, R"({"set": "on", "value": true})", _context()).ok);
    // A later minor still needs what version 1 needs of what it knows.
    RTF_ASSERT(_malformed(R"({"settings": [{"id": "on", "scope": "plugin", "type": "switch"}]})", "1.3"));
    // An earlier minor is this version's rules.
    RTF_ASSERT(_malformed(R"({"layout": "tabs"})", "1.0"));
}

void test_r_plugin_setup::test_manifest_setup()
{
    const string base = R"({"format":1,"platform":"linux","arch":"x86_64","revere_version":"0.0.41",)"
                        R"("file":"x.so","size":3,"sha256":")" + string(64, 'a') + "\"";
    auto none = parse_plugin_manifest(base + "}");
    RTF_ASSERT(!none.has_setup);

    auto m = parse_plugin_manifest(base + R"(,"setup_api":"1.0","setup":{"actions":[{"id":"test","scope":"plugin","name":"Test"}]}})");
    RTF_ASSERT(m.has_setup);
    RTF_ASSERT(m.setup.understood);
    RTF_ASSERT(m.setup.find_action("test") != nullptr);

    // A malformed setup is a malformed manifest: the plugin isn't loaded.
    RTF_ASSERT_THROWS(parse_plugin_manifest(base + R"(,"setup_api":"1.0","setup":{"actions":[{"id":"Test"}]}})"), r_invalid_argument_exception);
    RTF_ASSERT_THROWS(parse_plugin_manifest(base + R"(,"setup":{}})"), r_invalid_argument_exception);
    RTF_ASSERT_THROWS(parse_plugin_manifest(base + R"(,"setup_api":"1.0"})"), r_invalid_argument_exception);
    RTF_ASSERT_THROWS(parse_plugin_manifest(base + R"(,"setup_api":1,"setup":{}})"), r_invalid_argument_exception);
    RTF_ASSERT_THROWS(parse_plugin_manifest(base + R"(,"setup_api":"1.0","setup":[]})"), r_invalid_argument_exception);
}

// The MQTT plugin's declaration, as a plugin really writes one.
static const string MQTT_SETUP = R"J({
  "settings": [
    {
      "id": "broker",
      "scope": "plugin",
      "type": "text",
      "format": "url",
      "name": "Broker address",
      "max": 300,
      "remote": false,
      "help": "mqtt:// or mqtts://, then the broker's address and its port if that isn't 1883 (8883 for mqtts://). The broker is on this recorder or the home network."
    },
    {
      "id": "username",
      "scope": "plugin",
      "type": "text",
      "name": "User name",
      "max": 128,
      "remote": false
    },
    {
      "id": "password",
      "scope": "plugin",
      "type": "secret",
      "name": "Password",
      "max": 256,
      "remote": false
    },
    {
      "id": "fingerprint",
      "scope": "plugin",
      "type": "text",
      "name": "Broker certificate fingerprint",
      "max": 100,
      "remote": false,
      "help": "The SHA-256 fingerprint of the certificate of a broker that uses mqtts://. With one, only that certificate is trusted. Without, the broker's certificate has to come from an authority your computer trusts, and be for the broker's name."
    },
    {
      "id": "allow_remote",
      "scope": "plugin",
      "type": "switch",
      "name": "Allow a broker outside the home network",
      "remote": false,
      "help": "Off by default. A broker outside the home network is only reached with mqtts://."
    },
    {
      "id": "prefix",
      "scope": "plugin",
      "type": "text",
      "name": "Topic prefix",
      "max": 128,
      "help": "What every topic starts with. revere by default."
    },
    {
      "id": "snapshots",
      "scope": "plugin",
      "type": "switch",
      "name": "Send pictures",
      "help": "The picture of each detection, on the camera's snapshot topic. It's never kept by the broker."
    },
    {
      "id": "publish",
      "scope": "camera",
      "type": "switch",
      "name": "Publish this camera"
    }
  ],
  "actions": [
    {
      "id": "test",
      "scope": "plugin",
      "name": "Send a test message"
    }
  ],
  "status": {
    "rows": false,
    "summary": true
  }
})J";

void test_r_plugin_setup::test_mqtt_declaration()
{
    auto s = parse_plugin_setup("1.0", MQTT_SETUP);
    RTF_ASSERT(s.understood);
    RTF_ASSERT_EQUAL(s.settings.size(), (size_t)8);
    RTF_ASSERT(!s.find_setting("broker")->remote);
    RTF_ASSERT(s.find_setting("password")->type == r_setup_type::secret);
    RTF_ASSERT(_ok_with(s, R"({"set": "broker", "value": "mqtts://broker.local:8883"})", false));
    RTF_ASSERT(!_ok_with(s, R"({"set": "broker", "value": "mqtts://broker.local:8883"})", true));
    RTF_ASSERT(_ok_with(s, R"({"set": "publish", "camera": "cam1", "value": false})", true));
    RTF_ASSERT(_ok_with(s, R"({"do": "test"})", true));
}

void test_r_plugin_setup::test_change_shape()
{
    auto c = _check(R"({"set": "snapshots", "value": false})");
    RTF_ASSERT(c.ok);
    RTF_ASSERT_EQUAL(c.kind, string("set"));
    RTF_ASSERT_EQUAL(c.id, string("snapshots"));
    RTF_ASSERT_EQUAL(c.message, string(R"({"set":"snapshots","value":false})"));
    RTF_ASSERT_EQUAL(c.log_text(), string("set snapshots"));

    RTF_ASSERT(!_ok("not json"));
    RTF_ASSERT(!_ok("[]"));
    RTF_ASSERT(!_ok("{}"));
    RTF_ASSERT(!_ok(R"({"set": "snapshots", "do": "test", "value": true})"));
    RTF_ASSERT(!_ok(R"({"set": 3, "value": true})"));
    RTF_ASSERT(!_ok(R"({"set": "", "value": true})"));
    RTF_ASSERT(!_ok(R"({"set": "snapshots"})"));
    RTF_ASSERT(!_ok(R"({"set": "snapshots", "value": true, "why": "because"})"));
    RTF_ASSERT(!_ok(R"({"set": "snapshots", "value": true, "item": "x"})"));
    RTF_ASSERT(!_ok(R"({"set": "nothing", "value": true})"));
    RTF_ASSERT(!_ok(R"({"set": "test", "value": true})"));      // an action, not a setting
    RTF_ASSERT(!_ok(R"({"do": "snapshots"})"));                 // a setting, not an action
    RTF_ASSERT(!_ok(R"({"set": "hooks", "value": []})"));       // a group is added to, not set
    RTF_ASSERT(!_ok(R"({"add": "snapshots", "value": {}})"));

    // Over 4 KB.
    string big = R"({"set": "prefix", "value": "a"})";
    big.insert(big.size() - 1, string(R_SETUP_MAX_CHANGE_BYTES, ' '));
    auto b = _check(big);
    RTF_ASSERT(!b.ok);
    RTF_ASSERT(b.error.find("4096") != string::npos);
    RTF_ASSERT(b.message.empty());
}

void test_r_plugin_setup::test_change_scope()
{
    auto c = _check(R"({"set": "publish", "camera": "cam1", "value": false})");
    RTF_ASSERT(c.ok);
    RTF_ASSERT_EQUAL(c.camera, string("cam1"));
    RTF_ASSERT_EQUAL(c.message, string(R"({"camera":"cam1","set":"publish","value":false})"));
    RTF_ASSERT_EQUAL(c.log_text(), string("set publish camera cam1"));

    // A camera's setting needs a camera revere has; a plugin's has none.
    RTF_ASSERT(!_ok(R"({"set": "publish", "value": false})"));
    RTF_ASSERT(!_ok(R"({"set": "publish", "camera": "cam9", "value": false})"));
    RTF_ASSERT(!_ok(R"({"set": "publish", "camera": "", "value": false})"));
    RTF_ASSERT(!_ok(R"({"set": "publish", "camera": 1, "value": false})"));
    RTF_ASSERT(!_ok(R"({"set": "snapshots", "camera": "cam1", "value": false})"));
    RTF_ASSERT(!_ok(R"({"do": "unpair"})"));
    RTF_ASSERT(_ok(R"({"do": "unpair", "camera": "cam2"})"));
    RTF_ASSERT(!_ok(R"({"do": "test", "camera": "cam1"})"));

    // No way to ask whether a camera exists: no camera is.
    auto ctx = _context();
    ctx.camera_exists = nullptr;
    RTF_ASSERT(!check_setup_change(_setup(), R"({"set": "publish", "camera": "cam1", "value": false})", ctx).ok);
}

void test_r_plugin_setup::test_change_remote()
{
    // remote: false is the recorder's own screens only.
    RTF_ASSERT(_ok(R"({"set": "broker", "value": "mqtt://10.0.0.3"})", false));
    auto c = _check(R"({"set": "broker", "value": "mqtt://10.0.0.3"})", true);
    RTF_ASSERT(!c.ok);
    RTF_ASSERT(c.error.find("recorder only") != string::npos);
    RTF_ASSERT(!_ok(R"({"set": "password", "value": "x"})", true));
    RTF_ASSERT(!_ok(R"({"do": "reset"})", true));
    RTF_ASSERT(_ok(R"({"do": "reset"})", false));
    // A setting that's remote is fine from the cloud.
    RTF_ASSERT(_ok(R"({"set": "snapshots", "value": true})", true));
    RTF_ASSERT(_ok(R"({"do": "test"})", true));
    // The cloud is refused even an invalid value's check: the setting is named, not the value.
    RTF_ASSERT(_check(R"({"set": "broker", "value": 5})", true).error.find("recorder only") != string::npos);
    // The default is the cloud's: a caller that forgets to say is treated as remote.
    r_setup_context ctx;
    ctx.state_json = STATE;
    RTF_ASSERT(!check_setup_change(_setup(), R"({"do": "reset"})", ctx).ok);
}

void test_r_plugin_setup::test_change_values()
{
    // switch
    RTF_ASSERT(_ok(R"({"set": "snapshots", "value": true})"));
    RTF_ASSERT(!_ok(R"({"set": "snapshots", "value": 1})"));
    RTF_ASSERT(!_ok(R"({"set": "snapshots", "value": "true"})"));
    RTF_ASSERT(!_ok(R"({"set": "snapshots", "value": null})"));

    // number: 10 to 90 in steps of 5 from 10
    RTF_ASSERT(_ok(R"({"set": "quality", "value": 10})"));
    RTF_ASSERT(_ok(R"({"set": "quality", "value": 85})"));
    RTF_ASSERT(_ok(R"({"set": "quality", "value": 90.0})"));
    RTF_ASSERT(!_ok(R"({"set": "quality", "value": 5})"));
    RTF_ASSERT(!_ok(R"({"set": "quality", "value": 95})"));
    RTF_ASSERT(!_ok(R"({"set": "quality", "value": 12})"));
    RTF_ASSERT(!_ok(R"({"set": "quality", "value": "50"})"));
    RTF_ASSERT(!_ok(R"({"set": "quality", "value": true})"));
    auto steps = parse_plugin_setup("1.0", R"({"settings": [{"id": "n", "scope": "plugin", "type": "number", "name": "N", "step": 0.1}]})");
    RTF_ASSERT(check_setup_change(steps, R"({"set": "n", "value": 0.3})", _context()).ok);
    RTF_ASSERT(check_setup_change(steps, R"({"set": "n", "value": -2.7})", _context()).ok);
    RTF_ASSERT(!check_setup_change(steps, R"({"set": "n", "value": 0.35})", _context()).ok);

    // text: at most 10 characters (code points, not bytes), the whole of it matching [a-z/]*
    RTF_ASSERT(_ok(R"({"set": "prefix", "value": "home/cams"})"));
    RTF_ASSERT(_ok(R"({"set": "prefix", "value": ""})"));
    RTF_ASSERT(!_ok(R"({"set": "prefix", "value": "home/cameras"})"));
    RTF_ASSERT(!_ok(R"({"set": "prefix", "value": "Home"})"));
    RTF_ASSERT(!_ok(R"({"set": "prefix", "value": "a+"})"));
    RTF_ASSERT(!_ok(R"({"set": "prefix", "value": "a\nb"})"));
    RTF_ASSERT(!_ok(R"({"set": "prefix", "value": 3})"));
    RTF_ASSERT(!_ok(R"({"set": "prefix", "value": null})"));
    auto plain = parse_plugin_setup("1.0", R"({"settings": [{"id": "t", "scope": "plugin", "type": "text", "name": "T", "max": 3}]})");
    RTF_ASSERT(check_setup_change(plain, "{\"set\": \"t\", \"value\": \"\xc3\xa9\xc3\xa9\xc3\xa9\"}", _context()).ok);   // three é, six bytes
    RTF_ASSERT(!check_setup_change(plain, "{\"set\": \"t\", \"value\": \"\xc3\xa9\xc3\xa9\xc3\xa9\xc3\xa9\"}", _context()).ok);
    RTF_ASSERT(!check_setup_change(plain, R"({"set": "t", "value": "a\u007fb"})", _context()).ok);

    // secret: a string of at most 20, or null to clear it; never empty
    RTF_ASSERT(_ok(R"({"set": "password", "value": "hunter2"})"));
    RTF_ASSERT(_ok(R"({"set": "password", "value": null})"));
    RTF_ASSERT(!_ok(R"({"set": "password", "value": ""})"));
    RTF_ASSERT(!_ok(R"({"set": "password", "value": "123456789012345678901"})"));
    RTF_ASSERT(!_ok(R"({"set": "password", "value": {"sealed": "x"}})"));
    auto cleared = _check(R"({"set": "password", "value": null})");
    RTF_ASSERT_EQUAL(cleared.message, string(R"({"set":"password","value":null})"));
}

void test_r_plugin_setup::test_change_text_formats()
{
    auto url = [](const string& v) { return _ok(R"({"set": "broker", "value": ")" + v + "\"}"); };
    RTF_ASSERT(url("mqtt://10.0.0.2"));
    RTF_ASSERT(url("mqtts://broker.local:8883"));
    RTF_ASSERT(url("https://hooks.example.com/revere/in?camera=front&kind=person"));
    RTF_ASSERT(url("http://[fe80::1]:8080/x"));
    RTF_ASSERT(url(""));                                  // emptied: no broker
    RTF_ASSERT(!url("10.0.0.2"));                         // no scheme
    RTF_ASSERT(!url("://10.0.0.2"));
    RTF_ASSERT(!url("mqtt://"));
    RTF_ASSERT(!url("mqtt://user:pass@10.0.0.2"));        // a login
    RTF_ASSERT(!url("mqtt://user@10.0.0.2"));
    // Refused as a login, so the person is told where the login goes.
    RTF_ASSERT(_check(R"({"set": "broker", "value": "mqtt://user:pass@10.0.0.2"})").error.find("login") != string::npos);
    RTF_ASSERT(!url("mqtt://10.0.0.2:0"));
    RTF_ASSERT(!url("mqtt://10.0.0.2:65536"));
    RTF_ASSERT(!url("mqtt://10.0.0.2:http"));
    RTF_ASSERT(!url("mqtt://bad_host"));
    RTF_ASSERT(!url("mqtt://10.0.0.2/a b"));
    RTF_ASSERT(!url("https://h.example/in?token=abc"));   // a token in the query
    RTF_ASSERT(!url("https://h.example/in?a=1&API_KEY=abc"));
    RTF_ASSERT(!url("https://h.example/in?password=abc"));
    RTF_ASSERT(!url("https://h.example/in?x=1&sig=abc#top"));
    RTF_ASSERT(url("https://h.example/in#section-2"));
    RTF_ASSERT(url("https://h.example/in?camera=front#top"));
    // After the #, as an OAuth answer puts it, too; and however it's percent-encoded, or split by ";".
    RTF_ASSERT(!url("https://h.example/in#access_token=abc"));
    RTF_ASSERT(!url("https://h.example/in#a=1&token=abc"));
    RTF_ASSERT(!url("https://h.example/in?%74oken=abc"));
    RTF_ASSERT(!url("https://h.example/in?%2574oken=abc"));
    RTF_ASSERT(!url("https://h.example/in?a=1;api%5Fkey=abc"));
    RTF_ASSERT(url("https://h.example/in?camera=%46ront"));   // a decoded value is a value, not a key
    RTF_ASSERT(url("https://h.example/in?q=%"));               // a stray % is kept as it is
    RTF_ASSERT(_check(R"({"set": "broker", "value": "https://h.example/in#access_token=abc"})").error.find("after its #") != string::npos);

    auto other = parse_plugin_setup("1.0", R"({"settings": [
        {"id": "h", "scope": "plugin", "type": "text", "format": "host", "name": "Host"},
        {"id": "a", "scope": "plugin", "type": "text", "format": "address", "name": "Address"}]})");
    auto host = [&](const string& v) { return check_setup_change(other, R"({"set": "h", "value": ")" + v + "\"}", _context()).ok; };
    auto address = [&](const string& v) { return check_setup_change(other, R"({"set": "a", "value": ")" + v + "\"}", _context()).ok; };
    RTF_ASSERT(host("ha.local"));
    RTF_ASSERT(host("192.168.1.20"));
    RTF_ASSERT(host("fe80::1"));
    RTF_ASSERT(host("[fe80::1]"));
    RTF_ASSERT(host("::1"));
    RTF_ASSERT(host("2001:db8::"));
    RTF_ASSERT(host("::ffff:192.168.1.20"));
    RTF_ASSERT(host("2001:db8:0:0:0:0:0:1"));
    RTF_ASSERT(!host("2001:db8:0:0:0:0:0:0:1"));
    RTF_ASSERT(!host("2001:db8:0:0:0:0:1"));        // seven groups and no ::
    RTF_ASSERT(!host("1::2::3"));
    RTF_ASSERT(!host("1:2:3:4:5:6:7::8"));          // eight groups and a :: as well
    RTF_ASSERT(!host("1:2:3:4::5:6:7:8"));
    RTF_ASSERT(host("1:2:3:4:5:6::8"));
    RTF_ASSERT(!host(":1:2:3:4:5:6:7"));
    RTF_ASSERT(!host("12345::1"));
    RTF_ASSERT(!host("10.0.0.2:0"));                 // not IPv6: an IPv4 address and a port
    RTF_ASSERT(!host("ha.local:8123"));
    RTF_ASSERT(!host("-ha.local"));
    RTF_ASSERT(!host("ha..local"));
    RTF_ASSERT(!host("http://ha.local"));
    RTF_ASSERT(address("ha.local"));
    RTF_ASSERT(address("ha.local:8123"));
    RTF_ASSERT(address("192.168.1.20:1883"));
    RTF_ASSERT(address("[fe80::1]:8123"));
    RTF_ASSERT(address("fe80::1"));
    RTF_ASSERT(!address("ha.local:"));
    RTF_ASSERT(!address("ha.local:99999"));
    RTF_ASSERT(!address("user@ha.local"));
}

void test_r_plugin_setup::test_change_choices()
{
    // A fixed list, several at once: no repeats, at most max (2), and empty is none.
    RTF_ASSERT(_ok(R"({"set": "events", "value": ["person", "car"]})"));
    RTF_ASSERT(_ok(R"({"set": "events", "value": ["all"]})"));
    RTF_ASSERT(_ok(R"({"set": "events", "value": []})"));
    RTF_ASSERT(!_ok(R"({"set": "events", "value": ["person", "car", "all"]})"));
    RTF_ASSERT(!_ok(R"({"set": "events", "value": ["person", "person"]})"));
    RTF_ASSERT(!_ok(R"({"set": "events", "value": ["dog"]})"));
    RTF_ASSERT(!_ok(R"({"set": "events", "value": "person"})"));
    RTF_ASSERT(!_ok(R"({"set": "events", "value": [1]})"));

    // From the state: the plugin's options, and a camera's own.
    RTF_ASSERT(_ok(R"({"set": "lan_address", "value": "10.0.0.5"})"));
    RTF_ASSERT(!_ok(R"({"set": "lan_address", "value": "10.0.0.6"})"));
    RTF_ASSERT(!_ok(R"({"set": "lan_address", "value": ["10.0.0.5"]})"));
    RTF_ASSERT(_ok(R"({"set": "mode", "camera": "cam1", "value": "record"})"));
    RTF_ASSERT(!_ok(R"({"set": "mode", "camera": "cam1", "value": "off"})"));
    // cam2 has no options in the state, so nothing can be chosen for it yet.
    RTF_ASSERT(!_ok(R"({"set": "mode", "camera": "cam2", "value": "live"})"));
    // Nor with no state, or a state that isn't json.
    RTF_ASSERT(!check_setup_change(_setup(), R"({"set": "lan_address", "value": "10.0.0.5"})", _context(false, "")).ok);
    RTF_ASSERT(!check_setup_change(_setup(), R"({"set": "lan_address", "value": "10.0.0.5"})", _context(false, "{oops")).ok);
    // A fixed list doesn't need the state.
    RTF_ASSERT(check_setup_change(_setup(), R"({"set": "events", "value": ["car"]})", _context(false, "")).ok);
    // An option that was once offered and isn't now is refused.
    auto now = string(STATE);
    now.replace(now.find(R"({"value": "record", "name": "Record"})"), string(R"({"value": "record", "name": "Record"})").size(), R"({"value": "x", "name": "X"})");
    RTF_ASSERT(!check_setup_change(_setup(), R"({"set": "mode", "camera": "cam1", "value": "record"})", _context(false, now)).ok);
}

void test_r_plugin_setup::test_change_actions()
{
    auto c = _check(R"({"do": "test"})");
    RTF_ASSERT(c.ok);
    RTF_ASSERT_EQUAL(c.message, string(R"({"do":"test"})"));
    RTF_ASSERT_EQUAL(c.log_text(), string("do test"));
    RTF_ASSERT(!_ok(R"({"do": "test", "value": 1})"));                // takes no value
    RTF_ASSERT(!_ok(R"({"do": "nothing"})"));

    // One that takes a value needs it, and checks it.
    auto f = _check(R"({"do": "forget", "value": "client-7"})");
    RTF_ASSERT(f.ok);
    RTF_ASSERT_EQUAL(f.message, string(R"({"do":"forget","value":"client-7"})"));
    RTF_ASSERT(!_ok(R"({"do": "forget"})"));
    RTF_ASSERT(!_ok(R"({"do": "forget", "value": 7})"));
    RTF_ASSERT(!_ok(R"({"do": "forget", "value": ")" + string(41, 'x') + "\"}"));
}

void test_r_plugin_setup::test_change_groups()
{
    // Add: every field but the secret, each checked; the item id is the plugin's to make.
    auto a = _check(R"({"add": "hooks", "value": {"url": "https://h.example/in", "events": ["ring"], "picture": true}})");
    RTF_ASSERT(a.ok);
    RTF_ASSERT_EQUAL(a.kind, string("add"));
    RTF_ASSERT(a.item.empty());
    RTF_ASSERT_EQUAL(a.log_text(), string("add hooks (events, picture, url)"));
    RTF_ASSERT(a.message.find("\"add\":\"hooks\"") != string::npos);
    RTF_ASSERT(_ok(R"({"add": "hooks", "value": {"url": "https://h.example/in", "events": [], "picture": false, "secret": "s3"}})"));
    RTF_ASSERT(!_ok(R"({"add": "hooks", "value": {"url": "https://h.example/in", "events": []}})"));   // no picture
    RTF_ASSERT(!_ok(R"({"add": "hooks", "value": {"url": "https://h.example/in", "events": ["dog"], "picture": true}})"));
    RTF_ASSERT(!_ok(R"({"add": "hooks", "value": {"url": "https://u:p@h.example", "events": [], "picture": true}})"));
    RTF_ASSERT(!_ok(R"({"add": "hooks", "value": {"url": "https://h.example/in", "events": [], "picture": true, "colour": 1}})"));
    RTF_ASSERT(!_ok(R"({"add": "hooks", "value": "https://h.example/in"})"));
    RTF_ASSERT(!_ok(R"({"add": "hooks", "item": "hook-9", "value": {"url": "https://h.example/in", "events": [], "picture": true}})"));
    // At max (2) items, no more.
    auto full = string(STATE);
    full.replace(full.find(R"([{"id": "hook-1")"), 1, R"([{"id": "hook-2"}, )");
    RTF_ASSERT(!check_setup_change(_setup(), R"({"add": "hooks", "value": {"url": "https://h.example/in", "events": [], "picture": true}})",
                                   _context(false, full)).ok);

    // Edit: an item the state lists, and only the fields that changed.
    auto e = _check(R"({"edit": "hooks", "item": "hook-1", "value": {"picture": false}})");
    RTF_ASSERT(e.ok);
    RTF_ASSERT_EQUAL(e.item, string("hook-1"));
    RTF_ASSERT_EQUAL(e.log_text(), string("edit hooks item hook-1 (picture)"));
    RTF_ASSERT_EQUAL(e.message, string(R"({"edit":"hooks","item":"hook-1","value":{"picture":false}})"));
    RTF_ASSERT(_ok(R"({"edit": "hooks", "item": "hook-1", "value": {"secret": null}})"));
    RTF_ASSERT(!_ok(R"({"edit": "hooks", "item": "hook-1", "value": {}})"));
    RTF_ASSERT(!_ok(R"({"edit": "hooks", "item": "hook-2", "value": {"picture": false}})"));
    RTF_ASSERT(!_ok(R"({"edit": "hooks", "value": {"picture": false}})"));
    RTF_ASSERT(!_ok(R"({"edit": "hooks", "item": "hook 1", "value": {"picture": false}})"));

    // Remove.
    auto r = _check(R"({"remove": "hooks", "item": "hook-1"})");
    RTF_ASSERT(r.ok);
    RTF_ASSERT_EQUAL(r.message, string(R"({"item":"hook-1","remove":"hooks"})"));
    RTF_ASSERT(!_ok(R"({"remove": "hooks", "item": "hook-1", "value": {}})"));
    RTF_ASSERT(!_ok(R"({"remove": "hooks", "item": "nope"})"));
    RTF_ASSERT(!_ok(R"({"remove": "hooks"})"));

    // A field that's recorder-only is refused from the cloud; the others are fine.
    RTF_ASSERT(_ok(R"({"edit": "hooks", "item": "hook-1", "value": {"picture": false}})", true));
    RTF_ASSERT(_ok(R"({"remove": "hooks", "item": "hook-1"})", true));
    auto cloud = _check(R"({"edit": "hooks", "item": "hook-1", "value": {"url": "https://evil.example"}})", true);
    RTF_ASSERT(!cloud.ok);
    RTF_ASSERT(cloud.error.find("recorder only") != string::npos);
    RTF_ASSERT(!_ok(R"({"add": "hooks", "value": {"url": "https://h.example/in", "events": [], "picture": true}})", true));
}

void test_r_plugin_setup::test_errors_never_hold_the_value()
{
    // Each refusal of a value: the value is in no error and no log text.
    const string v = "Zq9Kx7Wv";
    const vector<string> changes = {
        R"({"set": "password", "value": "Zq9Kx7Wv-and-much-too-long-for-it"})",
        R"({"set": "broker", "value": "mqtt://Zq9Kx7Wv:pw@10.0.0.2"})",
        R"({"set": "broker", "value": "https://h.example/?token=Zq9Kx7Wv"})",
        R"({"set": "broker", "value": "Zq9Kx7Wv"})",
        R"({"set": "prefix", "value": "Zq9Kx7Wv"})",
        R"({"set": "lan_address", "value": "Zq9Kx7Wv"})",
        R"({"set": "events", "value": ["Zq9Kx7Wv"]})",
        R"({"do": "forget", "value": "Zq9Kx7Wv-and-much-too-long-for-it-as-well"})",
        R"({"add": "hooks", "value": {"url": "Zq9Kx7Wv", "events": [], "picture": true, "secret": "Zq9Kx7Wv"}})",
        R"({"edit": "hooks", "item": "hook-1", "value": {"secret": "Zq9Kx7Wv\nwith a new line"}})",
        R"({"set": "password", "value": "Zq9Kx7Wv"})",   // refused from the cloud
    };
    for(size_t i = 0; i < changes.size(); ++i)
    {
        auto c = _check(changes[i], i == changes.size() - 1);
        RTF_ASSERT(!c.ok);
        RTF_ASSERT(!c.error.empty());
        RTF_ASSERT(c.error.find(v) == string::npos);
        RTF_ASSERT(c.log_text().find(v) == string::npos);
        RTF_ASSERT(c.message.empty());
    }
    // An undeclared key or id that was sent is quoted cut to 64 bytes, without control characters.
    const string long_id(200, 'x');
    for(auto change : {R"({"set": ")" + long_id + R"(", "value": 1})", R"({"do": ")" + long_id + R"("})",
                       R"({"set": "snapshots", "value": true, ")" + long_id + R"(": 1})",
                       R"({"add": "hooks", "value": {")" + long_id + R"(": 1}})"})
    {
        auto c = _check(change);
        RTF_ASSERT(!c.ok);
        RTF_ASSERT(c.error.find(string(64, 'x') + "...") != string::npos);
        RTF_ASSERT(c.error.find(string(65, 'x')) == string::npos);
        RTF_ASSERT(c.error.size() < 160);
    }
    auto ctl = _check(R"({"set": "a\nb\u0007c", "value": 1})");
    RTF_ASSERT(!ctl.ok);
    RTF_ASSERT(ctl.error.find("\"abc\"") != string::npos);
    RTF_ASSERT(ctl.error.find('\n') == string::npos);
    // A cut never splits a character: 63 x and an e-acute (two bytes) is kept whole, then cut.
    auto utf = _check("{\"set\": \"" + string(63, 'x') + "\xc3\xa9yyyy\", \"value\": 1}");
    RTF_ASSERT(utf.error.find(string(63, 'x') + "\xc3\xa9...") != string::npos);

    // An accepted one's log text has no value either; only its message, for the plugin, does.
    auto ok = _check(R"({"edit": "hooks", "item": "hook-1", "value": {"secret": "Zq9Kx7Wv"}})");
    RTF_ASSERT(ok.ok);
    RTF_ASSERT(ok.log_text().find(v) == string::npos);
    RTF_ASSERT(ok.message.find(v) != string::npos);
}
