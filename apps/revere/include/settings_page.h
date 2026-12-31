#ifndef __revere_settings_page_h
#define __revere_settings_page_h

#include "dialogs.h"
#include "r_vss/r_network_access.h"
#include <array>
#include <cctype>
#include <cstring>
#include <map>

// The Settings page: everything the recorder lets its owner set, in the main window's right-hand pane instead of a menu.
// One column of groups; a row is a setting's name with its state, a sentence saying what it does, and its switch or button
// at the right. A change counts at once. Where one fails, the switch goes back and the row says so. The page draws; the
// caller owns the settings and makes the changes (settings_actions).
//
// Another setting is one more row() call, another group one more group() call.

namespace revere
{

namespace settings_text
{
inline constexpr const char* title = "Settings";
inline constexpr const char* back = "Back";

inline constexpr const char* start_group = "Start and power";
inline constexpr const char* login = "Start Revere at login";
inline constexpr const char* login_help = "Revere starts in the background when you sign in to this computer.";
inline constexpr const char* login_failed_on = "Couldn't turn this on. It's still off.";
inline constexpr const char* login_failed_off = "Couldn't turn this off. It's still on.";
inline constexpr const char* login_failed_on_help = "You can add Revere to the login items in this computer's own settings.";
inline constexpr const char* login_failed_off_help = "You can take Revere out of the login items in this computer's own settings.";
inline constexpr const char* awake = "Keep this computer awake";
inline constexpr const char* awake_help = "Stops the computer from going to sleep while it's plugged in, so Revere can keep recording. The screen can still turn off. Closing a laptop's lid may stop recording.";
inline constexpr const char* awake_unavailable = "Not available here";
inline constexpr const char* awake_unavailable_help = "Revere can't keep this computer awake. Turn off sleep in the computer's power settings, or recording stops whenever it sleeps.";
inline constexpr const char* awake_refused = "This computer may still go to sleep.";
inline constexpr const char* awake_refused_help = "It turned down Revere's request to stay awake. Turn off sleep in the computer's power settings.";
inline constexpr const char* battery = "Also on battery";
inline constexpr const char* battery_help = "Keeps a laptop awake when it isn't plugged in, until the battery runs out.";

inline constexpr const char* access_group = "Access";
inline constexpr const char* network = "Local network access";
inline constexpr const char* network_help = "Open Revere in a browser, or connect with Vision, from other computers on your network. Both ask for the local web password.";
inline constexpr const char* network_changing = "Switching...";
inline constexpr const char* network_waiting = "Waiting for a password";
inline constexpr const char* network_waiting_help = "Starts as soon as you save a password below.";
inline constexpr const char* network_no_password = "Other computers can't sign in until you set a password below.";
inline constexpr const char* network_failed = "Couldn't start";
inline constexpr const char* network_failed_title = "Other computers can't connect right now.";
inline constexpr const char* network_failed_port = "Another program on this computer already uses port 8443. Close it, then try again. Recording isn't affected.";
inline constexpr const char* network_failed_not_allowed = "Windows doesn't let Revere use port 8443. Another program may have it, or Windows keeps it for itself. Recording isn't affected.";
inline constexpr const char* network_failed_encryption = "Revere couldn't set up encryption. To see why, choose View > Show log. Recording isn't affected.";
inline constexpr const char* network_failed_other = "Revere couldn't open port 8443. To see why, choose View > Show log. Recording isn't affected.";
inline constexpr const char* network_status_bar = "Local network access couldn't start";
inline constexpr const char* not_saved = "Couldn't save this change.";
inline constexpr const char* see_log = "To see why, choose View > Show log.";
inline constexpr const char* certificate_show = "Show in full";
inline constexpr const char* address = "Address";
inline constexpr const char* no_address = "This computer isn't connected to a network.";
inline constexpr const char* certificate = "Certificate";
inline constexpr const char* certificate_help = "Your browser or Vision will ask the first time. Use this number to check that it's your Revere.";
inline constexpr const char* password = "Local web password";
inline constexpr const char* password_help = "You need it to sign in from a browser, or from Vision on another computer.";
inline constexpr const char* password_set = "Set";
inline constexpr const char* password_not_set = "Not set";
inline constexpr const char* password_new_note = "Everyone has to sign in again with the new password.";
inline constexpr const char* password_remove_network = "Other computers can't sign in until you set a new one.";

inline constexpr const char* performance_group = "Performance";
inline constexpr const char* load = "Check how busy this computer is";
inline constexpr const char* load_help = "Lets plugins hold back when recording needs the computer's power.";
inline constexpr const char* load_measuring = "Checking";
inline constexpr const char* load_ok = "Not busy";
inline constexpr const char* load_busy = "Busy";
inline constexpr const char* load_high = "Overloaded";

inline constexpr const char* try_again = "Try again";
inline constexpr const char* copy = "Copy";
inline constexpr const char* copied = "Copied";
}

// What the page shows, read by the caller while the page is open.
struct settings_view
{
    bool starts_at_login {false};
    r_vss::r_keep_awake_status keep_awake;
    bool load_measured {false};
    std::string load;               // r_stream_keeper::pressure_json(), empty until there's a result
    r_vss::network_access_status network;
    std::string address;            // this computer's on its network, empty without one
    std::string fingerprint;        // the certificate's, empty when there's none
    bool password_set {false};
};

// The changes. One that can fail returns why ("" when it worked); the page keeps showing what the caller reads back.
struct settings_actions
{
    std::function<bool(bool)> set_starts_at_login;      // whether it worked
    std::function<void(const r_vss::r_keep_awake_settings&)> set_keep_awake;
    std::function<void(bool)> set_load_measured;
    std::function<std::string(bool)> set_network;       // also to try again
    std::function<std::string(const std::string&)> set_password;
    std::function<std::string()> clear_password;
    std::function<void()> leave;                        // back to what was open
};

// What's typed and open on the page; nothing here is a setting.
struct settings_page_state
{
    bool login_failed {false};
    bool login_wanted {false};      // what the failed change asked for
    std::string network_error;      // why a change wasn't saved
    std::string password_error;

