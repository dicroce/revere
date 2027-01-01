#ifndef revere_plugin_setup_pane_h
#define revere_plugin_setup_pane_h

// A plugin's settings in the desktop's plugin pane, drawn from its setup declaration (r_vss/r_plugin_setup.h), as the
// web UI's Settings draws them (webui/src/components/PluginSettings.vue). Included by main_window.h, after the plugin
// status lines it borrows from (plugin_choice_rows, flow_row, styled_button).
//
// Changes go to r_system_plugin_host::change_plugin_setup from this recorder, so a setting that says "remote": false
// may be changed here. revere checks each one and answers at once: queued, or refused with its reason.

#include "r_vss/r_plugin_setup.h"
#include "r_vss/r_system_plugin_host.h"
#include "r_utils/3rdparty/json/json.h"
#include "plugin_setup_ui.h"
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace revere
{

// GET /system_plugin_setup's answer (r_system_plugin_host::get_plugin_setup), read for drawing.
struct setup_pane_doc
{
    bool has {false};            // the plugin declares a setup
    bool understood {false};     // in a setup_api major this revere reads
    r_vss::r_plugin_setup setup;
    nlohmann::json state;        // the plugin's state; null when it has none
};

inline setup_pane_doc parse_setup_pane_doc(const std::string& text)
{
    setup_pane_doc d;
    auto j = nlohmann::json::parse(text, nullptr, false);
    if(!j.is_object() || !j.contains("setup") || !j["setup"].is_object() || !j.contains("setup_api") || !j["setup_api"].is_string())
        return d;
    try
    {
        d.setup = r_vss::parse_plugin_setup(j["setup_api"].get<std::string>(), j["setup"].dump());
    }
    catch(const std::exception&)
    {
        return d;   // the host loaded it, so this doesn't happen; drawn as nothing if it does
    }
    d.has = true;
    d.understood = d.setup.understood;
    d.state = j.contains("state") && j["state"].is_object() ? j["state"] : nlohmann::json();
    return d;
}

// Where a setting's value and options are in the state: the plugin's, or the camera's.
inline const nlohmann::json& setup_scope(const nlohmann::json& state, const std::string& camera)
{
    static const nlohmann::json none = nlohmann::json::object();
    if(!state.is_object())
        return none;
    if(camera.empty())
        return state;
    auto c = state.find("cameras");
    if(c == state.end() || !c->is_object())
        return none;
    auto it = c->find(camera);
    return it != c->end() && it->is_object() ? *it : none;
}

// A setting's value now: null when the state doesn't say.
inline nlohmann::json setup_state_value(const nlohmann::json& state, const std::string& id, const std::string& camera)
{
    const auto& s = setup_scope(state, camera);
    auto v = s.find("values");
    if(v == s.end() || !v->is_object() || !v->contains(id))
        return nullptr;
    return (*v)[id];
}

// A choice's options: the declared ones, or the state's (for a group's field, under "<group>.<field>").
inline std::vector<plugin_choice_option> setup_options(const r_vss::r_setup_value& v, const std::string& id, const nlohmann::json& state,
                                                      const std::string& camera, const std::string& group = std::string())
{
    std::vector<plugin_choice_option> out;
    if(!v.options_from_state)
    {
        for(const auto& o : v.options)
            out.push_back({o.value, o.name, std::string(), std::string(), false});
        return out;
    }
    const auto& s = setup_scope(state, camera);
    auto opts = s.find("options");
    if(opts == s.end() || !opts->is_object())
        return out;
    auto list = opts->find(group.empty() ? id : group + "." + id);
    if(list == opts->end() || !list->is_array())
        return out;
    auto str = [](const nlohmann::json& o, const char* k) { return o.contains(k) && o[k].is_string() ? o[k].get<std::string>() : std::string(); };
    for(const auto& o : *list)
    {
        if(!o.is_object() || str(o, "value").empty() || str(o, "name").empty())
            continue;
        out.push_back({str(o, "value"), str(o, "name"), str(o, "subtitle"), str(o, "cost"), o.contains("warn") && o["warn"].is_boolean() && o["warn"].get<bool>()});
    }
    return out;
}

struct setup_group_item
{
    std::string id;
    std::string label;
    std::string summary;
};

// A group's items, as the state lists them: [{id, label, summary}]. One without an id isn't one.
inline std::vector<setup_group_item> setup_group_items(const nlohmann::json& state, const std::string& id, const std::string& camera)
{
    std::vector<setup_group_item> out;
    auto v = setup_state_value(state, id, camera);
    if(!v.is_array())
        return out;
    auto str = [](const nlohmann::json& o, const char* k) { return o.contains(k) && o[k].is_string() ? o[k].get<std::string>() : std::string(); };
    for(const auto& i : v)
    {
        if(!i.is_object() || str(i, "id").empty())
            continue;
        auto label = str(i, "label");
        out.push_back({str(i, "id"), label.empty() ? str(i, "id") : label, str(i, "summary")});
    }
    return out;
}

// A typed field's text for a value: a string as it is, a number as JSON writes it, anything else empty.
inline std::string setup_value_text(const nlohmann::json& v)
{
    if(v.is_string())
        return v.get<std::string>();
    if(v.is_number())
        return v.dump();
    return std::string();
}

// What a typed field's text sends: a number for a number setting (false when the text isn't one), else the text.
inline bool setup_value_from_text(const r_vss::r_setup_value& v, const std::string& text, nlohmann::json& out)
{
    if(v.type != r_vss::r_setup_type::number)
    {
        out = text;
        return true;
    }
    auto t = nlohmann::json::parse(text, nullptr, false);
    if(!t.is_number())
        return false;
    out = t;
    return true;
}

// The change for revere: {"<kind>": id, "camera"?, "item"?, "value"?}, as r_plugin_setup.h has it.
inline std::string setup_change(const std::string& kind, const std::string& id, const std::string& camera,
                                const std::string& item = std::string(), const nlohmann::json* value = nullptr)
{
    nlohmann::json c;
    c[kind] = id;
    if(!camera.empty())
        c["camera"] = camera;
    if(!item.empty())
        c["item"] = item;
    if(value)
        c["value"] = *value;
    return c.dump();
}

// How long a sent value is kept in its field before the plugin's own value shows again.
constexpr double SETUP_SENT_HOLD_S = 1.5;

namespace setup_pane_detail
{

inline std::string key_of(const std::string& id, const std::string& camera) { return camera + ":" + id; }

// Keeps where the item just drawn is (plugin_setup_ui::where).
inline void mark(plugin_setup_ui& ui, const std::string& key, const std::string& label)
{
    auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ui.where[key + "|" + label] = {(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
}

// "This recorder only", small and quiet in a thin box, after a name or a button: boxed so that it reads as a tag and
// not as more of the words beside it, and fainter than the buttons' outlines so that it doesn't read as one of them.
inline void recorder_only_tag()
{
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Text, r_ui_utils::theme::text_tertiary);
    // The spaces are the box's padding: as text, it sits on the line's baseline beside a name or a button alike.
    ImGui::TextUnformatted("  This recorder only  ");
    ImGui::PopStyleColor();
    auto a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
    ImGui::GetWindowDrawList()->AddRect(ImVec2(a.x, a.y - 1.0f), ImVec2(b.x, b.y + 1.0f), ImGui::GetColorU32(r_ui_utils::theme::border_subtle), ImGui::GetStyle().FrameRounding);
    if(ImGui::IsItemHovered())
        ImGui::SetTooltip("Changed on this recorder only, never from the Revere app");
}

// A ghost button with a faint outline. In a list where most lines are labels, a bare ghost reads as one more label.
inline bool outlined_button(main_window_detail::flow_row& row, const char* label, main_window_detail::button_kind kind)
{
    using namespace r_ui_utils::theme;
    const bool pressed = main_window_detail::flow_button(row, label, kind);
    const bool danger = kind == main_window_detail::button_kind::ghost_destructive;
    ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
                                        ImGui::GetColorU32(danger ? with_alpha(status_danger_text, 0.3f) : border_default), ImGui::GetStyle().FrameRounding);
    return pressed;
}

inline void name_line(const std::string& name, bool recorder_only, const std::string& help)
{
    main_window_detail::wrapped_text(r_ui_utils::theme::text_primary, name);
    if(recorder_only)
        recorder_only_tag();
    if(!help.empty())
        main_window_detail::wrapped_text(r_ui_utils::theme::text_tertiary, help);
}

// A text field over a std::string, at most max_chars long (bytes, as ImGui counts; revere counts characters again).
inline bool text_field(const char* id, std::string& value, size_t max_chars, ImGuiInputTextFlags flags = 0, const char* hint = nullptr)
{
    std::vector<char> buf(std::max<size_t>(max_chars, value.size()) * 4 + 1, '\0');
    std::copy(value.begin(), value.end(), buf.begin());
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 7.0f));
    ImGui::SetNextItemWidth(std::min(360.0f, ImGui::GetContentRegionAvail().x));
    bool changed = hint ? ImGui::InputTextWithHint(id, hint, buf.data(), buf.size(), flags) : ImGui::InputText(id, buf.data(), buf.size(), flags);
    main_window_detail::field_focus();
    ImGui::PopStyleVar();
    if(changed)
        value = buf.data();
    return changed;
}

