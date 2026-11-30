#include "test_plugin_setup_pane.h"
#include "main_window.h"
#include "r_utils/3rdparty/json/json.h"
#include <functional>

using namespace revere;
using namespace std;
using json = nlohmann::json;

REGISTER_TEST_FIXTURE(test_plugin_setup_pane);

namespace
{

const json SETUP = json::parse(R"J({
  "settings": [
    {"id": "broker", "scope": "plugin", "type": "text", "format": "url", "name": "Broker address", "max": 300, "remote": false},
    {"id": "password", "scope": "plugin", "type": "secret", "name": "Password", "max": 20},
    {"id": "prefix", "scope": "plugin", "type": "text", "name": "Topic prefix", "max": 10, "pattern": "[a-z/]*"},
    {"id": "snapshots", "scope": "plugin", "type": "switch", "name": "Send pictures"},
    {"id": "quality", "scope": "plugin", "type": "number", "name": "Quality", "min": 10, "max": 90},
    {"id": "mode", "scope": "camera", "type": "choice", "name": "Apple Home", "options": "state"},
    {"id": "hooks", "scope": "plugin", "type": "group", "name": "Webhooks", "max": 2, "fields": [
      {"id": "url", "type": "text", "name": "Address"}, {"id": "events", "type": "choice", "name": "Events", "multiple": true, "options": "state"}]}
  ],
  "actions": [
    {"id": "test", "scope": "plugin", "name": "Send a test message"},
    {"id": "unpair", "scope": "camera", "name": "Remove from Apple Home", "confirm": "Remove it?", "danger": true, "remote": false}
  ]
})J");

const json STATE = json::parse(R"J({
  "v": 2,
  "values": {"broker": "mqtt://10.0.0.2", "prefix": "revere", "snapshots": true, "quality": 60,
             "hooks": [{"id": "h1", "label": "Home", "summary": "10.0.0.9"}, {"label": "no id"}]},
  "options": {"hooks.events": [{"value": "ring", "name": "Rings"}]},
  "cameras": {"cam1": {"values": {"mode": "live"},
                       "options": {"mode": [{"value": "live", "name": "Live", "cost": "A little CPU", "warn": true}, {"value": "off", "name": "Off"}, {"name": "no value"}]}}}
})J");

string _doc(const json& state = STATE, const string& api = "1.0", const json& setup = SETUP)
{
    return json{{"name", "p"}, {"setup_api", api}, {"understood", true}, {"setup", setup}, {"state", state}}.dump();
}

const r_vss::r_setup_setting& _setting(const setup_pane_doc& d, const string& id)
{
    return *d.setup.find_setting(id);
}

// The pane drawn headless, with the mouse and keys driven through ImGui's input events, and its changes answered by
// `answer` (queued unless it says otherwise).
struct headless_pane
{
    ImGuiContext* ctx;
    plugin_setup_ui ui;
    vector<string> sent;
    r_vss::r_plugin_setup_result answer {true, 200, ""};
    string doc {_doc()};

    headless_pane() : ctx(ImGui::CreateContext())
    {
        auto& io = ImGui::GetIO();
        io.DisplaySize = ImVec2(900.0f, 2000.0f);
        io.IniFilename = nullptr;
        unsigned char* px; int w, h;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
    }
    ~headless_pane() { ImGui::DestroyContext(ctx); }

    void frame(float dt = 1.0f / 60.0f)
    {
        ImGui::GetIO().DeltaTime = dt;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(900.0f, 2000.0f));
        ImGui::Begin("pane");
        plugin_setup_pane("p", true, doc, {{"cam1", "Porch"}}, ui,
                          [this](const string&, const string& c) { sent.push_back(c); return answer; }, main_window_fonts{});
        ImGui::End();
        ImGui::Render();
    }

    bool drawn(const string& where) const { return ui.where.count(where) > 0; }

    // A click on a control the pane drew ("<key>|<label>", plugin_setup_ui::where), then frames to show what follows.
    void click(const string& where)
    {
        auto w = ui.where.at(where);
        click(ImVec2(w.first, w.second));
    }
    void click(ImVec2 at)
    {
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(at.x, at.y);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        io.AddMousePosEvent(-1.0f, -1.0f);
        frame();
    }
};

// Types into a field: a click to focus it, the characters, then a frame.
void _type(headless_pane& p, const string& field, const string& chars)
{
    p.click(field);
    ImGui::GetIO().AddInputCharactersUTF8(chars.c_str());
    p.frame();
    p.frame();
}

}