    bool form_open {false};
    bool form_for_network {false};  // opened by switching network access on: saving it does that too
    bool form_focus {false};
    bool form_tried {false};
    bool confirming_remove {false};
    std::array<char, 256> password {};
    std::array<char, 256> confirm {};

    bool certificate_open {false};  // stays open until the page is left
    std::string copied;             // which Copy was clicked last, and until when it says so
    double copied_until {0.0};
    bool popup_was_open {false};    // Esc closed a menu or dialog, not this page

    // Where each switch, button and link is, by name: for the tests, which click them.
    std::map<std::string, ImVec2> places;

    void open_form(bool for_network)
    {
        close_form();
        form_open = form_focus = true;
        form_for_network = for_network;
    }

    // Also forgets what was typed.
    void close_form()
    {
        std::fill(password.begin(), password.end(), '\0');
        std::fill(confirm.begin(), confirm.end(), '\0');
        form_open = form_for_network = form_focus = form_tried = confirming_remove = false;
        password_error.clear();
    }

    // The page was left: next time it opens as if for the first time.
    void reset() { close_form(); *this = settings_page_state(); }
};

// "Now: ..." for a load result, and why when it isn't fine.
struct settings_load_view
{
    const char* text {settings_text::load_measuring};
    ImVec4 color {r_ui_utils::theme::status_neutral_text};
    ImVec4 dot {r_ui_utils::theme::status_neutral_dot};
    std::string reasons;
};

inline settings_load_view settings_load_view_of(const std::string& load_json)
{
    using namespace r_ui_utils::theme;
    settings_load_view v;
    auto j = nlohmann::json::parse(load_json, nullptr, false);
    if(!j.is_object() || !j.contains("level") || !j["level"].is_string())
        return v;
    const auto level = j["level"].get<std::string>();
    if(level == "ok")
        v = {settings_text::load_ok, status_success_text, status_success_dot, {}};
    else if(level == "elevated")
        v = {settings_text::load_busy, status_warning_text, status_warning_dot, {}};
    else if(level == "high")
        v = {settings_text::load_high, status_danger_text, status_danger_dot, {}};
    else
        return v;
    if(level != "ok" && j.contains("reasons") && j["reasons"].is_array())
        for(auto& r : j["reasons"])
            if(r.is_object() && r.contains("text") && r["text"].is_string())
            {
                // Written as part of a sentence; here each is a line of its own.
                auto text = r["text"].get<std::string>();
                if(text.empty())
                    continue;
                text[0] = (char)std::toupper((unsigned char)text[0]);
                if(text.back() != '.')
                    text += '.';
                v.reasons += (v.reasons.empty() ? "" : "\n") + text;
            }
    return v;
}

// "3F:9A:C2:71 ... 5E:08": enough to recognize it by; comparing takes all of it.
inline std::string settings_short_fingerprint(const std::string& f)
{
    return f.size() > 24 ? f.substr(0, 11) + " ... " + f.substr(f.size() - 5) : f;
}

// The whole fingerprint in lines of 32, 16, 8 or 4 pairs, whichever fits: a line never ends within a pair.
template<typename FITS_CB>
inline std::string settings_fingerprint_lines(const std::string& f, FITS_CB fits)
{
    size_t chars = 32 * 3;
    while(chars > 4 * 3 && f.size() >= chars / 2 && !fits(f.substr(0, chars)))
        chars /= 2;
    std::string lines;
    for(size_t at = 0; at < f.size(); at += chars)
        lines += (at ? "\n" : "") + f.substr(at, chars);
    return lines;
}

// Draws the page in the rest of the current window. back_to: the name of what "Back" returns to, or "".
inline void settings_page(settings_page_state& state, const settings_view& view, const settings_actions& actions, const std::string& back_to,
                          const main_window_fonts& fonts)
{
    using namespace r_ui_utils::theme;
    using namespace main_window_detail;
    namespace txt = settings_text;

    const float full_w = ImGui::GetContentRegionAvail().x;
    const float content_w = std::floor(std::min(full_w, 700.0f));
    const bool narrow = content_w < 460.0f;
    const float pad = narrow ? 12.0f : 16.0f;
    auto* dl = ImGui::GetWindowDrawList();

    auto place = [&](const std::string& name) {
        const auto lo = ImGui::GetItemRectMin(), hi = ImGui::GetItemRectMax();
        state.places[name] = ImVec2((lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f);
    };
    // Text in the accent, a click target; the keyboard reaches it too.
    auto link = [&](const std::string& id, const std::string& label) {
        const auto size = ImGui::CalcTextSize(label.c_str());
        const auto p = ImGui::GetCursorScreenPos();
        const bool clicked = invisible_button(id.c_str(), ImVec2(std::max(1.0f, size.x), std::max(1.0f, size.y)));
        place(id);
        ImGui::RenderNavHighlight(ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()), ImGui::GetItemID());
        const bool hovered = ImGui::IsItemHovered();
        if(hovered)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        dl->AddText(p, ImGui::GetColorU32(hovered ? blue_300 : text_link), label.c_str());
        return clicked;
    };
    auto button = [&](const std::string& id, const char* label, button_kind kind) {
        const bool clicked = styled_button((std::string(label) + "##" + id).c_str(), kind);
        place(id);
        return clicked;
    };
    auto small_text = [&](const ImVec4& color, const std::string& text, float width) {
        ImGui::PushFont(font(fonts.key_18));
        ImGui::PushStyleColor(ImGuiCol_Text, color);
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width);
        ImGui::TextUnformatted(text.c_str());
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        ImGui::PopFont();
    };
    auto gap = [](float h) { ImGui::Dummy(ImVec2(0.0f, h)); };

    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 4.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(12.0f, 5.0f));

    // ---- Back ----
    bool leave = false;
    {
        ImGui::PushFont(font(fonts.key_18));
        const auto p = ImGui::GetCursorScreenPos();
        const float h = ImGui::GetTextLineHeight();
        const float mid = std::floor(p.y + h * 0.5f);
        dl->AddLine(ImVec2(p.x + 7.0f, mid - 4.0f), ImVec2(p.x + 3.0f, mid), ImGui::GetColorU32(text_link), 1.5f);
        dl->AddLine(ImVec2(p.x + 3.0f, mid), ImVec2(p.x + 7.0f, mid + 4.0f), ImGui::GetColorU32(text_link), 1.5f);
        ImGui::SetCursorScreenPos(ImVec2(p.x + 14.0f, p.y));
        leave = link("##back", back_to.empty() ? std::string(txt::back) : std::string(txt::back) + " to " + back_to);
        if(!narrow)
        {
            // The key that does the same, on a little plate so it isn't read as part of the name.
            ImGui::SameLine(0.0f, 14.0f);
            const auto k = ImGui::GetCursorScreenPos();
            const auto ks = ImGui::CalcTextSize("Esc");
            dl->AddRectFilled(ImVec2(k.x, k.y - 1.0f), ImVec2(k.x + ks.x + 14.0f, k.y + ks.y + 1.0f), ImGui::GetColorU32(surface_raised));
            dl->AddText(ImVec2(k.x + 7.0f, k.y), ImGui::GetColorU32(text_tertiary), "Esc");
            ImGui::Dummy(ImVec2(ks.x + 14.0f, ks.y));
        }
        ImGui::PopFont();
    }
    gap(4.0f);
    detail_title(txt::title, std::string(), fonts);

    // A group: its name, then its rows on a card with a line between two of them. The card goes in under its rows once
    // their height is known.
    bool first_row = true;
    auto group = [&](const char* name, auto&& rows) {
        gap(first_row ? 2.0f : 12.0f);
        ImGui::PushFont(font(fonts.key_18, true));
        ImGui::TextColored(text_tertiary, "%s", upper(name).c_str());
        ImGui::PopFont();
        first_row = true;
        ImDrawListSplitter splitter;
        splitter.Split(dl, 2);
        splitter.SetCurrentChannel(dl, 1);
        const auto top = ImGui::GetCursorScreenPos();
        rows();
        const float bottom = ImGui::GetCursorScreenPos().y;
        splitter.SetCurrentChannel(dl, 0);
        dl->AddRectFilled(top, ImVec2(top.x + content_w, bottom), ImGui::GetColorU32(surface_card));
        splitter.Merge(dl);
        first_row = false;
    };

    struct state_word { std::string text; ImVec4 color; ImVec4 dot; };
    // A setting: name, state (when the switch doesn't say it already), help, its control (control_w wide, drawn by
    // control()) and what else belongs to it (more(width), under the help).
    auto row = [&](const char* name, const state_word& word, const std::string& help, float control_w, auto&& control, auto&& more, float indent = 0.0f) {
        const auto start = ImGui::GetCursorScreenPos();
        const float x = start.x + pad + indent;
        const float w = content_w - pad * 2.0f - indent;
        if(!first_row)
            dl->AddLine(ImVec2(x, start.y), ImVec2(start.x + content_w - pad, start.y), ImGui::GetColorU32(border_subtle));
        first_row = false;
        const float control_h = switch_height(fonts);
        const float y = start.y + 12.0f;

        ImFont* name_font = font(fonts.key_22, true);
        ImFont* small_font = font(fonts.key_18);
        // Beside the switch or button; a long name takes a second line in a narrow window.
        const float name_room = std::max(60.0f, control_w > 0.0f ? w - control_w - 12.0f : w);
        const auto name_size = name_font->CalcTextSizeA(name_font->FontSize, FLT_MAX, name_room, name);
        const bool one_line = name_size.y < name_font->FontSize * 1.5f;
        // First, so that in a narrow window the text starts below it, however high it is.
        float control_bottom = y;
        if(control_w > 0.0f)
        {
            ImGui::SetCursorScreenPos(ImVec2(x + w - control_w, y));
            control();
            control_bottom = ImGui::GetItemRectMax().y;
        }
        const float line_h = std::max(name_size.y, narrow ? std::max(control_h, control_bottom - y) : 0.0f);
        const float name_y = y + std::floor((line_h - name_size.y) * 0.5f);
        dl->AddText(name_font, name_font->FontSize, ImVec2(x, name_y), ImGui::GetColorU32(text_primary), name, nullptr, name_room);
        float text_y = y + line_h + (narrow ? 4.0f : 3.0f);
        if(!word.text.empty())
        {
            const float word_w = 8.0f + 6.0f + small_font->CalcTextSizeA(small_font->FontSize, FLT_MAX, 0.0f, word.text.c_str()).x;
            const bool beside = one_line && name_size.x + 12.0f + word_w + 12.0f + control_w <= w;
            const float wx = beside ? x + name_size.x + 12.0f : x;
            const float wy = beside ? name_y + std::floor((name_size.y - small_font->FontSize) * 0.5f) : text_y;
            dl->AddCircleFilled(ImVec2(wx + 4.0f, wy + small_font->FontSize * 0.5f), 4.0f, ImGui::GetColorU32(word.dot));
            dl->AddText(small_font, small_font->FontSize, ImVec2(wx + 14.0f, wy), ImGui::GetColorU32(word.color), word.text.c_str());
            if(!beside)
                text_y += small_font->FontSize + 3.0f;
        }

        ImGui::SetCursorScreenPos(ImVec2(x, text_y));
        ImGui::BeginGroup();
        small_text(text_secondary, help, narrow ? w : std::min(520.0f, w - control_w - 24.0f));
        more(w);
        ImGui::EndGroup();
        const float end = std::max({ImGui::GetItemRectMax().y, y + control_h, control_bottom});
        ImGui::SetCursorScreenPos(ImVec2(start.x, end + 13.0f));
        ImGui::Dummy(ImVec2(content_w, 0.0f));
        ImGui::SetCursorScreenPos(ImVec2(start.x, end + 13.0f));
    };
    const state_word no_word;
    auto nothing = [](float) {};
    const float sw = switch_width(fonts);
    auto toggle = [&](const std::string& id, bool on, auto&& change) {
        bool v = on;
        if(off_on_switch(id.c_str(), &v, fonts))
            change(v);
        place(id);
    };
    // A box in the row for a problem or something to do, with an optional button. True when that's clicked.
    auto note = [&](const ImVec4& background, const char* heading, const std::string& text, const char* button_label, const std::string& id, float w) {
        gap(4.0f);
        const auto p = ImGui::GetCursorScreenPos();
        const float bw = button_label ? button_size(button_label).x : 0.0f;
        const bool beside = button_label && w - bw - 40.0f >= 220.0f;
        const float text_w = w - 24.0f - (beside ? bw + 16.0f : 0.0f);
        ImDrawListSplitter splitter;
        splitter.Split(dl, 2);
        splitter.SetCurrentChannel(dl, 1);
        ImGui::SetCursorScreenPos(ImVec2(p.x + 12.0f, p.y + 9.0f));
        ImGui::BeginGroup();
        if(heading)
        {
            ImGui::PushFont(font(fonts.key_18, true));
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + text_w);
            ImGui::TextUnformatted(heading);
            ImGui::PopTextWrapPos();
            ImGui::PopFont();
        }
        small_text(text_primary, text, text_w);
        bool clicked = false;
        if(button_label && !beside)
            clicked = button(id, button_label, button_kind::normal);
        ImGui::EndGroup();
        const float bottom = ImGui::GetItemRectMax().y + 9.0f;
        if(beside)
        {
            const float bh = ImGui::GetFrameHeight();
            ImGui::SetCursorScreenPos(ImVec2(p.x + w - 12.0f - bw, p.y + std::floor((bottom - p.y - bh) * 0.5f)));
            clicked = button(id, button_label, button_kind::normal);
        }
        splitter.SetCurrentChannel(dl, 0);
        dl->AddRectFilled(p, ImVec2(p.x + w, bottom), ImGui::GetColorU32(background));
        splitter.Merge(dl);
        ImGui::SetCursorScreenPos(ImVec2(p.x, bottom));
        ImGui::Dummy(ImVec2(w, 0.0f));
        return clicked;
    };

    ImGui::PushFont(font(fonts.key_22));

    group(txt::start_group, [&]() {
        auto set_login = [&](bool on) {
            state.login_failed = !actions.set_starts_at_login(on);
            state.login_wanted = on;
        };
        row(txt::login, no_word, txt::login_help, sw, [&]() { toggle("##login", view.starts_at_login, set_login); }, [&](float w) {
            if(state.login_failed && state.login_wanted != view.starts_at_login &&
               note(status_danger_bg, state.login_wanted ? txt::login_failed_on : txt::login_failed_off, state.login_wanted ? txt::login_failed_on_help : txt::login_failed_off_help, txt::try_again, "##login_again", w))
                set_login(state.login_wanted);
        });

        const auto& awake = view.keep_awake;
        if(awake.unavailable)
        {
            row(txt::awake, {txt::awake_unavailable, status_neutral_text, status_neutral_dot}, txt::awake_unavailable_help, sw, [&]() {
                ImGui::BeginDisabled();
                toggle("##awake", false, [](bool) {});
                ImGui::EndDisabled();
            }, nothing);
            return;
        }
        auto settings = awake.settings;
        row(txt::awake, no_word, txt::awake_help, sw, [&]() {
            toggle("##awake", settings.enabled, [&](bool on) { settings.enabled = on; actions.set_keep_awake(settings); });
        }, [&](float w) {
            if(awake.settings.enabled && !awake.problem.empty())
                note(status_warning_bg, txt::awake_refused, txt::awake_refused_help, nullptr, "", w);
        });
        row(txt::battery, no_word, txt::battery_help, sw, [&]() {
            // Only means something while the one above is on.
            ImGui::BeginDisabled(!awake.settings.enabled);
            toggle("##battery", settings.on_battery, [&](bool on) { settings.on_battery = on; actions.set_keep_awake(settings); });
            ImGui::EndDisabled();
        }, nothing, narrow ? 16.0f : 24.0f);
    });

    group(txt::access_group, [&]() {
        using r_vss::network_access_state;
        using r_vss::network_access_problem;
        const auto& net = view.network;
        // Asked for, and saved together with the password.
        const bool waiting = state.form_open && state.form_for_network;
        state_word word;
        if(waiting)
            word = {txt::network_waiting, status_warning_text, status_warning_dot};
        else if(net.state == network_access_state::changing)
            word = {txt::network_changing, status_neutral_text, status_neutral_dot};
        else if(net.state == network_access_state::failed)
            word = {txt::network_failed, status_danger_text, status_danger_dot};

        auto copy_link = [&](const std::string& id, const std::string& text) {
            const bool just = state.copied == id && ImGui::GetTime() < state.copied_until;
            if(link(id, just ? txt::copied : txt::copy))
            {
                ImGui::SetClipboardText(text.c_str());
                state.copied = id;
                state.copied_until = ImGui::GetTime() + 2.0;
            }
        };
        auto name_column = []() { return std::max(ImGui::CalcTextSize(txt::address).x, ImGui::CalcTextSize(txt::certificate).x) + 16.0f; };
        // "Address  https://...  Copy": the name in a column of its own, or above when the pane is narrow.
        auto value = [&](const char* name, const std::string& text, float w, auto&& links) {
            const float name_w = name_column();
            const auto p = ImGui::GetCursorScreenPos();
            ImGui::TextColored(text_tertiary, "%s", name);
            if(!narrow)
                ImGui::SetCursorScreenPos(ImVec2(p.x + name_w, p.y));
            ImGui::BeginGroup();
            const float room = narrow ? w : w - name_w;
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + room);
            ImGui::TextUnformatted(text.c_str());
            ImGui::PopTextWrapPos();
            links(ImGui::GetItemRectSize().x + 90.0f < room);
            ImGui::EndGroup();
        };

        row(txt::network, word, txt::network_help, sw, [&]() {
            toggle("##network", waiting || net.wanted, [&](bool on) {
                state.network_error.clear();
                if(waiting)
                    state.close_form();
                if(on && !view.password_set)
                    state.open_form(true);
                else if(on != net.wanted)
                    state.network_error = actions.set_network(on);
            });
        }, [&](float w) {
            if(!state.network_error.empty())
                note(status_danger_bg, txt::not_saved, txt::see_log, nullptr, "", w);
            if(waiting)
            {
                note(status_warning_bg, nullptr, txt::network_waiting_help, nullptr, "", w);
                return;
            }
            if(net.state == network_access_state::failed)
            {
                const char* why = net.problem == network_access_problem::port_in_use ? txt::network_failed_port :
                                  net.problem == network_access_problem::port_not_allowed ? txt::network_failed_not_allowed :
                                  net.problem == network_access_problem::no_encryption ? txt::network_failed_encryption : txt::network_failed_other;
                if(note(status_danger_bg, txt::network_failed_title, why, txt::try_again, "##network_again", w))
                    state.network_error = actions.set_network(true);
                return;
            }
            if(net.state != network_access_state::on)
                return;
            if(!view.password_set)
                note(status_warning_bg, nullptr, txt::network_no_password, nullptr, "", w);
            gap(3.0f);
            ImGui::PushFont(font(fonts.key_18));
            if(view.address.empty())
                value(txt::address, txt::no_address, w, [](bool) {});
            else
            {
                const std::string url = "https://" + view.address + ":8443";
                value(txt::address, url, w, [&](bool beside) {
                    if(beside)
                        ImGui::SameLine(0.0f, 8.0f);
                    copy_link("##copy_address", url);
                });
            }
            if(!view.fingerprint.empty())
            {
                const float room = narrow ? w : w - name_column();
                const std::string shown = state.certificate_open
                    ? settings_fingerprint_lines(view.fingerprint, [&](const std::string& line) { return ImGui::CalcTextSize(line.c_str()).x <= room; })
                    : settings_short_fingerprint(view.fingerprint);
                value(txt::certificate, shown, w, [&](bool beside) {
                    if(state.certificate_open)
                    {
                        copy_link("##copy_certificate", view.fingerprint);
                        return;
                    }
                    if(beside)
                        ImGui::SameLine(0.0f, 8.0f);
                    if(link("##certificate", txt::certificate_show))
                        state.certificate_open = true;
                });
                if(state.certificate_open)
                    small_text(text_secondary, txt::certificate_help, std::min(520.0f, w));
            }
            ImGui::PopFont();
        });

        // Not set is a fault only when other computers would need it.
        const bool needed = waiting || net.wanted;
        state_word set;
        if(view.password_set)
            set = {txt::password_set, status_success_text, status_success_dot};
        else
            set = {txt::password_not_set, needed ? status_warning_text : status_neutral_text, needed ? status_warning_dot : status_neutral_dot};
        const char* open_label = view.password_set ? "Change" : "Set password";
        row(txt::password, set, txt::password_help, state.form_open ? 0.0f : button_size(open_label).x, [&]() {
            if(button("##password_open", open_label, button_kind::normal))
                state.open_form(false);
        }, [&](float w) {
            if(!state.form_open)
                return;
            const float form_w = std::min(520.0f, w);
            const float x0 = ImGui::GetCursorPosX();
            auto right_pair = [&](const char* a, const char* b) {
                ImGui::SetCursorPosX(x0 + form_w - button_size(a).x - 10.0f - button_size(b).x);
            };
            if(state.confirming_remove)
            {
                // Instead of the fields: they are for a new password, and this is about having none.
                gap(4.0f);
                std::string ask = web_password_text::remove_confirm;
                if(net.wanted)
                    ask += std::string(" ") + txt::password_remove_network;
                small_text(text_primary, ask, form_w);
                gap(4.0f);
                right_pair(web_password_text::remove_confirm_no, web_password_text::remove_confirm_yes);
                if(button("##keep", web_password_text::remove_confirm_no, button_kind::normal))
                    state.confirming_remove = false;
                ImGui::SameLine(0.0f, 10.0f);
                if(button("##remove_yes", web_password_text::remove_confirm_yes, button_kind::destructive))
                {
                    auto why = actions.clear_password();
                    if(why.empty())
                        state.close_form();
                    else
                    {
                        state.confirming_remove = false;
                        state.password_error = why;
                    }
                }
                return;
            }
            if(view.password_set)
            {
                gap(4.0f);
                small_text(text_primary, txt::password_new_note, form_w);
            }
            gap(4.0f);
            const float field_w = narrow ? form_w : std::floor((form_w - 12.0f) * 0.5f);
            bool entered = false;
            auto field = [&](const char* label, const char* id, std::array<char, 256>& buf, bool focus) {
                ImGui::BeginGroup();
                small_text(text_primary, label, field_w);
                ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 7.0f));
                ImGui::SetNextItemWidth(field_w);
                if(focus)
                    ImGui::SetKeyboardFocusHere();
                entered |= ImGui::InputText(id, buf.data(), buf.size(), ImGuiInputTextFlags_Password | ImGuiInputTextFlags_EnterReturnsTrue);
                field_focus();
                place(id);
                ImGui::PopStyleVar();
                ImGui::EndGroup();
            };
            const auto fields_at = ImGui::GetCursorScreenPos();
            field(web_password_text::password_label, "##password", state.password, state.form_focus);
            // Bring the form into view with its first field.
            if(state.form_focus)
                ImGui::SetScrollHereY(0.5f);
            state.form_focus = false;
            if(!narrow)
                // By place, not SameLine: that sets the second label on the first field's text line, a little lower.
                ImGui::SetCursorScreenPos(ImVec2(fields_at.x + field_w + 12.0f, fields_at.y));
            field(web_password_text::confirm_label, "##confirm", state.confirm, false);

            const bool empty = state.password[0] == '\0';
            const bool mismatch = std::strcmp(state.password.data(), state.confirm.data()) != 0;
            if(state.form_tried && (empty || mismatch))
                small_text(status_danger_text, empty ? web_password_text::error_empty : web_password_text::error_mismatch, form_w);
            else if(!state.password_error.empty())
                small_text(status_danger_text, std::string(txt::not_saved) + " " + txt::see_log, form_w);
            gap(4.0f);
            if(view.password_set)
            {
                // It has no frame of its own to be seen: its words line up with the fields.
                ImGui::SetCursorPosX(x0 - ImGui::GetStyle().FramePadding.x);
                if(button("##remove", web_password_text::remove, button_kind::ghost_destructive))
                    state.confirming_remove = true;
                ImGui::SameLine();
            }
            right_pair(web_password_text::cancel, web_password_text::save);
            if(button("##cancel", web_password_text::cancel, button_kind::normal))
            {
                state.close_form();
                return;
            }
            ImGui::SameLine(0.0f, 10.0f);
            if(button("##save", web_password_text::save, button_kind::primary) || entered)
            {
                state.form_tried = true;
                state.password_error.clear();
                if(!empty && !mismatch)
                {
                    const bool network_too = state.form_for_network;
                    auto why = actions.set_password(state.password.data());
                    if(!why.empty())
                        state.password_error = why;
                    else
                    {
                        state.close_form();
                        if(network_too)
                            state.network_error = actions.set_network(true);
                    }
                }
            }
        });
    });

    group(txt::performance_group, [&]() {
        state_word word;
        settings_load_view load;
        if(view.load_measured)
        {
            load = settings_load_view_of(view.load);
            word = {load.text, load.color, load.dot};
        }
        row(txt::load, word, txt::load_help, sw, [&]() { toggle("##load", view.load_measured, actions.set_load_measured); }, [&](float w) {
            if(!load.reasons.empty())
            {
                gap(2.0f);
                small_text(text_primary, load.reasons, std::min(520.0f, w));
            }
        });
    });
    gap(8.0f);

    ImGui::PopFont();
    ImGui::PopStyleVar(2);

    // Esc: a form first, then the page. Not when it closed a menu or a dialog (gone by now, so last frame's answer counts).
    const bool popup_open = ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    if(ImGui::IsKeyPressed(ImGuiKey_Escape, false) && !popup_open && !state.popup_was_open)
    {
        if(state.confirming_remove)
            state.confirming_remove = false;
        else if(state.form_open)
            state.close_form();
        else
            leave = true;
    }
    state.popup_was_open = popup_open;
    if(leave)
        actions.leave();
}

}

#endif
