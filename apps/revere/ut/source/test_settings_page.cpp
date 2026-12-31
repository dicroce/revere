#include "test_settings_page.h"
#include "settings_page.h"
#include "r_ui_utils/font_catalog.h"
#include <algorithm>
#include <string>
#include <vector>

using namespace revere;
using namespace std;
using r_vss::network_access_problem;
using r_vss::network_access_state;

// test_plugin_status_line.cpp defines r_ui_utils::fonts for this executable.

REGISTER_TEST_FIXTURE(test_settings_page);

namespace
{

// The page drawn headless over made-up settings that its changes really change, driven with the mouse and keyboard
// through ImGui's input events. Where things are comes from the page itself (settings_page_state::places).
struct page_ui
{
    ImGuiContext* ctx;
    settings_page_state state;
    settings_view view;
    settings_actions actions;
    vector<string> done;            // the changes asked for, in order
    bool login_works {true};
    string password_problem, network_problem;
    float width, height;

    page_ui(float w = 1100.0f, float h = 1400.0f) : ctx(ImGui::CreateContext()), width(w), height(h)
    {
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(width, height);
        auto* f = io.Fonts->AddFontDefault();
        for(auto key : {"24", "22", "18"})
            r_ui_utils::fonts[key] = r_ui_utils::font_catalog{f, f, f};
        g_dialog_fonts = main_window_fonts {"24", "22", "18"};
        unsigned char* px; int pw, ph;
        io.Fonts->GetTexDataAsRGBA32(&px, &pw, &ph);

        view.address = "192.168.1.24";
        view.fingerprint = "3F:9A:C2:71:0B:E4:58:D6:91:7C:2A:F3:66:08:BD:45:A1:3E:C9:72:5F:14:8B:D0:27:E6:9D:33:B8:40:5E:08";
        view.password_set = true;
        view.load_measured = true;

        actions.set_starts_at_login = [this](bool on) {
            done.push_back(on ? "login on" : "login off");
            if(login_works)
                view.starts_at_login = on;
            return login_works;
        };
        actions.set_keep_awake = [this](const r_vss::r_keep_awake_settings& s) {
            done.push_back(string("awake ") + (s.enabled ? "on" : "off") + (s.on_battery ? " battery" : ""));
            view.keep_awake.settings = s;
        };
        actions.set_load_measured = [this](bool on) { done.push_back(on ? "load on" : "load off"); view.load_measured = on; };
        actions.set_network = [this](bool on) {
            done.push_back(on ? "network on" : "network off");
            if(!network_problem.empty())
                return network_problem;
            view.network.wanted = on;
            view.network.state = on ? network_access_state::on : network_access_state::off;
            view.network.problem = network_access_problem::none;
            return string();
        };
        actions.set_password = [this](const string& pw) {
            done.push_back("password " + pw);
            if(password_problem.empty())
                view.password_set = true;
            return password_problem;
        };
        actions.clear_password = [this]() { done.push_back("password removed"); view.password_set = false; return string(); };
        actions.leave = [this]() { done.push_back("left"); };
        frame();
        frame();
    }
    ~page_ui() { ImGui::DestroyContext(ctx); }

    void frame()
    {
        ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(width, height));
        ImGui::Begin("page", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove);
        state.places.clear();
        settings_page(state, view, actions, "Driveway", main_window_fonts {"24", "22", "18"});
        ImGui::End();
        ImGui::Render();
    }

    bool shows(const string& name) const { return state.places.count(name) > 0; }

    void click(const string& name, float dx = 0.0f)
    {
        RTF_ASSERT(shows(name));
        const auto at = state.places[name];
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(at.x + dx, at.y);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
        frame();
    }
    // The switch's halves.
    void on(const string& name) { click(name, 8.0f); }
    void off(const string& name) { click(name, -8.0f); }

    void key(ImGuiKey k)
    {
        auto& io = ImGui::GetIO();
        io.AddKeyEvent(k, true);
        frame();
        io.AddKeyEvent(k, false);
        frame();
    }
    void type(const string& text)
    {
        ImGui::GetIO().AddInputCharactersUTF8(text.c_str());
        frame();
        frame();
    }
    void fill(const string& password, const string& confirm)
    {
        click("##password");
        type(password);
        click("##confirm");
        type(confirm);
    }
    string last() const { return done.empty() ? string() : done.back(); }
};

}