void test_plugin_setup_pane::test_reading_the_setup()
{
    auto d = parse_setup_pane_doc(_doc());
    RTF_ASSERT(d.has && d.understood);
    RTF_ASSERT_EQUAL(d.setup.settings.size(), (size_t)7);
    RTF_ASSERT_EQUAL(d.setup.actions.size(), (size_t)2);
    RTF_ASSERT(d.state["values"]["broker"] == "mqtt://10.0.0.2");
    // No state: null. Another major: kept, not understood. Not a setup at all: nothing.
    RTF_ASSERT(parse_setup_pane_doc(_doc(nullptr)).state.is_null());
    auto other = parse_setup_pane_doc(_doc(STATE, "2.0", json{{"widgets", json::array()}}));
    RTF_ASSERT(other.has && !other.understood);
    RTF_ASSERT(!parse_setup_pane_doc("").has);
    RTF_ASSERT(!parse_setup_pane_doc(R"({"setup": {}})").has);
    RTF_ASSERT(!parse_setup_pane_doc(R"({"setup_api": "1.0", "setup": {"settings": [{"id": "Bad"}]}})").has);
}

void test_plugin_setup_pane::test_values_and_options_from_the_state()
{
    auto d = parse_setup_pane_doc(_doc());
    RTF_ASSERT(setup_state_value(d.state, "broker", "") == "mqtt://10.0.0.2");
    RTF_ASSERT(setup_state_value(d.state, "mode", "cam1") == "live");
    RTF_ASSERT(setup_state_value(d.state, "mode", "cam2").is_null());
    RTF_ASSERT(setup_state_value(json(), "broker", "").is_null());
    // The state's options with a value and a name, their words kept.
    auto o = setup_options(_setting(d, "mode"), "mode", d.state, "cam1");
    RTF_ASSERT_EQUAL(o.size(), (size_t)2);
    RTF_ASSERT(o[0].value == "live" && o[0].name == "Live" && o[0].cost == "A little CPU" && o[0].warn);
    RTF_ASSERT(o[1].value == "off" && !o[1].warn);
    RTF_ASSERT(setup_options(_setting(d, "mode"), "mode", d.state, "cam2").empty());
    // A group's field's from "<group>.<field>".
    const auto& hooks = _setting(d, "hooks");
    auto f = setup_options(hooks.fields[1], "events", d.state, "", "hooks");
    RTF_ASSERT(f.size() == 1 && f[0].value == "ring");
}

void test_plugin_setup_pane::test_group_items_and_typed_values()
{
    auto d = parse_setup_pane_doc(_doc());
    auto items = setup_group_items(d.state, "hooks", "");
    RTF_ASSERT_EQUAL(items.size(), (size_t)1);
    RTF_ASSERT(items[0].id == "h1" && items[0].label == "Home" && items[0].summary == "10.0.0.9");
    RTF_ASSERT(setup_group_items(json(), "hooks", "").empty());

    RTF_ASSERT_EQUAL(setup_value_text(json("x")), string("x"));
    RTF_ASSERT_EQUAL(setup_value_text(json(60)), string("60"));
    RTF_ASSERT_EQUAL(setup_value_text(json(true)), string(""));
    json v;
    RTF_ASSERT(setup_value_from_text(_setting(d, "quality"), "45", v) && v == 45);
    RTF_ASSERT(!setup_value_from_text(_setting(d, "quality"), "abc", v));
    RTF_ASSERT(!setup_value_from_text(_setting(d, "quality"), "", v));
    RTF_ASSERT(setup_value_from_text(_setting(d, "broker"), "45", v) && v == "45");
    // A pattern's hint only when no help says what it wants.
    RTF_ASSERT_EQUAL(setup_refusal_hint(_setting(d, "prefix"), ""), string("Use only lower-case letters and /."));
    // A pattern that is one set of characters is put in words; any other is shown as it is.
    RTF_ASSERT_EQUAL(setup_pattern_hint("[a-z/]*"), string("Use only lower-case letters and /."));
    RTF_ASSERT_EQUAL(setup_pattern_hint("[A-Z0-9 ]+"), string("Use only upper-case letters, digits and spaces."));
    RTF_ASSERT_EQUAL(setup_pattern_hint("[a-z.,]*"), string("Use only lower-case letters, dots and commas."));
    // A counted pattern says how many too.
    RTF_ASSERT_EQUAL(setup_pattern_hint("[0-9]{4}"), string("Use only digits. It has to be 4 characters long."));
    RTF_ASSERT_EQUAL(setup_pattern_hint("^[A-Za-z0-9_-]{1,32}$"), string("Use only letters, digits, _ and -. It has to be 1 to 32 characters long."));
    RTF_ASSERT_EQUAL(setup_pattern_hint("[a-z]{2,}"), string("Use only lower-case letters. It has to be at least 2 characters long."));
    RTF_ASSERT_EQUAL(setup_pattern_hint("[a-z]{0,8}"), string("Use only lower-case letters. It has to be at most 8 characters long."));
    RTF_ASSERT_EQUAL(setup_pattern_hint("[a-z]{1}"), string("Use only lower-case letters. It has to be 1 character long."));
    RTF_ASSERT_EQUAL(setup_pattern_hint("[a-z]{0,}"), string("Use only lower-case letters."));
    for(const char* p : {"[a-f0-9]+", "[^a-z]*", "[a-z]+@[a-z]+", "[a-z\\d]*", "[a-z]{,3}", "[a-z]{3,1}", "[a-z]{0}", "[a-z\xc3\xa9]*", "[]", "(a|b)*", ""})
        RTF_ASSERT_EQUAL(setup_pattern_hint(p), string(""));
    // A pattern that can't be put in words is never shown: a regex is nothing to show someone filling in a setting.
    auto other = _setting(d, "prefix");
    for(const char* p : {"[a-z]+/[a-z]+", "[a-z\xc3\xa9]*", "(a|b)*", "\\d{4}"})
    {
        other.pattern = p;
        RTF_ASSERT_EQUAL(setup_refusal_hint(other, ""), string("Check the plugin's instructions for what it accepts."));
    }
    RTF_ASSERT_EQUAL(setup_refusal_hint(_setting(d, "prefix"), "Letters and /"), string(""));
    RTF_ASSERT_EQUAL(setup_refusal_hint(_setting(d, "broker"), ""), string(""));
}