// The inline question: its words, then Cancel and the button that does it. True when it's confirmed.
inline bool question(plugin_setup_ui& ui, const std::string& asked, const std::string& words, const char* label, bool danger)
{
    if(ui.asking != asked)
        return false;
    main_window_detail::wrapped_text(r_ui_utils::theme::text_secondary, words);
    main_window_detail::flow_row row;
    const auto key = asked.substr(0, asked.find('|'));
    // Its own ID scope: its button often has the action's own label, which would otherwise be the same item.
    ImGui::PushID("question");
    bool cancel = main_window_detail::flow_button(row, "Cancel");
    mark(ui, key, "ask:Cancel");
    bool yes = main_window_detail::flow_button(row, label, danger ? main_window_detail::button_kind::destructive : main_window_detail::button_kind::primary);
    mark(ui, key, std::string("ask:") + label);
    ImGui::PopID();
    if(cancel || yes)
        ui.asking.clear();
    return yes;
}

inline void result_line(const plugin_setup_ui& ui, const std::string& key)
{
    auto n = ui.note.find(key);
    if(n == ui.note.end() || n->second.empty())
        return;
    auto bad = ui.note_bad.find(key);
    main_window_detail::wrapped_text(bad != ui.note_bad.end() && bad->second ? r_ui_utils::theme::status_danger_text : r_ui_utils::theme::text_tertiary, n->second);
}

}