void test_settings_page::test_switches_change_at_once()
{
    page_ui ui;
    ui.on("##login");
    RTF_ASSERT(ui.last() == "login on");
    ui.off("##awake");
    RTF_ASSERT(ui.last() == "awake off");
    // It depends on the one above.
    const auto before = ui.done.size();
    ui.on("##battery");
    RTF_ASSERT(ui.done.size() == before);
    ui.on("##awake");
    ui.on("##battery");
    RTF_ASSERT(ui.last() == "awake on battery");
    ui.off("##load");
    RTF_ASSERT(ui.last() == "load off");
    ui.on("##network");
    RTF_ASSERT(ui.last() == "network on");
    ui.off("##network");
    RTF_ASSERT(ui.last() == "network off");
}

void test_settings_page::test_the_switch_takes_the_half_clicked()
{
    page_ui ui;
    ui.off("##login");
    RTF_ASSERT(ui.done.empty());
    ui.on("##login");
    ui.on("##login");
    RTF_ASSERT(ui.done.size() == 1);
}

void test_settings_page::test_login_that_fails()
{
    page_ui ui;
    ui.login_works = false;
    ui.on("##login");
    RTF_ASSERT(ui.last() == "login on");
    RTF_ASSERT(!ui.view.starts_at_login);
    RTF_ASSERT(ui.shows("##login_again"));
    ui.login_works = true;
    ui.click("##login_again");
    RTF_ASSERT(ui.view.starts_at_login);
    RTF_ASSERT(!ui.shows("##login_again"));
}

void test_settings_page::test_awake_not_available()
{
    page_ui ui;
    ui.view.keep_awake.unavailable = true;
    ui.frame();
    RTF_ASSERT(!ui.shows("##battery"));
    ui.on("##awake");
    RTF_ASSERT(ui.done.empty());
}

// Switched on without a password: nothing is saved until there is one, then both are, the password first.
void test_settings_page::test_network_without_a_password()
{
    page_ui ui;
    ui.view.password_set = false;
    ui.frame();
    ui.on("##network");
    RTF_ASSERT(ui.done.empty());
    RTF_ASSERT(ui.shows("##password"));
    ui.fill("open sesame", "open sesame");
    ui.click("##save");
    RTF_ASSERT((ui.done == vector<string>{"password open sesame", "network on"}));
    RTF_ASSERT(!ui.shows("##password"));
}

void test_settings_page::test_network_cancelled()
{
    page_ui ui;
    ui.view.password_set = false;
    ui.frame();
    ui.on("##network");
    ui.click("##cancel");
    RTF_ASSERT(!ui.shows("##password"));
    // Switched back off instead.
    ui.on("##network");
    ui.off("##network");
    RTF_ASSERT(!ui.shows("##password"));
    RTF_ASSERT(ui.done.empty());
    // And a password set afterwards for itself switches nothing on.
    ui.click("##password_open");
    ui.fill("a", "a");
    ui.click("##save");
    RTF_ASSERT((ui.done == vector<string>{"password a"}));
}

void test_settings_page::test_network_failed_and_tried_again()
{
    page_ui ui;
    ui.view.network.wanted = true;
    ui.view.network.state = network_access_state::failed;
    ui.view.network.problem = network_access_problem::port_in_use;
    ui.frame();
    RTF_ASSERT(!ui.shows("##copy_address"));
    ui.click("##network_again");
    RTF_ASSERT(ui.last() == "network on");
    RTF_ASSERT(ui.shows("##copy_address"));

    // The choice itself couldn't be saved: said, and gone once a change works.
    ui.network_problem = "The disk is full.";
    ui.off("##network");
    RTF_ASSERT(ui.state.network_error == "The disk is full.");
    ui.network_problem.clear();
    ui.off("##network");
    RTF_ASSERT(ui.state.network_error.empty());
}