void test_plugin_setup_pane::test_the_changes()
{
    json v = "off";
    RTF_ASSERT(json::parse(setup_change("set", "mode", "cam1", "", &v)) == (json{{"set", "mode"}, {"camera", "cam1"}, {"value", "off"}}));
    RTF_ASSERT(json::parse(setup_change("do", "test", "")) == (json{{"do", "test"}}));
    RTF_ASSERT(json::parse(setup_change("remove", "hooks", "", "h1")) == (json{{"remove", "hooks"}, {"item", "h1"}}));
    json n = nullptr;
    RTF_ASSERT(json::parse(setup_change("set", "password", "", "", &n)) == (json{{"set", "password"}, {"value", nullptr}}));
}

void test_plugin_setup_pane::test_a_switch_sends_at_once()
{
    headless_pane p;
    p.frame();
    RTF_ASSERT(p.drawn(":snapshots|Send pictures"));
    p.click(":snapshots|Send pictures");
    RTF_ASSERT_EQUAL(p.sent.size(), (size_t)1);
    RTF_ASSERT(json::parse(p.sent[0]) == (json{{"set", "snapshots"}, {"value", false}}));
    RTF_ASSERT_EQUAL(p.ui.note[":snapshots"], string("Sent."));
}

void test_plugin_setup_pane::test_a_typed_value_waits_for_save()
{
    headless_pane p;
    p.frame();
    // Nothing changed: no Save.
    RTF_ASSERT(!p.drawn(":prefix|Save"));
    _type(p, ":prefix|field", "/x");
    RTF_ASSERT(p.sent.empty());
    RTF_ASSERT(p.drawn(":prefix|Save"));
    p.click(":prefix|Save");
    RTF_ASSERT_EQUAL(p.sent.size(), (size_t)1);
    RTF_ASSERT(json::parse(p.sent[0]) == (json{{"set", "prefix"}, {"value", "revere/x"}}));
    RTF_ASSERT_EQUAL(p.ui.note[":prefix"], string("Sent."));
    // Sent: no Save while it waits for the plugin, then the plugin's own value shows again.
    RTF_ASSERT(!p.drawn(":prefix|Save"));
    p.frame(2.0f);
    p.frame();
    RTF_ASSERT(p.ui.text.count(":prefix") == 0);

    // A number: sent as one.
    _type(p, ":quality|field", "5");
    p.click(":quality|Save");
    RTF_ASSERT(json::parse(p.sent.back()) == (json{{"set", "quality"}, {"value", 605}}));
}