using setup_change_fn = std::function<r_vss::r_plugin_setup_result(const std::string& plugin, const std::string& change)>;

// Sends one change and keeps what it came to under its key. hint: added to a refusal of a typed value.
inline bool setup_send(plugin_setup_ui& ui, const setup_change_fn& change, const std::string& plugin, const std::string& key,
                       const std::string& change_json, const std::string& hint = std::string())
{
    auto r = change ? change(plugin, change_json) : r_vss::r_plugin_setup_result{false, 404, "revere can't change it from here"};
    if(r.queued)
    {
        ui.note[key] = "Sent.";
        ui.note_bad[key] = false;
        return true;
    }
    auto e = r.error.empty() ? std::string("that couldn't be changed") : r.error;
    e[0] = (char)toupper((unsigned char)e[0]);
    if(e.back() != '.')
        e += '.';
    // The hint is for what the check refused (400), not for an off plugin or too many changes.
    ui.note[key] = hint.empty() || r.status != 400 ? e : e + " " + hint;
    ui.note_bad[key] = true;
    return false;
}

// A pattern that is one set of characters, repeated ("[a-z0-9/]{1,32}"), as what to type: "Use only lower-case
// letters, digits and /. It has to be 1 to 32 characters long." Empty for any other pattern, which isn't shown: a
// regex is nothing to show someone filling in a setting. The web page words it the same way (patternHint in pluginSetup.js).
inline std::string setup_pattern_hint(const std::string& pattern)
{
    std::string p = pattern;
    if(!p.empty() && p.front() == '^')
        p.erase(0, 1);
    if(!p.empty() && p.back() == '$')
        p.pop_back();
    const auto close = p.find(']');
    if(p.empty() || p[0] != '[' || close == std::string::npos || close < 2)
        return std::string();
    std::string set = p.substr(1, close - 1);
    const std::string count = p.substr(close + 1);
    if(set.find_first_of("\\^[") != std::string::npos)
        return std::string();
    // Plain ASCII only: anything else is more than one byte, and isn't one character here.
    for(unsigned char c : set)
        if(c < 0x20 || c > 0x7e)
            return std::string();
    // How many of them: nothing, "*", "+", or "{n}", "{n,}", "{n,m}".
    bool counted = false, open_ended = false;
    unsigned long least = 0, most = 0;
    if(!count.empty() && count != "*" && count != "+")
    {
        if(count.size() < 3 || count.front() != '{' || count.back() != '}')
            return std::string();
        const std::string in = count.substr(1, count.size() - 2);
        const auto comma = in.find(',');
        const std::string a = in.substr(0, comma), b = comma == std::string::npos ? std::string() : in.substr(comma + 1);
        auto digits = [](const std::string& t) { return t.size() <= 6 && t.find_first_not_of("0123456789") == std::string::npos; };
        if(a.empty() || !digits(a) || !digits(b))
            return std::string();
        counted = true;
        least = std::stoul(a);
        open_ended = comma != std::string::npos && b.empty();
        most = comma == std::string::npos ? least : open_ended ? 0 : std::stoul(b);
        if(!open_ended && (most < least || most == 0))
            return std::string();
    }
    std::vector<std::string> names;
    auto take = [&](const char* range) {
        const auto at = set.find(range);
        if(at == std::string::npos)
            return false;
        set.erase(at, 3);
        return true;
    };
    const bool lower = take("a-z"), upper = take("A-Z");
    if(lower && upper)
        names.push_back("letters");
    else if(lower)
        names.push_back("lower-case letters");
    else if(upper)
        names.push_back("upper-case letters");
    if(take("0-9"))
        names.push_back("digits");
    // What's left is single characters. A '-' between two of them would be another range: not worded here.
    for(size_t i = 1; i + 1 < set.size(); ++i)
        if(set[i] == '-')
            return std::string();
    // The ones that would read as the sentence's own punctuation are named.
    for(char c : set)
        names.push_back(c == ' ' ? std::string("spaces") : c == '.' ? std::string("dots") : c == ',' ? std::string("commas") : std::string(1, c));
    std::string hint = "Use only ";
    for(size_t i = 0; i < names.size(); ++i)
        hint += (i == 0 ? "" : i + 1 == names.size() ? " and " : ", ") + names[i];
    hint += ".";
    // How many, when the pattern counts them: without it "Use only digits." wouldn't help someone who typed three of four.
    auto chars = [](unsigned long n) { return std::to_string(n) + (n == 1 ? " character" : " characters"); };
    if(counted && open_ended)
        hint += least > 0 ? " It has to be at least " + chars(least) + " long." : std::string();
    else if(counted && most == least)
        hint += " It has to be " + chars(least) + " long.";
    else if(counted && least == 0)
        hint += " It has to be at most " + chars(most) + " long.";
    else if(counted)
        hint += " It has to be " + std::to_string(least) + " to " + chars(most) + " long.";
    return hint;
}