void test_settings_page::test_password_needs_both_fields()
{
    page_ui ui;
    ui.click("##password_open");
    ui.click("##save");
    RTF_ASSERT(ui.done.empty());
    ui.fill("one", "two");
    ui.click("##save");
    RTF_ASSERT(ui.done.empty());
    RTF_ASSERT(ui.shows("##password"));
}

void test_settings_page::test_password_removed_after_asking()
{
    page_ui ui;
    ui.click("##password_open");
    ui.click("##remove");
    // The fields are for a new password: gone while the question is open, back when the password is kept.
    RTF_ASSERT(!ui.shows("##password") && !ui.shows("##confirm") && ui.shows("##keep"));
    RTF_ASSERT(ui.done.empty());
    ui.click("##keep");
    RTF_ASSERT(ui.done.empty());
    RTF_ASSERT(ui.shows("##password") && ui.shows("##confirm"));
    ui.click("##remove");
    ui.click("##remove_yes");
    RTF_ASSERT((ui.done == vector<string>{"password removed"}));
    RTF_ASSERT(!ui.shows("##password"));
}

// What was typed stays, and network access isn't switched on without its password.
void test_settings_page::test_password_not_saved()
{
    page_ui ui;
    ui.view.password_set = false;
    ui.password_problem = "Secure storage isn't available.";
    ui.frame();
    ui.on("##network");
    ui.fill("abc", "abc");
    ui.click("##save");
    RTF_ASSERT((ui.done == vector<string>{"password abc"}));
    RTF_ASSERT(ui.shows("##password"));
    RTF_ASSERT(string(ui.state.password.data()) == "abc");
    RTF_ASSERT(ui.state.password_error == ui.password_problem);
}

void test_settings_page::test_escape_goes_one_step_back()
{
    page_ui ui;
    ui.click("##password_open");
    ui.click("##remove");
    ui.key(ImGuiKey_Escape);
    RTF_ASSERT(ui.shows("##remove"));
    ui.key(ImGuiKey_Escape);
    RTF_ASSERT(!ui.shows("##password"));
    RTF_ASSERT(ui.done.empty());
    ui.key(ImGuiKey_Escape);
    RTF_ASSERT((ui.done == vector<string>{"left"}));
    ui.click("##back");
    RTF_ASSERT(ui.done.size() == 2);
}

void test_settings_page::test_leaving_forgets_what_was_typed()
{
    page_ui ui;
    ui.click("##password_open");
    ui.fill("secret", "secret");
    ui.state.reset();
    ui.frame();
    RTF_ASSERT(!ui.shows("##password"));
    RTF_ASSERT(all_of(ui.state.password.begin(), ui.state.password.end(), [](char c) { return c == 0; }));
}

void test_settings_page::test_load_words()
{
    RTF_ASSERT(string(settings_load_view_of("").text) == settings_text::load_measuring);
    RTF_ASSERT(string(settings_load_view_of("not json").text) == settings_text::load_measuring);
    RTF_ASSERT(string(settings_load_view_of(R"({"level":"ok","reasons":[]})").text) == settings_text::load_ok);
    auto busy = settings_load_view_of(R"({"level":"elevated","reasons":[{"signal":"cpu","text":"the processor is busy"},{"signal":"disk","text":"The disk is slow."}]})");
    RTF_ASSERT(string(busy.text) == settings_text::load_busy);
    RTF_ASSERT(busy.reasons == "The processor is busy.\nThe disk is slow.");
    RTF_ASSERT(string(settings_load_view_of(R"({"level":"high","reasons":[]})").text) == settings_text::load_high);
}

