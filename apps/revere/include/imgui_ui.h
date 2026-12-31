
#ifndef __revere_imgui_ui_h
#define __revere_imgui_ui_h

#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "imgui/ImGuiFileDialog.h"
#include "r_utils/r_nullable.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_exception.h"
#include "r_storage/r_storage_file.h"
#include "r_disco/r_camera.h"
#include "r_vss/r_camera_stats.h"
#include "r_vss/r_keep_awake.h"
#include "r_vss/r_cloud_install.h"
#include "r_vss/r_plugin_store.h"
#include "plugin_store_text.h"
#include "cloud_download.h"
#include <map>
#include <memory>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include <cstdint>
#include "assignment_state.h"
#include "rtsp_source_camera_config.h"
#include "gl_utils.h"
#include "r_ui_utils/font_catalog.h"
#include "r_ui_utils/theme.h"
#include "r_ui_utils/utils.h"

namespace revere
{

// "Keep this computer awake" (the Settings menu, the camera wizard's
// retention step and the status bar). The web UI says the same.
namespace keep_awake_text
{
inline constexpr const char* menu_item = "Keep this computer awake";
inline constexpr const char* menu_tooltip = "While it's plugged in, the computer won't go to sleep on its own, so recording doesn't stop. The display still turns off, and closing a laptop's lid still puts it to sleep.";
inline constexpr const char* battery_item = "Also on battery";
inline constexpr const char* battery_tooltip = "Keep a laptop awake on battery too. It will record until the battery runs out.";
inline constexpr const char* wizard_line = "Revere keeps this computer awake while it's plugged in, so recording doesn't stop when it would sleep. You can change this in Settings.";
inline constexpr const char* refused = "The computer may still go to sleep: ";

// A tooltip that wraps: SetTooltip's one line would be wider than the window.
inline void wrapped_tooltip(const char* text)
{
    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 22.0f);
    ImGui::TextUnformatted(text);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}
}

// What the desktop app calls the password for revere's local web interface
// (stored as the "system password"; the stored name doesn't change). One place,
// so the wording can change without hunting for strings.
namespace web_password_text
{
inline constexpr const char* name = "Local web password";
inline constexpr const char* menu_item = "Local web password...";
inline constexpr const char* description = "Protects Revere's web interface on your local network. Anyone opening it will need this password.";
inline constexpr const char* password_label = "Password";
inline constexpr const char* confirm_label = "Confirm password";
inline constexpr const char* error_empty = "Enter a password.";
inline constexpr const char* error_mismatch = "The passwords don't match.";
inline constexpr const char* save = "Save";
inline constexpr const char* cancel = "Cancel";
inline constexpr const char* remove = "Remove password";
inline constexpr const char* remove_confirm = "Remove the local web password? The web interface will ask for a new one the next time it's opened.";
inline constexpr const char* remove_confirm_yes = "Remove";
inline constexpr const char* remove_confirm_no = "Keep password";
}

namespace remote_access_text
{
inline constexpr const char* name = "Local network access";
inline constexpr const char* menu_item = "Local network access...";
inline constexpr const char* description = "Let Vision and web browsers on other computers on your network connect to this Revere. The connection is encrypted, and signing in needs the local web password.";
inline constexpr const char* toggle_label = "Allow connections from other computers";
inline constexpr const char* toggle_description = "Revere listens for encrypted connections on port 8443.";
inline constexpr const char* changing = "Switching...";
inline constexpr const char* failed_port = "Other computers can't connect: another program on this computer already uses port 8443. Close it, then save again.";
inline constexpr const char* failed_not_allowed = "Other computers can't connect: Windows doesn't let Revere use port 8443. Another program may have it, or Windows keeps it for itself. Save again to retry.";
inline constexpr const char* failed_encryption = "Other computers can't connect: encryption couldn't be set up. Save again to retry; Revere's log says why.";
inline constexpr const char* failed_other = "Other computers can't connect: Revere couldn't listen on port 8443. Save again to retry; its log says why.";
inline constexpr const char* no_password = "Set a local web password too (Settings > Local web password): other computers sign in with it.";
inline constexpr const char* fingerprint_label = "Certificate fingerprint (SHA-256)";
inline constexpr const char* fingerprint_help = "The first time Vision or a browser on another computer connects, check that it shows this same fingerprint before trusting it.";
inline constexpr const char* no_tls = "Encrypted connections are unavailable (see Revere's log).";
inline constexpr const char* video_note = "Video for Vision (RTSP, port 8554) needs a password too, but travels unencrypted: someone watching your network traffic could see it.";
inline constexpr const char* copy = "Copy fingerprint";
inline constexpr const char* copied = "Fingerprint copied.";
inline constexpr const char* save = "Save";
inline constexpr const char* cancel = "Cancel";
}

// BeginPopupModal with a taller title bar. ImGui sizes the title bar from
// FramePadding at Begin, so it's raised just for that call; the dialog's
// own content keeps the normal padding.
inline bool begin_modal(const char* name, ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize)
{
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 9.0f));
    bool open = ImGui::BeginPopupModal(name, nullptr, flags);
    ImGui::PopStyleVar();
    return open;
}