// What to add to a refused typed value, when it has a pattern and no help says what it wants: what it may hold, in
// words when the pattern is simple enough to say, else where to look for what it accepts, never the
// pattern itself.
inline std::string setup_refusal_hint(const r_vss::r_setup_value& v, const std::string& help)
{
    if(!help.empty() || v.pattern.empty())
        return std::string();
    const auto hint = setup_pattern_hint(v.pattern);
    return hint.empty() ? std::string("Check the plugin's instructions for what it accepts.") : hint;
}

// The plugin's settings: its own, then each camera's. cameras: revere's, [(id, name)].
inline void plugin_setup_pane(const std::string& plugin, bool enabled, const std::string& setup_text,
                              const std::vector<std::pair<std::string, std::string>>& cameras, plugin_setup_ui& ui,
                              const setup_change_fn& change, const main_window_fonts& fonts)
{
    using namespace main_window_detail;
    using namespace setup_pane_detail;
    using namespace r_ui_utils::theme;
    using r_vss::r_setup_type;

    if(ui.plugin != plugin)
    {
        const bool scroll = ui.scroll_to;
        ui = plugin_setup_ui{};
        ui.plugin = plugin;
        ui.scroll_to = scroll;
    }
    if(setup_text.empty())
        return;
    if(!ui.doc || ui.doc_text != setup_text)
    {
        ui.doc_text = setup_text;
        ui.doc = std::make_shared<setup_pane_doc>(parse_setup_pane_doc(setup_text));
    }
    const auto& doc = *ui.doc;
    if(!doc.has)
        return;

    // Typed values the plugin has had time to take: its own value shows again.
    const double now = ImGui::GetTime();
    for(auto it = ui.sent_at.begin(); it != ui.sent_at.end();)
    {
        if(now - it->second >= SETUP_SENT_HOLD_S)
        {
            auto t = ui.text.find(it->first);
            if(t != ui.text.end() && t->second == ui.sent_text[it->first])
                ui.text.erase(t);
            ui.picks.erase(it->first);
            ui.sent_text.erase(it->first);
            it = ui.sent_at.erase(it);
        }
        else ++it;
    }

    ImGui::Dummy(ImVec2(0.0f, 8.0f));
    if(ui.scroll_to)
    {
        ImGui::SetScrollHereY(0.0f);
        ui.scroll_to = false;
    }
    // A small label over a rule, as the list's sections are titled.
    ImGui::PushFont(font(fonts.key_18));
    ImGui::PushStyleColor(ImGuiCol_Text, text_tertiary);
    ImGui::TextUnformatted("SETTINGS");
    ImGui::PopStyleColor();
    ImGui::PopFont();
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0.0f, 2.0f));
    if(!doc.understood)
    {
        wrapped_text(text_tertiary, "This plugin's settings need a newer Revere. Its status still shows above.");
        return;
    }
    if(!enabled)
        wrapped_text(text_tertiary, "Turn the plugin on to change its settings.");
    ImGui::BeginDisabled(!enabled);

    auto draw_setting = [&](const r_vss::r_setup_setting& s, const std::string& camera) {
        const auto key = key_of(s.id, camera);
        ImGui::PushID(key.c_str());
        const bool recorder_only = !s.remote;
        if(s.type == r_setup_type::unknown)
        {
            name_line(s.name, recorder_only, s.help);
            wrapped_text(text_tertiary, "This version of Revere can't change this setting.");
        }
        else if(s.type == r_setup_type::switch_value)
        {
            auto v = setup_state_value(doc.state, s.id, camera);
            bool on = v.is_boolean() && v.get<bool>();
            const bool toggled = ImGui::Checkbox(s.name.c_str(), &on);
            mark(ui, key, s.name);
            if(toggled)
            {
                nlohmann::json value = on;
                setup_send(ui, change, plugin, key, setup_change("set", s.id, camera, std::string(), &value));
            }
            if(recorder_only)
                recorder_only_tag();
            if(!s.help.empty())
                wrapped_text(text_tertiary, s.help);
        }
        else if(s.type == r_setup_type::choice && !s.multiple)
        {
            name_line(s.name, recorder_only, s.help);
            plugin_status_line_view line;
            line.options = setup_options(s, s.id, doc.state, camera);
            line.choice_value = setup_value_text(setup_state_value(doc.state, s.id, camera));
            if(line.options.empty())
                wrapped_text(text_tertiary, "Nothing to pick from right now.");
            auto picked = plugin_choice_rows(line);
            if(!picked.empty())
            {
                nlohmann::json value = picked;
                setup_send(ui, change, plugin, key, setup_change("set", s.id, camera, std::string(), &value));
            }
        }
        else if(s.type == r_setup_type::choice)
        {
            name_line(s.name, recorder_only, s.help);
            std::vector<std::string> now_picked;
            auto v = setup_state_value(doc.state, s.id, camera);
            if(v.is_array())
                for(const auto& x : v)
                    if(x.is_string())
                        now_picked.push_back(x.get<std::string>());
            auto& picks = ui.picks.count(key) ? ui.picks[key] : now_picked;
            std::vector<std::string> next = picks;
            for(const auto& o : setup_options(s, s.id, doc.state, camera))
            {
                bool on = std::find(next.begin(), next.end(), o.value) != next.end();
                if(ImGui::Checkbox(o.name.c_str(), &on))
                {
                    next.erase(std::remove(next.begin(), next.end(), o.value), next.end());
                    if(on)
                        next.push_back(o.value);
                    ui.picks[key] = next;
                }
            }
            if(ui.picks.count(key) && ui.picks[key] != now_picked && !ui.sent_at.count(key))
            {
                flow_row row;
                if(flow_button(row, "Save", button_kind::primary))
                {
                    nlohmann::json value = ui.picks[key];
                    if(setup_send(ui, change, plugin, key, setup_change("set", s.id, camera, std::string(), &value)))
                        ui.sent_at[key] = now;
                }
            }
        }
        else if(s.type == r_setup_type::group)
        {
            const auto items = setup_group_items(doc.state, s.id, camera);
            name_line(s.name + "  (" + std::to_string(items.size()) + " of " + std::to_string(s.max_items) + ")", recorder_only, s.help);
            if(items.empty())
                wrapped_text(text_tertiary, "None yet.");
            for(const auto& i : items)
            {
                ImGui::PushID(i.id.c_str());
                wrapped_text(text_primary, i.summary.empty() ? i.label : i.label + "  " + i.summary);
                flow_row row;
                const bool edit = outlined_button(row, "Edit", button_kind::ghost);
                mark(ui, key, "Edit:" + i.id);
                if(edit)
                {
                    ui.form = key; ui.form_item = i.id;
                    ui.form_text.clear(); ui.form_switch.clear(); ui.form_picks.clear();
                }
                const bool remove = outlined_button(row, "Remove", button_kind::ghost_destructive);
                mark(ui, key, "Remove:" + i.id);
                if(remove)
                    ui.asking = key + "|remove:" + i.id;
                if(question(ui, key + "|remove:" + i.id, "Remove " + i.label + " from " + s.name + "?", "Remove", true))
                    setup_send(ui, change, plugin, key, setup_change("remove", s.id, camera, i.id));
                ImGui::PopID();
            }
            if(ui.form == key)
            {
                if(!ui.form_item.empty())
                    wrapped_text(text_tertiary, "Fill in only what should change. Secrets left empty stay as they are.");
                for(const auto& f : s.fields)
                {
                    ImGui::PushID(f.id.c_str());
                    if(f.type == r_setup_type::switch_value)
                    {
                        bool on = ui.form_switch[f.id];
                        if(ImGui::Checkbox(f.name.c_str(), &on))
                            ui.form_switch[f.id] = on;
                    }
                    else if(f.type == r_setup_type::choice)
                    {
                        wrapped_text(text_secondary, f.name);
                        auto opts = setup_options(f, f.id, doc.state, camera, s.id);
                        auto& picks = ui.form_picks[f.id];
                        for(const auto& o : opts)
                        {
                            bool on = std::find(picks.begin(), picks.end(), o.value) != picks.end();
                            if(ImGui::Checkbox(o.name.c_str(), &on))
                            {
                                if(!f.multiple)
                                    picks.clear();
                                picks.erase(std::remove(picks.begin(), picks.end(), o.value), picks.end());
                                if(on)
                                    picks.push_back(o.value);
                            }
                        }
                    }
                    else if(f.type != r_setup_type::unknown && f.type != r_setup_type::group)
                    {
                        wrapped_text(text_secondary, f.name);
                        text_field("##field", ui.form_text[f.id], f.max_length,
                                   f.type == r_setup_type::secret ? ImGuiInputTextFlags_Password : 0);
                    }
                    ImGui::PopID();
                }
                flow_row row;
                if(flow_button(row, "Cancel", button_kind::normal))
                    ui.form.clear();
                if(flow_button(row, ui.form_item.empty() ? "Add" : "Save", button_kind::primary))
                {
                    // A new item: what was filled in. An edit: only what was filled in or ticked, a secret left empty kept.
                    nlohmann::json value = nlohmann::json::object();
                    bool ok = true;
                    for(const auto& f : s.fields)
                    {
                        if(f.type == r_setup_type::switch_value)
                        {
                            if(ui.form_switch.count(f.id))
                                value[f.id] = ui.form_switch[f.id];
                        }
                        else if(f.type == r_setup_type::choice)
                        {
                            auto it = ui.form_picks.find(f.id);
                            if(it == ui.form_picks.end())
                                continue;
                            if(f.multiple)
                                value[f.id] = it->second;
                            else if(!it->second.empty())
                                value[f.id] = it->second.front();
                        }
                        else
                        {
                            auto it = ui.form_text.find(f.id);
                            if(it == ui.form_text.end() || it->second.empty())
                                continue;
                            nlohmann::json v;
                            if(!setup_value_from_text(f, it->second, v))
                            {
                                ui.note[key] = f.name + " has to be a number.";
                                ui.note_bad[key] = true;
                                ok = false;
                                break;
                            }
                            value[f.id] = v;
                        }
                    }
                    if(ok && setup_send(ui, change, plugin, key, ui.form_item.empty() ? setup_change("add", s.id, camera, std::string(), &value)
                                                                                     : setup_change("edit", s.id, camera, ui.form_item, &value)))
                        ui.form.clear();
                }
            }
            else if(items.size() < s.max_items)
            {
                flow_row row;
                if(outlined_button(row, "Add", button_kind::ghost))
                {
                    ui.form = key; ui.form_item.clear();
                    ui.form_text.clear(); ui.form_switch.clear(); ui.form_picks.clear();
                }
            }
        }
        else
        {
            // text, secret, number: typed, then Save once it differs. A secret never shows, and offers Clear.
            name_line(s.name, recorder_only, s.help);
            const bool secret = s.type == r_setup_type::secret;
            const std::string current = secret ? std::string() : setup_value_text(setup_state_value(doc.state, s.id, camera));
            std::string shown = ui.text.count(key) ? ui.text[key] : current;
            const bool typed = text_field("##value", shown, s.max_length, secret ? ImGuiInputTextFlags_Password : 0, secret ? "Enter a new value" : nullptr);
            mark(ui, key, "field");
            if(typed)
                ui.text[key] = shown;
            // Typed again after sending: a new draft, so Save is back (and the old send no longer clears it).
            const bool resent_pending = ui.sent_at.count(key) && ui.sent_text[key] == shown;
            const bool changed = ui.text.count(key) && !resent_pending && (secret ? !shown.empty() : shown != current);
            flow_row row;
            const bool save = changed && flow_button(row, "Save", button_kind::primary);
            if(changed)
                mark(ui, key, "Save");
            else
                ui.where.erase(key + "|Save");
            if(save)
            {
                nlohmann::json value;
                if(!setup_value_from_text(s, shown, value))
                {
                    ui.note[key] = "Enter a number.";
                    ui.note_bad[key] = true;
                }
                else if(setup_send(ui, change, plugin, key, setup_change("set", s.id, camera, std::string(), &value), setup_refusal_hint(s, s.help)))
                {
                    ui.sent_at[key] = now;
                    ui.sent_text[key] = shown;
                }
            }
            const bool clear = secret && outlined_button(row, "Clear", button_kind::ghost);
            if(secret)
                mark(ui, key, "Clear");
            if(clear)
                ui.asking = key + "|clear";
            if(secret)
            {
                std::string what = s.name;
                for(auto& c : what) c = (char)tolower((unsigned char)c);
                if(question(ui, key + "|clear", "Clear the " + what + " saved on this recorder?", "Clear", true))
                {
                    nlohmann::json value = nullptr;
                    setup_send(ui, change, plugin, key, setup_change("set", s.id, camera, std::string(), &value));
                    ui.text.erase(key);
                }
            }
        }
        result_line(ui, key);
        ImGui::Dummy(ImVec2(0.0f, 6.0f));
        ImGui::PopID();
    };

    auto draw_action = [&](const r_vss::r_setup_action& a, const std::string& camera) {
        const auto key = key_of(a.id, camera);
        ImGui::PushID(key.c_str());
        const auto kind = a.danger ? button_kind::ghost_destructive : button_kind::ghost;
        bool pressed = false;
        // One that takes a value: its name over the field, and the button sends what's in it. One that takes none: the
        // button heads it. Either way its tag is beside it. (Actions have no help in setup_api 1.0.)
        if(a.takes_value)
        {
            name_line(a.name, !a.remote, std::string());
            text_field("##value", ui.text[key], a.value.max_length);
            flow_row row;
            pressed = outlined_button(row, a.name.c_str(), kind);
            mark(ui, key, a.name);
        }
        else
        {
            flow_row row;
            pressed = outlined_button(row, a.name.c_str(), kind);
            mark(ui, key, a.name);
            if(!a.remote)
                recorder_only_tag();
        }
        auto run = [&]() {
            nlohmann::json value;
            if(a.takes_value && !setup_value_from_text(a.value, ui.text[key], value))
            {
                ui.note[key] = "Enter a number.";
                ui.note_bad[key] = true;
                return;
            }
            setup_send(ui, change, plugin, key, setup_change("do", a.id, camera, std::string(), a.takes_value ? &value : nullptr));
        };
        if(pressed)
        {
            if(a.confirm.empty())
                run();
            else
                ui.asking = key + "|do";
        }
        if(question(ui, key + "|do", a.confirm, a.name.c_str(), a.danger))
            run();
        result_line(ui, key);
        ImGui::Dummy(ImVec2(0.0f, 6.0f));
        ImGui::PopID();
    };

    for(const auto& s : doc.setup.settings)
        if(s.scope == r_vss::r_setup_scope::plugin)
            draw_setting(s, std::string());
    for(const auto& a : doc.setup.actions)
        if(a.scope == r_vss::r_setup_scope::plugin)
            draw_action(a, std::string());

    bool any_camera = false;
    for(const auto& s : doc.setup.settings) any_camera = any_camera || s.scope == r_vss::r_setup_scope::camera;
    for(const auto& a : doc.setup.actions) any_camera = any_camera || a.scope == r_vss::r_setup_scope::camera;
    if(any_camera)
    {
        for(const auto& cam : cameras)
        {
            ImGui::Dummy(ImVec2(0.0f, 4.0f));
            ImGui::PushFont(font(fonts.key_22, true));
            wrapped_text(text_primary, cam.second.empty() ? cam.first : cam.second);
            ImGui::PopFont();
            ImGui::Indent(12.0f);
            for(const auto& s : doc.setup.settings)
                if(s.scope == r_vss::r_setup_scope::camera)
                    draw_setting(s, cam.first);
            for(const auto& a : doc.setup.actions)
                if(a.scope == r_vss::r_setup_scope::camera)
                    draw_action(a, cam.first);
            ImGui::Unindent(12.0f);
        }
    }
    ImGui::EndDisabled();
}

// Opens a plugin's settings from elsewhere (the Plugins window's Settings): selects the plugin, and its pane scrolls
// to the settings once.
inline void open_plugin_settings(main_window_state& state, const std::string& plugin_name)
{
    state.selected_plugin = plugin_name;
    state.setup_ui.scroll_to = true;
}

}

#endif