// Narrow and wide, in each state: nothing is drawn with no size, and every control stays inside the window.
// What the eye would notice: the two password fields on one line, and a certificate broken only between its pairs.
void test_settings_page::test_things_line_up()
{
    page_ui ui;
    ui.click("##password_open");
    RTF_ASSERT(ui.state.places["##password"].y == ui.state.places["##confirm"].y);
    RTF_ASSERT(ui.state.places["##password"].x < ui.state.places["##confirm"].x);

    const string f = ui.view.fingerprint;
    auto lines = [&](size_t fits) { return settings_fingerprint_lines(f, [&](const string& line) { return line.size() <= fits; }); };
    RTF_ASSERT(lines(200) == f);
    for(size_t fits : {95u, 94u, 48u, 47u, 24u, 12u, 3u})
    {
        auto shown = lines(fits);
        for(size_t at = shown.find('\n'); at != string::npos; at = shown.find('\n', at + 1))
            RTF_ASSERT(shown[at - 1] == ':');
        shown.erase(remove(shown.begin(), shown.end(), '\n'), shown.end());
        RTF_ASSERT(shown == f);
    }
    const auto two = lines(48);
    RTF_ASSERT(count(two.begin(), two.end(), '\n') == 1);
    RTF_ASSERT(settings_fingerprint_lines("", [](const string&) { return false; }).empty());
}

void test_settings_page::test_every_size_draws()
{
    main_window_detail::zero_size_buttons = 0;
    for(float w : {300.0f, 334.0f, 480.0f, 700.0f, 1600.0f})
    {
        page_ui ui(w, 2000.0f);
        auto inside = [&]() {
            ui.frame();
            for(auto& p : ui.state.places)
                RTF_ASSERT(p.second.x > 0.0f && p.second.x < w && p.second.y > 0.0f);
        };
        inside();
        ui.view.network.wanted = true;
        for(auto s : {network_access_state::on, network_access_state::changing, network_access_state::failed})
        {
            ui.view.network.state = s;
            inside();
        }
        ui.view.network.state = network_access_state::on;
        ui.frame();
        ui.click("##certificate");
        inside();
        RTF_ASSERT(ui.shows("##copy_certificate"));
        RTF_ASSERT(!ui.shows("##certificate"));
        ui.click("##password_open");
        inside();
        ui.click("##remove");
        inside();
    }
    RTF_ASSERT(main_window_detail::zero_size_buttons == 0);
}

// A name too long for a narrow window takes a second line: nothing but "Off" and "On" is drawn on a switch.
void test_settings_page::test_long_names_stay_off_the_switch()
{
    // Corners of letters inside a switch centered at `c` (a plain shape's corners are all at the white pixel).
    auto letters_on = [](ImVec2 c) {
        const main_window_fonts fonts {"24", "22", "18"};
        const ImVec2 half(main_window_detail::switch_width(fonts) * 0.5f - 2.0f, main_window_detail::switch_height(fonts) * 0.5f - 2.0f);
        const auto white = ImGui::GetIO().Fonts->TexUvWhitePixel;
        int n = 0;
        auto* d = ImGui::GetDrawData();
        for(int l = 0; l < d->CmdListsCount; ++l)
            for(auto& v : d->CmdLists[l]->VtxBuffer)
                if((v.uv.x != white.x || v.uv.y != white.y) && std::abs(v.pos.x - c.x) < half.x && std::abs(v.pos.y - c.y) < half.y)
                    ++n;
        return n;
    };
    const int off_and_on = 5 * 4;
    for(float w : {300.0f, 334.0f, 480.0f, 700.0f})
    {
        page_ui ui(w, 2000.0f);
        for(const char* name : {"##login", "##awake", "##battery", "##network", "##load"})
            RTF_ASSERT(letters_on(ui.state.places[name]) == off_and_on);
    }
    // The same row in the camera properties and the dialogs.
    page_ui ui;
    for(const char* label : {"Doorbell", "Reboot the camera when its video stops"})
    {
        bool on = false;
        const float w = 260.0f;
        ImVec2 at;
        ImGui::NewFrame();
        ImGui::SetNextWindowSize(ImVec2(600.0f, 400.0f));
        ImGui::Begin("rows", nullptr, ImGuiWindowFlags_NoTitleBar);
        {
            at = ImGui::GetCursorScreenPos();
            dialog_frame d(dialog_frame::embedded, w);
            d.toggle("##row", label, "What it does.", &on);
        }
        ImGui::End();
        ImGui::Render();
        const main_window_fonts fonts {"24", "22", "18"};
        RTF_ASSERT(letters_on(ImVec2(at.x + w - main_window_detail::switch_width(fonts) * 0.5f, at.y + main_window_detail::switch_height(fonts) * 0.5f)) == off_and_on);
    }
}
