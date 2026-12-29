#include "test_camera_properties_pane.h"
#include "r_disco/r_substream.h"
#include "camera_properties_pane.h"
#include "r_ui_utils/font_catalog.h"
#include <string>

using namespace revere;
using namespace std;

// test_plugin_status_line.cpp defines r_ui_utils::fonts for this executable.

REGISTER_TEST_FIXTURE(test_camera_properties_pane);

namespace
{

// The camera properties pane drawn headless, with the mouse driven through ImGui's input events: the pills of "Record
// from" are found by clicking across the pane, since an item's place isn't known from outside.
struct pane_ui
{
    ImGuiContext* ctx;
    camera_properties_session session;
    streams_state streams;
    bool doorbell {false}, motion {false}, prune {false};
    string hours {"24"}, tier {"auto"}, tier_status, transport {"TCP"}, transport_status, record_from {"main"};
    vector<string> clicks;    // what the pane asked of the Streams state: "op token"
    string press_source {"onvif"};
    string no_sync_time {"Not a camera found on the network."};
    int syncs {0};            // clicks on "Sync Camera Time"
    doorbell_view door;

    pane_ui(const string& record_from_now, bool available_now) : ctx(ImGui::CreateContext()), record_from(record_from_now)
    {
        streams.onvif = true;
        if(available_now)
        {
            streams.sub.sub_mode.set_value("on");
            streams.sub.sub_status.set_value("ok");
        }
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1100.0f, 700.0f);
        auto* f = io.Fonts->AddFontDefault();
        for(auto key : {"24", "22", "18"})
            r_ui_utils::fonts[key] = r_ui_utils::font_catalog{f, f, f};
        g_dialog_fonts = main_window_fonts {"24", "22", "18"};
        unsigned char* px; int w, h;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);
        session.begin("cam", doorbell, motion, prune, hours, tier, transport, record_from);
    }
    ~pane_ui() { ImGui::DestroyContext(ctx); }

    void frame()
    {
        ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
        ImGui::SetNextWindowSize(ImVec2(1100.0f, 700.0f));
        ImGui::Begin("pane", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove);
        camera_properties_pane(session, doorbell, press_source, door, motion, prune, hours, tier, tier_status, transport, transport_status, record_from,
                               "/tmp/cam.nts", "", streams, no_sync_time, [this](const string& op, const string& token) { clicks.push_back(op + " " + token); }, [this]() { ++syncs; }, []() {}, []() {}, []() {}, []() {});
        ImGui::End();
        ImGui::Render();
    }

    // Click at (x, y): move there, press, release, with a frame between each.
    void click(float x, float y)
    {
        auto& io = ImGui::GetIO();
        io.AddMousePosEvent(x, y);
        frame();
        io.AddMouseButtonEvent(0, true);
        frame();
        io.AddMouseButtonEvent(0, false);
        frame();
    }

    // Clicks on a grid across the pane until `record_from` becomes `want`; whether it did.
    // From below the row of section tabs: a click on a tab scrolls its section to the top, and Recording out of view.
    bool click_until(const string& want)
    {
        for(float y = 60.0f; y < 640.0f; y += 6.0f)
            for(float x = 10.0f; x < 1090.0f; x += 12.0f)
            {
                click(x, y);
                if(record_from == want)
                    return true;
            }
        return false;
    }

    // The same grid over the whole pane, section tabs included; true once "Sync Camera Time" was clicked.
    bool click_until_synced()
    {
        for(float y = 6.0f; y < 690.0f; y += 6.0f)
            for(float x = 10.0f; x < 1090.0f; x += 12.0f)
            {
                click(x, y);
                if(syncs > 0)
                    return true;
            }
        return false;
    }
};

}

