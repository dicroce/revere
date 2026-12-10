#include "test_main_window_stop.h"
#include "main_window.h"
#include "camera_stop_text.h"
#include "r_ui_utils/font_catalog.h"
#include <string>
#include <vector>

using namespace revere;
using namespace std;

// test_plugin_status_line.cpp defines r_ui_utils::fonts for this executable.

REGISTER_TEST_FIXTURE(test_main_window_stop);

namespace
{

// The real main window drawn headless with one recording camera selected, running or stopped; the detail pane is
// clicked across until a Stop or a Start is pressed (as test_main_window_address does).
struct window_ui
{
    ImGuiContext* ctx;
    main_window_fonts fonts {"24", "22", "18"};
    main_window_state state;
    r_ui_utils::log_tail log;
    main_window_actions actions;
    vector<sidebar_list_ui_item> recording;
    vector<int> stops, starts;

    explicit window_ui(bool stopped)
    {
        ctx = ImGui::CreateContext();
        auto& io = ImGui::GetIO();
        io.IniFilename = nullptr;
        io.DisplaySize = ImVec2(1100.0f, 700.0f);
        auto* f = io.Fonts->AddFontDefault();
        for(auto key : {"24", "22", "18"})
            r_ui_utils::fonts[key] = r_ui_utils::font_catalog{f, f, f};
        unsigned char* px; int w, h;
        io.Fonts->GetTexDataAsRGBA32(&px, &w, &h);

        sidebar_list_ui_item cam;
        cam.label = "Garage";
        cam.sub_label = "10.0.0.93";
        cam.camera_id = "garage";
        cam.health = stopped ? stream_health::stopped : stream_health::healthy;
        cam.stopped = stopped;
        cam.stopped_notice = stopped ? "Stopped by someone at this computer. Start it to record again." : "";
        recording.push_back(cam);

        // Every other action does nothing, so a click on any other button is harmless.
        auto none_i = [](int) {};
        actions.select_recording = actions.select_discovered = actions.view = actions.properties = actions.remove = actions.repair = none_i;
        actions.move_use = actions.move_keep = actions.move_ok = actions.record = actions.forget = actions.address_confirm = none_i;
        actions.select_plugin = []() {};
        actions.set_plugin_enabled = [](const string&, bool) {};
        actions.uninstall_plugin = [](const string&, const string&) {};
        actions.run_plugin_action = [](const string&, const string&) {};
        actions.open_url = [](const string&) {};
        actions.add_rtsp_camera = []() {};
        actions.dismiss_notice = [](const string&) {};
        actions.stop = [this](int i) { stops.push_back(i); };
        actions.start = [this](int i) { starts.push_back(i); };
    }
    ~window_ui() { ImGui::DestroyContext(ctx); }

    void frame()
    {
        ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
        ImGui::NewFrame();
        main_window(30, 1100, 700, state, 0, -1, recording, {}, {}, "status", false, "Revere test", log, actions, fonts);
        ImGui::Render();
    }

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

    // Clicks on a grid across the detail pane until Stop or Start has been pressed.
    void click_until_pressed()
    {
        frame();
        for(float y = 60.0f; y < 640.0f; y += 8.0f)
            for(float x = 330.0f; x < 1090.0f; x += 14.0f)
            {
                click(x, y);
                if(!stops.empty() || !starts.empty())
                    return;
            }
    }
};

}

void test_main_window_stop::test_a_running_camera_has_stop()
{
    window_ui ui(false);
    ui.click_until_pressed();
    RTF_ASSERT(ui.stops == vector<int>({0}));     // for the camera selected
    RTF_ASSERT(ui.starts.empty());
}

void test_main_window_stop::test_a_stopped_camera_has_start()
{
    window_ui ui(true);
    ui.click_until_pressed();
    RTF_ASSERT(ui.starts == vector<int>({0}));
    RTF_ASSERT(ui.stops.empty());
}

void test_main_window_stop::test_a_stopped_camera_says_so()
{
    // Not "starting", which is what a camera with no stream status would otherwise read as.
    RTF_ASSERT(string(main_window_detail::camera_state(stream_health::stopped)) == "stopped");
    RTF_ASSERT(string(main_window_detail::camera_state(stream_health::unknown)) == "starting");
}

void test_main_window_stop::test_who_stopped_it_and_when()
{
    auto at = [](int64_t ms) { return "T" + to_string(ms); };
    RTF_ASSERT(stopped_notice("desktop", 5, at) == "Stopped by someone at this computer on T5. Start it to record again.");
    RTF_ASSERT(stopped_notice("plugin", 5, at) == "Stopped by a plugin (such as Revere Cloud) on T5. Start it to record again.");
    RTF_ASSERT(stopped_notice("person", 0, at) == "Stopped by someone signed in to the web UI. Start it to record again.");
    RTF_ASSERT(stopped_notice("", 7, at) == "Stopped on T7. Start it to record again.");
    RTF_ASSERT(stopped_notice("other", 0, at) == "Stopped. Start it to record again.");
    // The confirmation says what the web UI and the apps say.
    RTF_ASSERT(string(STOP_CONFIRM_LINES[1]) == "Its video is kept as long as you chose to keep it.");
}