void test_plugin_setup_pane::test_a_refusal_says_why()
{
    headless_pane p;
    p.answer = {false, 400, "topic prefix doesn't match its pattern"};
    p.frame();
    _type(p, ":prefix|field", "!");
    p.click(":prefix|Save");
    RTF_ASSERT_EQUAL(p.ui.note[":prefix"], string("Topic prefix doesn't match its pattern. Use only lower-case letters and /."));
    RTF_ASSERT(p.ui.note_bad[":prefix"]);
    // Kept to be corrected, and Save is still there.
    RTF_ASSERT_EQUAL(p.ui.text[":prefix"], string("revere!"));
    RTF_ASSERT(p.drawn(":prefix|Save"));
    // Refused for something else (too many at once): no pattern hint.
    p.answer = {false, 429, "too many changes at once; try again in a moment"};
    p.click(":prefix|Save");
    RTF_ASSERT_EQUAL(p.ui.note[":prefix"], string("Too many changes at once; try again in a moment."));
}

void test_plugin_setup_pane::test_an_action_that_asks_first()
{
    headless_pane p;
    p.frame();
    // A camera's action, under the camera: nothing sent until it's confirmed, and Cancel sends nothing.
    p.click("cam1:unpair|Remove from Apple Home");
    RTF_ASSERT(p.sent.empty());
    RTF_ASSERT(p.drawn("cam1:unpair|ask:Cancel"));
    p.click("cam1:unpair|ask:Cancel");
    RTF_ASSERT(p.sent.empty());
    RTF_ASSERT(p.ui.asking.empty());
    p.click("cam1:unpair|Remove from Apple Home");
    p.click("cam1:unpair|ask:Remove from Apple Home");
    RTF_ASSERT_EQUAL(p.sent.size(), (size_t)1);
    RTF_ASSERT(json::parse(p.sent[0]) == (json{{"do", "unpair"}, {"camera", "cam1"}}));
    // One that doesn't ask: sent at once. A group item's Remove asks too.
    p.click(":test|Send a test message");
    RTF_ASSERT(json::parse(p.sent.back()) == (json{{"do", "test"}}));
    p.click(":hooks|Remove:h1");
    RTF_ASSERT_EQUAL(p.sent.size(), (size_t)2);
    p.click(":hooks|ask:Remove");
    RTF_ASSERT(json::parse(p.sent.back()) == (json{{"remove", "hooks"}, {"item", "h1"}}));
    // Clearing a secret asks, then sends null.
    p.click(":password|Clear");
    RTF_ASSERT_EQUAL(p.sent.size(), (size_t)3);
    p.click(":password|ask:Clear");
    RTF_ASSERT(json::parse(p.sent.back()) == (json{{"set", "password"}, {"value", nullptr}}));
}

void test_plugin_setup_pane::test_typed_again_after_sending_is_kept()
{
    headless_pane p;
    p.frame();
    _type(p, ":prefix|field", "/a");
    p.click(":prefix|Save");
    // Typed again before the plugin has had time to take the first: that's a new draft, Save is back, and it stays.
    _type(p, ":prefix|field", "b");
    RTF_ASSERT_EQUAL(p.ui.text[":prefix"], string("revere/ab"));
    RTF_ASSERT(p.drawn(":prefix|Save"));
    // Out of the field (while it's being edited, ImGui keeps its own text), then past the wait.
    p.click(ImVec2(880.0f, 1990.0f));
    p.frame(2.0f);
    p.frame();
    RTF_ASSERT_EQUAL(p.ui.text[":prefix"], string("revere/ab"));
    RTF_ASSERT(p.drawn(":prefix|Save"));
}

void test_plugin_setup_pane::test_a_secret_is_never_shown_from_the_state()
{
    // A plugin isn't to keep a secret in its state (r_plugin_setup.h), but one that does still never has it shown.
    json leaky = STATE;
    leaky["values"]["password"] = "hunter2-from-state";
    headless_pane p;
    p.doc = _doc(leaky);
    p.frame();
    // Focused, the field's own edit buffer is what it was given: nothing.
    p.click(":password|field");
    const auto& edit = ImGui::GetCurrentContext()->InputTextState;
    RTF_ASSERT(edit.ID != 0);
    RTF_ASSERT_EQUAL(edit.CurLenA, 0);
    RTF_ASSERT(edit.InitialTextA.Size <= 1);
    // What's typed starts from nothing, and there was nothing to save before it.
    RTF_ASSERT(p.ui.text.count(":password") == 0);
    ImGui::GetIO().AddInputCharactersUTF8("n");
    p.frame();
    p.frame();
    RTF_ASSERT_EQUAL(p.ui.text[":password"], string("n"));
    p.click(":password|Save");
    RTF_ASSERT(json::parse(p.sent.back()) == (json{{"set", "password"}, {"value", "n"}}));
}