// The menu bar's spacing: taller than a frame elsewhere, wider gaps between
// menus, no box around the bar (a hairline under it instead, drawn by
// main_menu), and menus with the same roomier items. Every BeginMainMenuBar()
// needs the same push, or the bar's height changes within a frame.
inline void push_menu_bar_style()
{
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(10.0f, 7.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(16.0f, 8.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
}

inline void pop_menu_bar_style()
{
    ImGui::PopStyleVar(4);
}

template<typename EXIT_CB, typename MINIMIZE_CB, typename ADD_RTSP_SOURCE_CAMERA_CB, typename LAUNCH_VISION_CB, typename DOWNLOAD_REVERE_CLOUD_CB, typename GET_STARTUP_STATE_CB, typename SET_STARTUP_STATE_CB, typename GET_KEEP_AWAKE_CB, typename SET_KEEP_AWAKE_CB, typename OPEN_WEB_UI_CB, typename SET_SYSTEM_PASSWORD_CB, typename REMOTE_ACCESS_CB, typename ABOUT_CB, typename OPEN_PLUGINS_CB>
uint16_t main_menu(EXIT_CB exit_cb, MINIMIZE_CB minimize_cb, ADD_RTSP_SOURCE_CAMERA_CB add_rtsp_source_camera_cb, LAUNCH_VISION_CB launch_vision_cb, DOWNLOAD_REVERE_CLOUD_CB download_revere_cloud_cb, GET_STARTUP_STATE_CB get_startup_state_cb, SET_STARTUP_STATE_CB set_startup_state_cb, GET_KEEP_AWAKE_CB get_keep_awake_cb, SET_KEEP_AWAKE_CB set_keep_awake_cb, OPEN_WEB_UI_CB open_web_ui_cb, SET_SYSTEM_PASSWORD_CB set_system_password_cb, REMOTE_ACCESS_CB remote_access_cb, ABOUT_CB about_cb, OPEN_PLUGINS_CB open_plugins_cb, size_t plugins_not_running)
{
    push_menu_bar_style();
    ImGui::BeginMainMenuBar();
    {
        auto* dl = ImGui::GetForegroundDrawList();
        auto p = ImGui::GetWindowPos();
        auto sz = ImGui::GetWindowSize();
        dl->AddLine(ImVec2(p.x, p.y + sz.y - 1.0f), ImVec2(p.x + sz.x, p.y + sz.y - 1.0f), ImGui::GetColorU32(r_ui_utils::theme::border_subtle));
    }
    if (ImGui::BeginMenu("Cameras"))
    {
        if (ImGui::MenuItem("Add RTSP camera..."))
            add_rtsp_source_camera_cb();
        ImGui::Separator();
        if (ImGui::MenuItem("Exit"))
            exit_cb();

        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View"))
    {
        if (ImGui::MenuItem("Launch Vision"))
            launch_vision_cb();
        if (ImGui::MenuItem("Open local web UI"))
            open_web_ui_cb();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Opens this recorder's web interface in your browser (localhost:8088).");
        if (ImGui::MenuItem("Minimize to system tray"))
            minimize_cb();

        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Settings"))
    {
        bool startup_enabled = get_startup_state_cb();
        if (ImGui::MenuItem("Start Revere at login", nullptr, &startup_enabled))
            set_startup_state_cb(startup_enabled);

        r_vss::r_keep_awake_settings keep_awake = get_keep_awake_cb();
        if (ImGui::MenuItem(keep_awake_text::menu_item, nullptr, &keep_awake.enabled))
            set_keep_awake_cb(keep_awake);
        if (ImGui::IsItemHovered())
            keep_awake_text::wrapped_tooltip(keep_awake_text::menu_tooltip);
        // A sub-option: indented, and only while the main one is on.
        ImGui::Indent();
        if (ImGui::MenuItem(keep_awake_text::battery_item, nullptr, &keep_awake.on_battery, keep_awake.enabled))
            set_keep_awake_cb(keep_awake);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            keep_awake_text::wrapped_tooltip(keep_awake_text::battery_tooltip);
        ImGui::Unindent();

        if (ImGui::MenuItem(web_password_text::menu_item))
            set_system_password_cb();

        if (ImGui::MenuItem(remote_access_text::menu_item))
            remote_access_cb();

        ImGui::EndMenu();
    }
    // One click: the menu bar's own item opens the window. "Plugins (1)" when a plugin isn't running because it needs
    // an update: the badge, outside the Plugins window.
    {
        const std::string plugins_menu = (plugins_not_running ? "Plugins (" + std::to_string(plugins_not_running) + ")" : std::string("Plugins")) + "###plugins_menu";
        if (ImGui::MenuItem(plugins_menu.c_str()))
            open_plugins_cb();
    }
    if (ImGui::BeginMenu("Revere Cloud"))
    {
        if (ImGui::MenuItem("About Revere Cloud"))
            download_revere_cloud_cb();

        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Help"))
    {
        if (ImGui::MenuItem("About Revere"))
            about_cb();

        ImGui::EndMenu();
    }
    uint16_t h = (uint16_t)ImGui::GetWindowHeight();
    ImGui::EndMainMenuBar();
    pop_menu_bar_style();
    return h;
}

// "Measure Revere's load" (Settings): revere's own pressure (r_vss/r_pressure.h), which plugins that can wait read so
// they give way to recording and detection. On by default; while off nothing samples the CPU. Appended to the
// Settings menu main_menu() draws: ImGui adds to a menu submitted again in the same frame.
namespace pressure_text
{
inline constexpr const char* menu_item = "Measure Revere's load";
inline constexpr const char* menu_tooltip = "Revere checks how busy this computer is every few seconds, so that plugins can hold off while recording and detection need the room.";
}

template<typename GET_CB, typename SET_CB>
inline void settings_pressure_menu(GET_CB get_cb, SET_CB set_cb)
{
    push_menu_bar_style();
    if (ImGui::BeginMainMenuBar())
    {
        if (ImGui::BeginMenu("Settings"))
        {
            bool on = get_cb();
            if (ImGui::MenuItem(pressure_text::menu_item, nullptr, &on))
                set_cb(on);
            if (ImGui::IsItemHovered())
                keep_awake_text::wrapped_tooltip(pressure_text::menu_tooltip);
            ImGui::EndMenu();
        }
        ImGui::EndMainMenuBar();
    }
    pop_menu_bar_style();
}

template<typename MAIN_CB>
void main_layout(
    uint16_t client_top,
    uint16_t window_width,
    uint16_t window_height,
    MAIN_CB main_cb,
    r_utils::r_nullable<std::string> status_text,
    const std::string& font_key_18 = "18.00"
)
{
    ImGui::SetNextWindowPos(ImVec2(0, client_top));
    uint16_t status_height = (uint16_t)(ImGui::GetTextLineHeightWithSpacing()*2);
    uint16_t main_height = window_height - status_height;
    ImGui::SetNextWindowSize(ImVec2(window_width, main_height));
    ImGui::Begin("##main");
    main_cb(0, client_top, window_width, main_height);
    ImGui::End();

    bool open = true;
    uint16_t line_height = (uint16_t)ImGui::GetTextLineHeightWithSpacing();
    ImVec4 status_bar_bg = r_ui_utils::theme::surface_page;
    ImGui::PushFont(r_ui_utils::fonts[font_key_18].inter_tight_regular);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, status_bar_bg);
    ImGui::SetNextWindowPos(ImVec2(0, (float)(window_height - line_height)));
    ImGui::SetNextWindowSize(ImVec2(window_width, line_height));
    ImGui::Begin("##status", &open, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar);
    if(!status_text.is_null())
    {
        ImGui::SetCursorPos(ImVec2(10, 5));
        ImGui::Text("%s",status_text.value().c_str());
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

template<typename FIRST_CB, typename SECOND_CB, typename THIRD_CB>
void thirds(
    uint16_t x,
    uint16_t y,
    uint16_t window_width,
    uint16_t window_height,
    const std::string& first_label,
    FIRST_CB first_cb,
    const std::string& second_label,
    SECOND_CB second_cb,
    const std::string& third_label,
    THIRD_CB third_cb
)
{
    // Side panels are cards; the middle panel is the page. border-subtle separates them.
    ImVec4 side_panel_bg = r_ui_utils::theme::surface_card;
    ImVec4 middle_panel_bg = r_ui_utils::theme::surface_page;

    uint16_t panel_width = window_width / 3;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, side_panel_bg);
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(panel_width, window_height));
    ImGui::Begin(first_label.c_str());
    first_cb(panel_width);
    ImGui::End();
    ImGui::PopStyleColor();

    ImGui::PushStyleColor(ImGuiCol_WindowBg, middle_panel_bg);
    ImGui::SetNextWindowPos(ImVec2((float)(x + panel_width), (float)y));
    ImGui::SetNextWindowSize(ImVec2(panel_width, window_height));
    ImGui::Begin(second_label.c_str());
    second_cb(panel_width);
    ImGui::End();
    ImGui::PopStyleColor();

    ImGui::PushStyleColor(ImGuiCol_WindowBg, side_panel_bg);
    ImGui::SetNextWindowPos(ImVec2(x + ((float)panel_width*2), y));
    ImGui::SetNextWindowSize(ImVec2(panel_width, window_height));
    ImGui::Begin(third_label.c_str());
    third_cb(panel_width);
    ImGui::End();
    ImGui::PopStyleColor();
}

template<typename FIRST_CB, typename SECOND_CB, typename THIRD_CB, typename LOG_CB>
void thirds_with_log(
    uint16_t x,
    uint16_t y,
    uint16_t window_width,
    uint16_t window_height,
    const std::string& first_label,
    FIRST_CB first_cb,
    const std::string& second_label,
    SECOND_CB second_cb,
    const std::string& third_label,
    THIRD_CB third_cb,
    const std::string& log_label,
    LOG_CB log_cb,
    float& log_height
)
{
    // Clamp log_height to reasonable bounds
    float min_log_height = 100.0f;
    float max_log_height = window_height - 200.0f;
    if(log_height < min_log_height) log_height = min_log_height;
    if(log_height > max_log_height) log_height = max_log_height;

    // Calculate heights for top and bottom sections
    float top_height = window_height - log_height;

    // Top section: three columns
    // Side panels are cards; the middle panel is the page. border-subtle separates them.
    ImVec4 side_panel_bg = r_ui_utils::theme::surface_card;
    ImVec4 middle_panel_bg = r_ui_utils::theme::surface_page;

    uint16_t panel_width = window_width / 3;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, side_panel_bg);
    ImGui::SetNextWindowPos(ImVec2(x, y));
    ImGui::SetNextWindowSize(ImVec2(panel_width, top_height));
    ImGui::Begin(first_label.c_str());
    first_cb(panel_width);
    ImGui::End();
    ImGui::PopStyleColor();

    ImGui::PushStyleColor(ImGuiCol_WindowBg, middle_panel_bg);
    ImGui::SetNextWindowPos(ImVec2((float)(x + panel_width), (float)y));
    ImGui::SetNextWindowSize(ImVec2(panel_width, top_height));
    ImGui::Begin(second_label.c_str());
    second_cb(panel_width);
    ImGui::End();
    ImGui::PopStyleColor();

    ImGui::PushStyleColor(ImGuiCol_WindowBg, side_panel_bg);
    ImGui::SetNextWindowPos(ImVec2(x + ((float)panel_width*2), y));
    ImGui::SetNextWindowSize(ImVec2(panel_width, top_height));
    ImGui::Begin(third_label.c_str());
    third_cb(panel_width);
    ImGui::End();
    ImGui::PopStyleColor();

    // Bottom section: full width log (resizable from top)
    ImVec4 log_panel_bg = r_ui_utils::theme::surface_sunken;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, log_panel_bg);
    ImGui::SetNextWindowPos(ImVec2(x, y + top_height));
    ImGui::SetNextWindowSize(ImVec2(window_width, log_height));
    ImGui::Begin(log_label.c_str(), nullptr, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse);

    // Update log_height if window was resized
    log_height = ImGui::GetWindowHeight();

    log_cb(window_width, (uint16_t)log_height);
    ImGui::End();
    ImGui::PopStyleColor();
}

enum class stream_health
{
    unknown,        // no status data available
    healthy,        // receiving video frames
    not_receiving,  // stream up but no video frames (status: warning)
    failed,         // recording context failed to start (status: danger)
    stopped         // stopped by a person (r_disco r_camera::stopped): not recording, on purpose
};

struct sidebar_list_ui_item
{
    std::string label;
    std::string sub_label;
    std::string camera_id;
    std::string kbps;
    std::string retention;
    stream_health health {stream_health::unknown};
    // A recording camera the stream keeper hasn't reported on yet (just after
    // launch, or just added): shown as "Starting..." rather than a status.
    bool starting {false};
    // Optional per-card action button (e.g. "Repair" when the camera's
    // recording file is missing). Empty = no button.
    std::string action_label;
    // The camera answers discovery at a new address (r_disco/r_camera_move.h):
    // the notice, and whether it's held (waiting to be confirmed or kept) or
    // was followed. Empty when there's none.
    std::string move_notice;
    bool move_held {false};
    // A different device answers at the camera's own address and it is stopped until a person says it is theirs
    // (r_disco/r_address_check.h): the notice, and the time the hold was first seen, which the confirmation names.
    bool address_held {false};
    std::string address_notice;
    int64_t address_since_ms {0};
    // Stopped (POST /stop_camera, or Stop here): who and when, and the way back (camera_stop_text.h). The card offers
    // Start in place of Stop.
    bool stopped {false};
    std::string stopped_notice;

    // Shown in the main window's detail pane when known.
    std::string codec;
    std::string resolution;     // "2560 × 1920"
    std::string frame_rate;     // "15 fps"
    r_utils::r_nullable<bool> motion_detection;

    // Where its motion and object classes come from now (r_vss::r_tier_status):
    // 1 Revere's own, 2 the camera's, 3 the camera's motion with Revere's
    // objects; 0 until the stream keeper reports it.
    int motion_tier {0};
    bool motion_tier_automatic {true};
    std::string motion_tier_reason;
    int motion_tier_checked {0};
    int motion_tier_matched {0};

    // The camera pane's stats tiles: the last read of
    // the camera's storage (null until one lands), and stream reconnects in
    // the last 24 h, counted in memory since reconnects_counted_since.
    std::shared_ptr<const r_vss::camera_stats> stats;
    size_t reconnects_24h {0};
    std::chrono::system_clock::time_point reconnects_counted_since;
};

template<typename BUTTON_CLICK_CB, typename ITEM_CLICK_CB, typename FORGET_BUTTON_CLICK_CB, typename PROPERTIES_CLICK_CB, typename VIEW_CLICK_CB, typename ACTION_CLICK_CB>
void sidebar_list(
    ImGuiContext*,
    revere::assignment_state&,
    int selected,
    uint16_t width,
    std::vector<sidebar_list_ui_item>& labels,
    const std::string& button_label,
    BUTTON_CLICK_CB button_click_cb,
    ITEM_CLICK_CB item_click_cb,
    bool show_forget_button,
    FORGET_BUTTON_CLICK_CB forget_button_click_cb,
    bool show_properties_button,
    PROPERTIES_CLICK_CB properties_click_cb,
    bool show_view_button,
    VIEW_CLICK_CB view_click_cb,
    ACTION_CLICK_CB action_click_cb,   // fired for cards whose action_label is set
    float& cached_largest_label,
    const std::string& font_key_24 = "24.00",
    const std::string& font_key_22 = "22.00",
    const std::string& font_key_18 = "18.00"
)
{
    auto pos = ImGui::GetCursorPos();
    const float start_x = pos.x;
    const float start_y = pos.y;

    // Only calculate text sizes if cache is invalid (< 0) or list changed
    if(cached_largest_label < 0.0f)
    {
        float largest_label = 0;
        for(int i = 0; i < (int)labels.size(); ++i)
        {
            auto label_size = ImGui::CalcTextSize(labels[i].label.c_str());
            auto sub_label_size = ImGui::CalcTextSize(labels[i].sub_label.c_str());

            if(label_size.x > largest_label)
                largest_label = label_size.x;
            if(sub_label_size.x > largest_label)
                largest_label = sub_label_size.x;
        }
        cached_largest_label = largest_label;
    }

    // Store text rendering info for batching
    struct TextRenderInfo {
        ImVec2 position;
        std::string text;
        bool is_bold;
    };
    std::vector<TextRenderInfo> text_to_render;
    text_to_render.reserve(labels.size() * 2);

    // Card layout. Recording cards have two extra rows (bitrate / retention)
    // tucked between the IP and the buttons, so they're taller. Discovered
    // cards have no stats at all — using the tall layout there leaves a big
    // empty gap between the IP and the Record button. Detect which list this
    // is by looking for any stats anywhere in the list, and pick the layout
    // once for the whole list (mixed pitch in one list would break alignment).
    bool any_has_stats = false;
    for(const auto& lbl : labels)
    {
        if(!lbl.kbps.empty() || !lbl.retention.empty())
        {
            any_has_stats = true;
            break;
        }
    }
    const int card_height = any_has_stats ? 140 : 92;   // selectable height
    const int card_pitch  = any_has_stats ? 150 : 102;  // 10px gap between cards
    const int label_y     = 5;
    const int sub_label_y = 30;
    const int bitrate_y   = 54;
    const int retention_y = 74;
    // Leave a little room for the retention line (~20px tall at 18pt) before the buttons.
    const int buttons_y   = any_has_stats ? 101 : 54;

    // selectable list - first pass: interactive elements
    for(int i = 0; i < (int)labels.size(); ++i)
    {
        ImGui::PushID(i);

        auto name = r_utils::r_string_utils::format("##Object %d", i);

        // Note: Though the button is actually inside the selectable it has to come first because otherwise
        // the Selectable will steal the click event.
        // Smaller font + tighter buttons so a full row (e.g. Remove/Properties/
        // View) fits within the card width.
        ImFont* btn_font = r_ui_utils::fonts[font_key_18].inter_tight_semibold;
        if(btn_font)
            ImGui::PushFont(btn_font);
        const int button_width = 72;
        const int button_height = 28;
        // 72px minimum; labels that don't fit (e.g. "Properties") grow to fit with 10px each side.
        auto btn_size = [&](const char* label) {
            return ImVec2(std::max((float)button_width, ImGui::CalcTextSize(label).x + 20.0f), (float)button_height);
        };
        ImGui::SetCursorPos(ImVec2(pos.x+10, pos.y + buttons_y));
        if(ImGui::Button(button_label.c_str(), btn_size(button_label.c_str())))
        {
            item_click_cb(i);
            button_click_cb(i);
        }

        if(show_forget_button)
        {
            ImGui::SameLine();
            if(ImGui::Button("Forget", btn_size("Forget")))
                forget_button_click_cb(i);
        }

        if(show_properties_button)
        {
            ImGui::SameLine();
            if(ImGui::Button("Properties", btn_size("Properties")))
                properties_click_cb(i);
        }

        if(show_view_button)
        {
            ImGui::SameLine();
            if(ImGui::Button("View", btn_size("View")))
                view_click_cb(i);
        }

        if(!labels[i].action_label.empty())
        {
            ImGui::SameLine();
            if(ImGui::Button(labels[i].action_label.c_str(), btn_size(labels[i].action_label.c_str())))
                action_click_cb(i);
        }

        if(btn_font)
            ImGui::PopFont();

        ImGui::SetCursorPos(ImVec2(pos.x, pos.y));
        // Selection, hover and focus colors come from the theme (accent tint when selected).
        if (ImGui::Selectable(name.c_str(), i == selected, 0, ImVec2((float)width, (float)card_height))) {
            item_click_cb(i);
        }

        // GetCursorScreenPos() here allows the IMDrawList to scroll when the containing
        // window scrolls.
        auto cursor_pos = ImGui::GetCursorScreenPos();
        ImDrawList* draw_list = ImGui::GetWindowDrawList();
        draw_list->AddLine(ImVec2(cursor_pos.x, cursor_pos.y), ImVec2(cursor_pos.x + width, cursor_pos.y), ImGui::GetColorU32(r_ui_utils::theme::border_subtle));

        // Store text for batched rendering
        text_to_render.push_back({ImVec2(pos.x+10, pos.y + label_y), labels[i].label, true});
        text_to_render.push_back({ImVec2(pos.x+10, pos.y + sub_label_y), labels[i].sub_label, false});

        pos.y += card_pitch;

        ImGui::PopID();
    }

    // Second pass: batch render all text with same font together
    ImGui::PushFont(r_ui_utils::fonts[font_key_24].inter_tight_semibold);
    for(const auto& text_info : text_to_render)
    {
        if(text_info.is_bold)
        {
            ImGui::SetCursorPos(text_info.position);
            ImGui::Text("%s", text_info.text.c_str());
        }
    }
    ImGui::PopFont();

    ImGui::PushFont(r_ui_utils::fonts[font_key_22].inter_tight_regular);
    for(const auto& text_info : text_to_render)
    {
        if(!text_info.is_bold)
        {
            ImGui::SetCursorPos(text_info.position);
            ImGui::Text("%s", text_info.text.c_str());
        }
    }
    ImGui::PopFont();

    // Third pass: render labeled bitrate / retention rows. These replace the old
    // green/red health-dot indicator. If stream_health is error, the text is
    // rendered in red so the "something is wrong" signal is preserved.
    //
    // The rows are left-aligned below the IP address so they don't collide with
    // the camera name when the sidebar is narrow.
    ImGui::PushFont(r_ui_utils::fonts[font_key_18].inter_tight_regular);
    for(size_t i = 0; i < labels.size(); ++i)
    {
        const auto& lbl = labels[i];
        if(lbl.kbps.empty() && lbl.retention.empty() && !lbl.starting && !lbl.stopped)
            continue;

        float item_y = start_y + (float)i * (float)card_pitch;

        // Status is never colour alone: a problem gets a dot plus a word on the first row.
        const bool failed = (lbl.health == stream_health::failed);
        const bool not_receiving = (lbl.health == stream_health::not_receiving);
        const ImVec4 secondary = r_ui_utils::theme::text_secondary;

        auto status_row = [&](const ImVec4& dot, const ImVec4& text, const std::string& line) {
            ImGui::SetCursorPos(ImVec2(start_x + 10.0f, item_y + (float)bitrate_y));
            auto p = ImGui::GetCursorScreenPos();
            float r = 4.0f;  // 8px status dot
            ImGui::GetWindowDrawList()->AddCircleFilled(
                ImVec2(p.x + r, p.y + ImGui::GetTextLineHeight() * 0.5f), r, ImGui::GetColorU32(dot));
            ImGui::SetCursorPos(ImVec2(start_x + 10.0f + 2.0f * r + 6.0f, item_y + (float)bitrate_y));
            ImGui::TextColored(text, "%s", line.c_str());
        };

        if(lbl.stopped)
            status_row(r_ui_utils::theme::status_neutral_dot, secondary, "Stopped");
        else if(lbl.starting)
            status_row(r_ui_utils::theme::status_neutral_dot, secondary, "Starting...");
        else if(failed)
            status_row(r_ui_utils::theme::status_danger_dot, r_ui_utils::theme::status_danger_text, "Failed to start");
        else if(not_receiving)
            status_row(r_ui_utils::theme::status_warning_dot, r_ui_utils::theme::status_warning_text, "No video Â· bitrate: " + lbl.kbps);
        else if(!lbl.kbps.empty())
        {
            ImGui::SetCursorPos(ImVec2(start_x + 10.0f, item_y + (float)bitrate_y));
            ImGui::TextColored(secondary, "bitrate: %s", lbl.kbps.c_str());
        }

        if(!lbl.retention.empty())
        {
            ImGui::SetCursorPos(ImVec2(start_x + 10.0f, item_y + (float)retention_y));
            if(failed)
                ImGui::TextColored(r_ui_utils::theme::status_danger_text, "%s", lbl.retention.c_str());
            else ImGui::TextColored(secondary, "retention: %s", lbl.retention.c_str());
        }
    }
    ImGui::PopFont();
}

template<typename OK_CB>
void download_revere_cloud_modal(
    ImGuiContext*,
    const std::string& name,
    OK_CB ok_cb
)
{
    if (begin_modal(name.c_str()))
    {
        ImGui::Text("We opened a browser with the download links for the Revere Cloud version you need.");
        ImGui::Text("Restart Revere after you install Revere Cloud.");

        ImGui::Spacing();

        if(ImGui::Button("Ok"))
        {
            ok_cb();
            ImGui::CloseCurrentPopup();
        }

        ImGui::EndPopup();
    }
}

// Whether About Revere Cloud is showing the terms, between frames.
struct about_revere_cloud_state
{
    bool showing_terms {false};
};

// About Revere Cloud, with its in-app install (r_vss/r_cloud_install.h). A release
// build installs or updates it here, after the terms, and so does a dev build, from
// a release, under a warning; any other build opens the download page, as before.
//   install_cb(bool accept_terms): start the install; accept_terms when the user
//     agreed to the terms just now.
//   download_cb(): open the download page.  open_url_cb(url): open a link.
template<typename INSTALL_CB, typename DOWNLOAD_CB, typename OPEN_URL_CB, typename CLOSE_CB>
void about_revere_cloud_modal(
    ImGuiContext*,
    const std::string& name,
    const r_vss::r_cloud_install_status& s,
    about_revere_cloud_state& ms,
    INSTALL_CB install_cb,
    DOWNLOAD_CB download_cb,
    OPEN_URL_CB open_url_cb,
    CLOSE_CB close_cb
)
{
    using r_vss::r_cloud_state;
    const float width = 640.0f;
    ImGui::SetNextWindowSize(ImVec2(width, 0));
    if (begin_modal(name.c_str()))
    {
        auto paragraph = [&](const std::string& text, const ImVec4* color = nullptr) {
            ImGui::SetCursorPosX(16.0f);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width - 32.0f);
            if(color)
                ImGui::PushStyleColor(ImGuiCol_Text, *color);
            ImGui::TextWrapped("%s", text.c_str());
            if(color)
                ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
        };
        // A row of buttons, centred; returns the index of the one clicked, or -1.
        auto buttons = [&](const std::vector<std::string>& labels) {
            const float bw = 190.0f;
            const float total = bw * labels.size() + ImGui::GetStyle().ItemSpacing.x * (labels.size() - 1);
            ImGui::SetCursorPosX((width - total) * 0.5f);
            int clicked = -1;
            for(size_t i = 0; i < labels.size(); ++i)
            {
                if(i > 0)
                    ImGui::SameLine();
                if(ImGui::Button(labels[i].c_str(), ImVec2(bw, 0)))
                    clicked = (int)i;
            }
            return clicked;
        };
        auto close = [&]() {
            ms.showing_terms = false;
            close_cb();
            ImGui::CloseCurrentPopup();
        };

        ImGui::Spacing();
        ImGui::Spacing();
        paragraph("Revere Cloud is an optional plugin for Revere that connects your system to the Revere Cloud infrastructure and enables the Revere mobile app to access your cameras remotely. Some Revere Cloud features require paying for service (and some do not).");
        ImGui::Spacing();
        paragraph("Revere Cloud is not open source. Revere works fully without it.", &r_ui_utils::theme::text_secondary);
        ImGui::Spacing();

        if(!s.dev_warning.empty())
        {
            paragraph(s.dev_warning, &r_ui_utils::theme::status_warning_text);
            ImGui::Spacing();
        }

        const bool installing = s.state == r_cloud_state::installing;
        if(installing)
            paragraph("Installing Revere Cloud...");
        else if(s.state == r_cloud_state::installed)
            paragraph("Revere Cloud is installed and running. Its pairing code is under Plugins.");
        else if(s.state == r_cloud_state::needs_update || s.state == r_cloud_state::failed_check)
            paragraph(cloud_skipped_text(r_vss::cloud_state_name(s.state)));
        if(!installing && !s.error_kind.empty())
        {
            paragraph(cloud_install_error_text(s.error_kind), &r_ui_utils::theme::status_danger_text);
            if(!s.error_detail.empty())
                paragraph(s.error_detail, &r_ui_utils::theme::text_secondary);
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        if(ms.showing_terms && s.can_install)
        {
            paragraph(std::string("Revere Cloud connects this system to Revere's servers. By installing it you agree to the Revere Cloud terms (version ") +
                      r_vss::REVERE_CLOUD_TERMS_VERSION + ").");
            ImGui::Spacing();
            switch(buttons({"View the terms", "Agree and install", "Cancel"}))
            {
                case 0: open_url_cb(r_vss::REVERE_CLOUD_TERMS_URL); break;
                case 1: ms.showing_terms = false; install_cb(true); break;
                case 2: ms.showing_terms = false; break;
                default: break;
            }
        }
        else
        {
            std::vector<std::string> labels;
            std::string action;
            if(s.can_install)
            {
                action = s.state == r_cloud_state::needs_update ? "Update Revere Cloud"
                       : s.state == r_cloud_state::failed_check ? "Reinstall Revere Cloud"
                       : "Install Revere Cloud";
                labels.push_back(action);
            }
            // Builds that can't install it themselves, and releases with no plugin for this platform.
            const bool offer_download = (!s.can_install && !installing && s.state != r_cloud_state::installed) ||
                                        s.error_kind == "not_available";
            if(offer_download)
                labels.push_back("Download page");
            labels.push_back("Close");

            int clicked = buttons(labels);
            if(clicked >= 0)
            {
                const auto& label = labels[clicked];
                if(label == action)
                {
                    if(s.terms_accepted)
                        install_cb(false);
                    else
                        ms.showing_terms = true;
                }
                else if(label == "Download page")
                {
                    download_cb();
                    close();
                }
                else
                    close();
            }
        }

        ImGui::Spacing();
        ImGui::EndPopup();
    }
}

// The Plugins window (r_vss/r_plugin_store.h): what the release's signed list offers, and what each plugin's state
// is, with Install, Update, Remove, Undo and Restart now. The words are plugin_store_text.h's (the web UI's Plugins tab
// says the same).
//   action_cb(entry, action): do one of store_action on that entry (a link entry's open_site opens its url).
//   retry_cb(): ask for the list again.  close_cb(): the window was closed.
template<typename ACTION_CB, typename RETRY_CB, typename CLOSE_CB>
void plugin_store_modal(
    ImGuiContext*,
    const std::string& name,
    const r_vss::r_store_status& s,
    bool can_open_settings,
    bool can_restart,
    const std::string& error,
    ACTION_CB action_cb,
    RETRY_CB retry_cb,
    CLOSE_CB close_cb
)
{
    const float width = 720.0f;
    ImGui::SetNextWindowSize(ImVec2(width, 0));
    if (begin_modal(name.c_str()))
    {
        auto tone_color = [](store_tone t) {
            switch(t)
            {
                case store_tone::ok: return r_ui_utils::theme::status_success_text;
                case store_tone::warning: return r_ui_utils::theme::status_warning_text;
                case store_tone::error: return r_ui_utils::theme::status_danger_text;
                default: return r_ui_utils::theme::text_secondary;
            }
        };
        auto paragraph = [&](const std::string& text, const ImVec4* color = nullptr) {
            ImGui::SetCursorPosX(16.0f);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width - 32.0f);
            if(color)
                ImGui::PushStyleColor(ImGuiCol_Text, *color);
            ImGui::TextWrapped("%s", text.c_str());
            if(color)
                ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
        };

        ImGui::Spacing();
        paragraph("Plugins", nullptr);
        paragraph("Add-ons for this Revere, installed from the signed list for this version.", &r_ui_utils::theme::text_secondary);
        ImGui::Spacing();

        if(!s.dev_warning.empty())
            paragraph(s.dev_warning, &r_ui_utils::theme::status_warning_text);
        for(const auto& updated : s.auto_updated)
            paragraph("Updated at start: " + updated, &r_ui_utils::theme::status_success_text);
        if(s.restart_needed)
            paragraph(store_restart_note(can_restart), &r_ui_utils::theme::status_warning_text);
        // What the last action was refused with (an install that wouldn't start, a removal that couldn't be marked).
        if(!error.empty())
            paragraph(error, &r_ui_utils::theme::status_danger_text);

        if(s.load == r_vss::r_store_load::not_opened || s.load == r_vss::r_store_load::loading)
            paragraph("Loading plugins...", &r_ui_utils::theme::text_secondary);
        else if(s.load == r_vss::r_store_load::unavailable)
        {
            paragraph(r_vss::store_unavailable_text(s.unavailable_kind), &r_ui_utils::theme::status_danger_text);
            ImGui::SetCursorPosX(16.0f);
            if(ImGui::Button("Try again"))
                retry_cb();
        }
        else
        {
            ImGui::BeginChild("##store_entries", ImVec2(width - 16.0f, 380.0f), true);
            for(size_t i = 0; i < s.entries.size(); ++i)
            {
                const auto& e = s.entries[i];
                ImGui::PushID((int)i);
                auto status = store_entry_status(e, s.entries, s.release_version);
                ImGui::TextUnformatted(e.entry.name.c_str());
                if(e.entry.beta)
                {
                    ImGui::SameLine();
                    ImGui::TextColored(r_ui_utils::theme::status_warning_text, "Beta");
                }
                ImGui::SameLine();
                ImGui::TextColored(r_ui_utils::theme::text_secondary, "%s",
                                   e.entry.source == r_vss::r_catalog_source::closed ? "Not open source" : "Open source");
                ImGui::PushTextWrapPos(width - 48.0f);
                ImGui::TextColored(r_ui_utils::theme::text_secondary, "%s", e.entry.description.c_str());
                ImGui::TextColored(tone_color(status.tone), "%s", status.text.c_str());
                auto terms_note = store_terms_note(e);
                if(!terms_note.empty())
                    ImGui::TextWrapped("%s", terms_note.c_str());
                if(e.can_remove)
                    ImGui::TextColored(r_ui_utils::theme::text_secondary, "%s", store_remove_note(e).c_str());
                if(!e.error_detail.empty() && !e.error_kind.empty())
                    ImGui::TextColored(r_ui_utils::theme::text_secondary, "%s", e.error_detail.c_str());
                ImGui::PopTextWrapPos();
                if(e.needs_terms && !e.entry.terms_url.empty() && (e.can_install || e.can_update))
                {
                    if(ImGui::Button("View the terms"))
                        action_cb(e, store_action::view_terms);
                    ImGui::SameLine();
                }
                for(const auto& b : store_entry_buttons(e, s.entries, can_open_settings, can_restart))
                {
                    if(ImGui::Button((b.label + "##b").c_str()))
                        action_cb(e, b.action);
                    ImGui::SameLine();
                }
                ImGui::NewLine();
                ImGui::Separator();
                ImGui::PopID();
            }
            ImGui::EndChild();
        }

        ImGui::Spacing();
        paragraph(store_network_note, &r_ui_utils::theme::text_secondary);
        ImGui::Spacing();
        ImGui::SetCursorPosX(16.0f);
        if(ImGui::Button("Close"))
        {
            close_cb();
            ImGui::CloseCurrentPopup();
        }
        ImGui::Spacing();
        ImGui::EndPopup();
    }
}

// Asks to update a Revere Cloud built for an older Revere, once its update is found
// (r_cloud_install::check_for_update()), and shows the update through to the end.
// The terms are shown first only if their version changed since they were accepted.
//   update_cb(bool accept_terms): start the update; accept_terms when the user
//     agreed to the terms just now.
//   open_url_cb(url): open a link.  close_cb(): "Not now", or close when done.
template<typename UPDATE_CB, typename OPEN_URL_CB, typename CLOSE_CB>
void update_revere_cloud_modal(
    ImGuiContext*,
    const std::string& name,
    const r_vss::r_cloud_install_status& s,
    UPDATE_CB update_cb,
    OPEN_URL_CB open_url_cb,
    CLOSE_CB close_cb
)
{
    using r_vss::r_cloud_state;
    const float width = 600.0f;
    ImGui::SetNextWindowSize(ImVec2(width, 0));
    if (begin_modal(name.c_str()))
    {
        auto paragraph = [&](const std::string& text, const ImVec4* color = nullptr) {
            ImGui::SetCursorPosX(16.0f);
            ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + width - 32.0f);
            if(color)
                ImGui::PushStyleColor(ImGuiCol_Text, *color);
            ImGui::TextWrapped("%s", text.c_str());
            if(color)
                ImGui::PopStyleColor();
            ImGui::PopTextWrapPos();
        };
        auto buttons = [&](const std::vector<std::string>& labels) {
            const float bw = 180.0f;
            const float total = bw * labels.size() + ImGui::GetStyle().ItemSpacing.x * (labels.size() - 1);
            ImGui::SetCursorPosX((width - total) * 0.5f);
            int clicked = -1;
            for(size_t i = 0; i < labels.size(); ++i)
            {
                if(i > 0)
                    ImGui::SameLine();
                if(ImGui::Button(labels[i].c_str(), ImVec2(bw, 0)))
                    clicked = (int)i;
            }
            return clicked;
        };
        auto close = [&]() {
            close_cb();
            ImGui::CloseCurrentPopup();
        };

        ImGui::Spacing();
        ImGui::Spacing();

        if(s.state == r_cloud_state::installing)
        {
            paragraph("Updating Revere Cloud...");
            ImGui::Spacing();
            // It carries on if the window closes; About Revere Cloud shows how it went.
            if(buttons({"Hide"}) == 0)
                close();
        }
        else if(s.state == r_cloud_state::installed)
        {
            paragraph("Revere Cloud is updated and running.");
            ImGui::Spacing();
            if(buttons({"Close"}) == 0)
                close();
        }
        else if(!s.error_kind.empty())
        {
            paragraph(cloud_install_error_text(s.error_kind), &r_ui_utils::theme::status_danger_text);
            if(!s.error_detail.empty())
                paragraph(s.error_detail, &r_ui_utils::theme::text_secondary);
            ImGui::Spacing();
            std::vector<std::string> labels;
            if(s.can_install)
                labels.push_back("Try again");
            labels.push_back("Close");
            int clicked = buttons(labels);
            if(clicked >= 0 && labels[clicked] == "Try again")
                update_cb(false);
            else if(clicked >= 0)
                close();
        }
        else
        {
            std::string text = "This version of Revere needs a newer Revere Cloud, so Revere Cloud isn't running. ";
            text += s.update_version.empty() ? std::string("An update is available.")
                                             : "An update (from release " + s.update_version + ") is available.";
            paragraph(text);
            ImGui::Spacing();
            paragraph("Update Revere Cloud now?");
            if(!s.dev_warning.empty())
            {
                ImGui::Spacing();
                paragraph(s.dev_warning, &r_ui_utils::theme::status_warning_text);
            }
            if(!s.terms_accepted)
            {
                ImGui::Spacing();
                paragraph(std::string("The Revere Cloud terms have changed. By updating you agree to the Revere Cloud terms (version ") +
                          r_vss::REVERE_CLOUD_TERMS_VERSION + ").");
            }
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            std::vector<std::string> labels;
            if(!s.terms_accepted)
                labels.push_back("View the terms");
            const std::string update = s.terms_accepted ? "Update" : "Agree and update";
            if(s.can_install)
                labels.push_back(update);
            labels.push_back("Not now");
            int clicked = buttons(labels);
            if(clicked >= 0)
            {
                const auto& label = labels[clicked];
                if(label == "View the terms")
                    open_url_cb(r_vss::REVERE_CLOUD_TERMS_URL);
                else if(label == update)
                    update_cb(!s.terms_accepted);
                else
                    close();
            }
        }

        ImGui::Spacing();
        ImGui::EndPopup();
    }
}

}

#endif