// The camera's clock is set with a click, but not when there's a reason against it (another device has its address).
void test_camera_properties_pane::test_the_clock_is_set_only_when_nothing_is_against_it()
{
    for(const bool can : {true, false})
    {
        pane_ui ui("main", true);
        ui.no_sync_time = can ? "" : "Not while a different device answers at this camera's address.";
        ui.frame();
        RTF_ASSERT(ui.click_until_synced() == can);
    }
}

// "Smaller stream" is chosen with a click when the camera's smaller stream works, and can't be when it doesn't.
void test_camera_properties_pane::test_the_smaller_stream_can_be_chosen_only_when_it_works()
{
    {
        pane_ui ui("main", true);
        ui.frame();
        RTF_ASSERT(ui.click_until("sub"));
        RTF_ASSERT(ui.session.dirty(false, false, false, "auto", "TCP", ui.record_from, false));    // it counts as a change to save
    }
    {
        pane_ui ui("main", false);
        ui.frame();
        RTF_ASSERT(!ui.click_until("sub"));       // no click anywhere gets it
        RTF_ASSERT(ui.record_from == "main");
    }
}

// Set to the smaller stream already, it stays choosable (the stream may be away just now) and can go back to main.
void test_camera_properties_pane::test_a_choice_already_made_stays_choosable_and_can_go_back()
{
    for(bool available : {true, false})
    {
        pane_ui ui("sub", available);
        ui.frame();
        RTF_ASSERT(ui.click_until("main"));
        RTF_ASSERT(ui.record_from == "main");
        // And back again.
        RTF_ASSERT(ui.click_until("sub"));
    }
}

// With nothing set up, choosing it asks for the camera's smaller stream; a check that then finds none puts the choice
// back to the main stream.
void test_camera_properties_pane::test_choosing_the_smaller_stream_sets_it_up()
{
    pane_ui ui("main", false);
    ui.streams.candidates.push_back({"profile_2", "H.264"});
    ui.frame();
    RTF_ASSERT(ui.click_until("sub"));
    // (The grid of clicks passes over "Main stream" first, which asks to undo.)
    RTF_ASSERT(ui.clicks.back() == "set_up " && std::count(ui.clicks.begin(), ui.clicks.end(), "set_up ") == 1);
    ui.streams.sub.sub_mode.set_value("off");
    ui.streams.sub.sub_status.set_value("none: no video");
    ui.frame();
    RTF_ASSERT(ui.record_from == "main");
}

// Going back to the main stream before saving undoes the setup the choice started, and drops a check still running.
void test_camera_properties_pane::test_going_back_to_main_undoes_the_setup()
{
    streams_state s;
    streams_note_click(s, "set_up");
    s.sub.sub_mode.set_value("on");
    s.sub.sub_status.set_value("ok");
    s.changed = s.working = true;
    const auto running = s.attempt;
    streams_note_click(s, "undo");
    RTF_ASSERT(s.sub.sub_mode.is_null() && !s.changed && !s.working && s.attempt != running);

    // Ticking motion on the smaller stream doesn't keep the setup: going back to main still undoes both.
    streams_note_click(s, "set_up");
    s.sub.sub_mode.set_value("on");
    s.changed = true;
    streams_note_click(s, "analysis");
    s.sub.sub_analysis.set_value(1);
    streams_note_click(s, "undo");
    RTF_ASSERT(s.sub.sub_mode.is_null() && s.sub.sub_analysis.is_null() && !s.changed);

    // A stream chosen under Streams afterwards is its own choice: going back to main leaves it.
    streams_note_click(s, "set_up");
    streams_note_click(s, "use");
    s.sub.sub_mode.set_value("on");
    s.changed = true;
    streams_note_click(s, "undo");
    RTF_ASSERT(s.sub.sub_mode.value() == "on" && s.changed);

    pane_ui ui("main", false);
    ui.streams.candidates.push_back({"profile_2", "H.264"});
    ui.frame();
    RTF_ASSERT(ui.click_until("sub"));
    RTF_ASSERT(ui.click_until("main"));
    RTF_ASSERT(ui.clicks.back() == "undo ");
}
