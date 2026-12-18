
#include "r_storage/r_thumb_storage_file.h"
#include "r_utils/r_file.h"
#include <atomic>
#include <cstdlib>
#include <ctime>
#include <filesystem>

#ifdef IS_WINDOWS
#include <windows.h>
#else
#include <csignal>      // the headless restart asked for from the web UI
#include <unistd.h>
#endif
#include <SDL.h>
#ifdef IS_WINDOWS
#include <SDL_syswm.h>
#include <dwmapi.h>
#pragma comment(lib, "dwmapi.lib")
#endif

#include "macos_activation.h"
#include "render_policy.h"
#include "x11_errors.h"
#include "vision_launch.h"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include "imgui/imgui_impl_sdl2.h"
#include "imgui/imgui_impl_sdlrenderer.h"

#include <tray.hpp>

#include <string>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <fstream>
#include <cmath>
#include <algorithm>
#include <vector>

#include "r_utils/r_string_utils.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_crash_handler.h"
#include "r_utils/r_uuid.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_process.h"
#include "r_utils/r_restart.h"
#include "r_utils/r_malloc_tuning.h"
#include "r_utils/r_args.h"
#include "r_utils/r_startup.h"
#include "r_utils/r_time_utils.h"
#include "r_disco/r_agent.h"
#include "r_disco/r_devices.h"
#include "r_disco/r_camera.h"
#include "r_vss/r_stream_keeper.h"
#include "r_vss/r_disk_benchmark.h"
#include "r_vss/r_build_info.h"
#include "r_vss/r_storage_ops.h"
#include "r_utils/r_nullable.h"
#include "r_utils/r_file.h"
#include "r_storage/r_md_storage_file.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_pipeline/r_stream_info.h"
#include "r_pipeline/r_gst_source.h"
#include "r_av/r_video_decoder.h"
#include "r_ui_utils/stb_image.h"
#include "r_ui_utils/font_catalog.h"
#include "r_ui_utils/theme.h"
#include "r_utils/3rdparty/json/json.h"
#include "r_ui_utils/texture.h"
#include "r_ui_utils/texture_loader.h"
#include "r_ui_utils/wizard.h"
#include "r_vss/r_rtsp_auth.h"

// Define the fonts global variable for this app
std::unordered_map<std::string, r_ui_utils::font_catalog> r_ui_utils::fonts;

#include "utils.h"
#include "tray_companion.h"
#include "cloud_download.h"
#include "r_utils/r_secure_store.h"
#include "r_utils/r_platform.h"
#include "r_utils/r_app_instance.h"
#include "r_utils/r_shutdown_signal.h"
#include "r_utils/r_qr_code.h"
#include <cstdio>
#include "gl_utils.h"

#include "imgui_ui.h"
#include "main_window.h"
#include "dialogs.h"
#include "r_vss/r_substream_recorder.h"
#include "camera_properties_pane.h"
#include "r_vss/r_camera_source_info.h"
#include "r_vss/r_camera_stats.h"
#include "r_vss/r_motion_engine.h"
#include "assignment_state.h"
#include "r_disco/r_record_file.h"
#include "streams_state.h"
#include "configure_state.h"
#include "scope_end.h"
#include "service_unit.h"
#include "service_access.h"
#include "rtsp_source_camera_config.h"

#include "R_32x32.h"
// R_32x32_png && R_32x32_png_len

// Version info, stamped from git on every build (r_vss/r_build_info.h):
//   r_vss::revere_release_version() - e.g. "0.0.1" on a tag, "0.0.1-5-ga1b2c3d" after it
//   r_vss::revere_version()         - the same, with "-dirty" for uncommitted changes
//   r_vss::revere_git_revision()    - short git hash, e.g. "a1b2c3d"
//   r_vss::revere_git_describe()    - git describe output, e.g. "v1.0.0-5-ga1b2c3d"
//   r_vss::revere_build_number()    - commits up to HEAD, e.g. 273
//
// https://github.com/dicroce/revere/releases/download/v0.0.1/revere-v0.0.1-x86_64-windows-setup.exe
//                                                            revere-v0.0.1-x86_64-linux.flatpak
//                                                            revere-v0.0.1-x86_64-macos.dmg
//                                                            revere_cloud-v0.0.1-x86_64-windows-setup.exe
//                                                            revere_cloud-v0.0.1-x86_64-linux.run
//                                                            revere_cloud-v0.0.1-x86_64-macos.command

using namespace std;
using namespace r_utils;
using namespace revere;

// Names the single-instance lock and --quit's request (see r_app_instance).
// Installed builds depend on it: don't change it.
static const char* REVERE_INSTANCE_NAME = "Revere";

#ifndef IS_MACOS
// Fire-and-forget process launch for the per-camera "View" overlay windows.
// macOS uses _launch_vision() below.
static void _launch_detached(const std::string& cmd)
{
    try
    {
        r_utils::r_process p(cmd, true);
        p.start();
    }
    catch(const std::exception& e)
    {
        R_LOG_ERROR("launch failed: %s (%s)", e.what(), cmd.c_str());
    }
}
#endif

#ifdef IS_MACOS
// Opens Vision (with `args`, if any) in front of revere. False if there's no
// Vision to open; the caller tells the user.
static bool _launch_vision(const vector<string>& args)
{
    auto app = find_vision_app(r_fs::working_directory());
    if(app.empty())
    {
        R_LOG_ERROR("vision launch failed: no runnable vision.app next to revere.app or in /Applications");
        return false;
    }
    // Lets it come to the front; without this, macOS 14+ keeps it behind our window.
    yield_activation_to("com.revere.vision");
    open_app(app, args);
    return true;
}

static const char* VISION_NOT_FOUND = "Couldn't find Vision. It belongs next to Revere: Vision.app in Applications.";
#endif

// Strip the [0] [1] [2]... backtrace lines that r_utils exceptions append to
// what() so the user-facing error modal shows only the human-readable cause.
static string _user_friendly_error(const std::exception& e)
{
    string msg = e.what();
    auto pos = msg.find('\n');
    if(pos == string::npos)
        return msg;
    // Trim any trailing whitespace/CR before the first newline.
    while(pos > 0 && (msg[pos-1] == '\r' || msg[pos-1] == ' ' || msg[pos-1] == '\t'))
        --pos;
    return msg.substr(0, pos);
}

// Format the per-camera retention string as "N of M days", where N is the
// current days on disk and M is the steady-state capacity of the ring file at
// the current bitrate (file_bytes / bytes_per_second). The wizard sizes the
// ring file to hold the user's requested days at the expected bitrate, so
// capacity is effectively the user's target — and reflects reality if the
// runtime bitrate diverges. Both numbers are floored; current is clamped at
// capacity so a transient bitrate dip doesn't render as e.g. "15 of 5 days".
// A time, ms since the epoch, as this computer's local time: "Dec 10, 2:14 AM".
static string _local_time_text(int64_t ms)
{
    time_t t = (time_t)(ms / 1000);
    struct tm local {};
#ifdef IS_WINDOWS
    localtime_s(&local, &t);
#else
    localtime_r(&t, &local);
#endif
    char day[16], clock[16];
    strftime(day, sizeof(day), "%b %d", &local);
    strftime(clock, sizeof(clock), "%I:%M %p", &local);
    string d = day, c = clock;
    // No leading zeros: "Dec 9, 2:14 AM".
    if(d.size() > 4 && d[4] == '0')
        d.erase(4, 1);
    if(!c.empty() && c[0] == '0')
        c.erase(0, 1);
    return d + ", " + c;
}

static string _format_retention_days(const r_disco::r_camera& cam, int64_t bytes_per_second, double current_days)
{
    int64_t n_blocks = cam.n_record_file_blocks.is_null() ? 0 : cam.n_record_file_blocks.value();
    int64_t block_size = cam.record_file_block_size.is_null() ? 0 : cam.record_file_block_size.value();

    // No usable ring-size info or no bitrate yet — just show what's on disk.
    if(n_blocks <= 0 || block_size <= 0 || bytes_per_second <= 0)
        return r_string_utils::format("%lld days", (long long)current_days);

    int64_t file_bytes = n_blocks * block_size;
    double capacity_days = (double)file_bytes / (double)bytes_per_second / 86400.0;

    // Once current has caught up to capacity (steady-state, ring is full), the
    // "of M" half adds no information — both numbers track the same value as
    // bitrate jitters. Drop it. Note: current can legitimately exceed capacity
    // when video is sparse (low-motion stretches pack more wall-time per byte
    // than the average bitrate predicts), so don't clamp.
    if(current_days + 1.0 >= capacity_days)
        return r_string_utils::format("%lld days", (long long)current_days);

    return r_string_utils::format("%lld of %lld days",
        (long long)current_days,
        (long long)capacity_days);
}

struct revere_ui_state
{
    int recording_selected_item {-1};
    int discovered_selected_item {-1};
    vector<revere::sidebar_list_ui_item> recording_items;
    vector<revere::sidebar_list_ui_item> discovered_items;
    string friendly_name;
    string ipv4;
    string restream_url;
    string kbps;
    string retention;

    // camera properties dialog
    bool is_doorbell {false};
    // A doorbell's press source ("onvif" or "reolink_email"), and what the Doorbell section shows about its presses.
    std::string press_source {"onvif"};
    revere::doorbell_view door_view;
    std::chrono::steady_clock::time_point door_view_read;
    bool do_motion_detection {false};
    bool do_motion_pruning {false};
    std::string min_continuous_recording_hours {"24"};
    std::string motion_tier {"auto"};
    std::string motion_tier_status;
    std::string rtsp_transport {"TCP"};
    std::string rtsp_transport_status;
    // "main" or "sub": which stream the camera records from (r_camera::record_from), edited in its properties.
    std::string record_from {"main"};

    // camera removal dialog
    bool delete_camera_files {false};
    std::string camera_to_remove_name;
    // camera stop dialog: the camera, and what the dialog calls it
    std::string camera_to_stop_id;
    std::string camera_to_stop_name;

    // plugin uninstall dialog: the plugin, and what the dialog calls it. Once it's
    // marked, restart_requested has the main loop restart revere, which deletes it.
    std::string plugin_to_uninstall;
    std::string plugin_to_uninstall_label;
    // The Plugins window's Settings: the plugin whose settings to open in its pane, taken by the main loop.
    std::string open_plugin_settings;
    bool restart_requested {false};
    std::string uninstall_error;

    bool minimize_requested {false};

    // Cached values for performance optimization
    float recording_largest_label {-1.0f};  // -1 means needs recalculation
    float discovered_largest_label {-1.0f}; // -1 means needs recalculation

    // Cached system plugins list (updated periodically, not per-frame)
    vector<string> loaded_system_plugins;

    // The recording cameras as of the last list update, and the camera pane's
    // stats (read in the background; set once the cache exists in main()).
    map<string, r_disco::r_camera> assigned_cameras;
    r_vss::camera_stats_cache* camera_stats {nullptr};

    // The selected recording camera, for the stats cache to read.
    r_nullable<r_disco::r_camera> selected_recording_camera() const
    {
        r_nullable<r_disco::r_camera> out;
        if(recording_selected_item >= 0 && recording_selected_item < (int)recording_items.size())
        {
            auto it = assigned_cameras.find(recording_items[recording_selected_item].camera_id);
            if(it != assigned_cameras.end())
                out.set_value(it->second);
        }
        return out;
    }
    void reset_selection()
    {
        recording_selected_item = -1;
        discovered_selected_item = -1;
        friendly_name.clear();
        ipv4.clear();
        restream_url.clear();
        kbps.clear();
        retention.clear();
    }
    bool recording_selected() const {return (recording_selected_item != -1)?true:false;}
    bool discovered_selected() const {return (discovered_selected_item != -1)?true:false;}
    r_nullable<string> selected_camera_id() const
    {
        r_nullable<string> output;
        if(recording_selected())
        {
            if(recording_selected_item >= 0 && recording_selected_item < (int)recording_items.size())
                output.set_value(recording_items[recording_selected_item].camera_id);
        }
        else
        {
            if(discovered_selected_item >= 0 && discovered_selected_item < (int)discovered_items.size())
                output.set_value(discovered_items[discovered_selected_item].camera_id);
        }
        return output;
    }
};

// Global SDL renderer pointer for texture operations
static SDL_Renderer* g_renderer = nullptr;

extern ImGuiContext *GImGui;

static std::string _get_storage_path(const std::string& record_file_path);

// "H.264 \xC2\xB7 640 \xC3\x97 480", for a camera's substream or a profile.
static std::string _stream_title(const std::string& codec, int width, int height)
{
    return r_disco::stream_title(codec, width, height);
}

static std::string _stream_summary(const r_disco::r_camera& camera)
{
    return _stream_title(camera.sub_video_codec.is_null() ? std::string() : camera.sub_video_codec.value(),
        camera.sub_width.is_null() ? 0 : camera.sub_width.value(),
        camera.sub_height.is_null() ? 0 : camera.sub_height.value());
}

void _assign_camera(revere::assignment_state& as, r_disco::r_devices& devices)
{
    auto c = as.camera.value();

    c.rtsp_username = as.rtsp_username;
    c.rtsp_password = as.rtsp_password;
    if(!as.selected_profile_token.empty())
        c.onvif_profile_token = as.selected_profile_token;
    c.friendly_name = as.camera_friendly_name;
    c.record_file_path = as.file_name;
    if(!as.num_storage_file_blocks.is_null())
        c.n_record_file_blocks = as.num_storage_file_blocks.value();
    if(!as.storage_file_block_size.is_null())
        c.record_file_block_size = as.storage_file_block_size.value();
    c.do_motion_detection.set_value(as.do_motion_detection);
    c.motion_detection_file_path.set_value(as.motion_detection_file_path);

    // The smaller stream, when the box was ticked. Unticked (or never asked) leaves it off, with no second stream.
    if(as.sub_can_ask && as.use_substream)
        r_disco::substream_copy(as.sub_found, c);

    devices.assign_camera(c);
}

static string _make_file_name(string name)
{
    replace(begin(name), end(name), ' ', '_');
    return name + ".nts";
}

// Resolution and framerate from a camera's recording file (the same reading
// /cameras reports). Reading it opens the recording file and its catalog and
// reads a key frame, which on a busy recording disk can take seconds, so it
// never runs on the UI thread: the UI shows the last value read, and an entry
// over a minute old is re-read on a background thread, at most one read per
// camera at a time. (Every camera's entry goes stale in the same frame, so
// reading inline stacked one slow read per camera into a single frame — long
// enough for Windows to call the app hung and close it.)
namespace
{
struct source_info_entry
{
    chrono::steady_clock::time_point read_at {};
    bool read_once {false};
    bool reading {false};
    bool stopped {false};  // its files are being deleted: no more reads
    bool drop_when_read {false};  // the delete finished first: the read drops the entry
    r_vss::camera_source_info info;
};

// Never destroyed: a read thread may still be finishing when the app exits.
struct source_info_cache
{
    mutex lock;
    condition_variable read_done;
    map<string, source_info_entry> entries;
};

source_info_cache& _source_info_cache()
{
    static auto* c = new source_info_cache();
    return *c;
}
}

static r_vss::camera_source_info _cached_source_info(const r_disco::r_camera& cam)
{
    auto& c = _source_info_cache();
    lock_guard<mutex> g(c.lock);
    auto& e = c.entries[cam.id];
    auto stale = !e.read_once || (chrono::steady_clock::now() - e.read_at) >= chrono::seconds(60);
    if(stale && !e.reading && !e.stopped && !cam.record_file_path.is_null())
    {
        e.reading = true;
        try
        {
            thread([id = cam.id, path = _get_storage_path(cam.record_file_path.value())]() {
                auto info = r_vss::read_camera_source_info(path);  // swallows its own errors
                auto& c = _source_info_cache();
                {
                    lock_guard<mutex> g(c.lock);
                    auto& e = c.entries[id];
                    if(e.drop_when_read)
                        c.entries.erase(id);
                    else
                    {
                        e.info = info;
                        e.read_at = chrono::steady_clock::now();
                        e.read_once = true;
                        e.reading = false;
                    }
                }
                c.read_done.notify_all();
            }).detach();
        }
        catch(const std::exception& ex)
        {
            // No thread: leave the entry stale so a later frame tries again.
            e.reading = false;
            R_LOG_ERROR("Unable to start a source info read for camera %s: %s", cam.id.c_str(), ex.what());
        }
    }
    return e.info;
}

// While a camera's files are deleted: no source info reads of it, and none in
// flight (a read keeps the .nts open, and on Windows an open file can't be
// deleted). Afterwards its entry is dropped, so a camera added back starts fresh.
class source_info_reads_stopped
{
public:
    explicit source_info_reads_stopped(const string& camera_id) : _camera_id(camera_id)
    {
        auto& c = _source_info_cache();
        unique_lock<mutex> g(c.lock);
        c.entries[_camera_id].stopped = true;
        if(!c.read_done.wait_for(g, chrono::seconds(30), [&]() { return !c.entries[_camera_id].reading; }))
            R_LOG_ERROR("Source info read of camera %s still running after 30s", _camera_id.c_str());
    }
    ~source_info_reads_stopped()
    {
        auto& c = _source_info_cache();
        lock_guard<mutex> g(c.lock);
        auto it = c.entries.find(_camera_id);
        if(it == c.entries.end())
            return;
        // A read that outlived the wait drops the entry itself when it ends.
        if(it->second.reading)
            it->second.drop_when_read = true;
        else c.entries.erase(it);
    }
    source_info_reads_stopped(const source_info_reads_stopped&) = delete;
    source_info_reads_stopped& operator=(const source_info_reads_stopped&) = delete;
private:
    string _camera_id;
};

void _update_list_ui(revere_ui_state& ui_state, r_disco::r_devices& devices, r_vss::r_stream_keeper& streamKeeper)
{
    // Use cached versions to avoid blocking the UI thread
    auto assigned_cameras = devices.get_assigned_cameras_cached();

    map<string, r_disco::r_camera> assigned;
    for(auto& c: assigned_cameras)
        assigned[c.id] = c;

    // Get stream status for all cameras to populate kbps and retention (already cached/non-blocking)
    auto stream_status = streamKeeper.fetch_stream_status();
    map<string, decltype(stream_status)::value_type> status_by_id;
    for(auto& status : stream_status)
        status_by_id[status.camera.id] = status;

    ui_state.assigned_cameras = assigned;
    auto now_wall = chrono::system_clock::now();

    ui_state.recording_items.clear();
    for(auto& c : assigned)
    {
        revere::sidebar_list_ui_item item;
        item.label = c.second.friendly_name.value();
        item.sub_label = c.second.ipv4.value();
        item.camera_id = c.first;
        item.codec = c.second.video_codec.is_null() ? string() : c.second.video_codec.value();
        auto source = _cached_source_info(c.second);
        if(!source.resolution.is_null())
            item.resolution = r_string_utils::format("%u \xC3\x97 %u", (unsigned)source.resolution.value().first, (unsigned)source.resolution.value().second);
        if(!source.framerate.is_null() && source.framerate.value() > 0.0f)
            item.frame_rate = r_string_utils::format("%g fps", (double)source.framerate.value());
        item.motion_detection = c.second.do_motion_detection;
        if(ui_state.camera_stats)
            item.stats = ui_state.camera_stats->get(c.first);
        item.reconnects_24h = streamKeeper.reconnects().count_since(c.first, now_wall - chrono::hours(24));
        item.reconnects_counted_since = streamKeeper.reconnects().started_at();
        auto hold_n = devices.get_address_check(c.first);
        if(!hold_n.is_null())
        {
            item.address_held = true;
            item.address_since_ms = hold_n.value().since_ms;
            item.address_notice = r_disco::address_check_message();
            if(const auto device = r_disco::address_check_device_line(hold_n.value()); !device.empty())
                item.address_notice += "\n" + device;
            item.sub_label += " \xC2\xB7 different device?";
        }
        auto move_n = devices.get_camera_move(c.first);
        if(!move_n.is_null())
        {
            item.move_notice = r_disco::camera_move_message(move_n.value());
            item.move_held = move_n.value().status == "held";
            if(item.move_held)
                item.sub_label += " \xC2\xB7 moved?";
        }

        // Stopped on purpose (r_camera::stopped): not running, so no stream status, and not "starting" either.
        if(c.second.stopped)
        {
            item.stopped = true;
            item.health = revere::stream_health::stopped;
            item.stopped_notice = revere::stopped_notice(c.second.stopped_by, c.second.stopped_at_ms, _local_time_text);
        }
        // Populate kbps, retention, and health if stream status is available
        else if(status_by_id.find(c.first) != status_by_id.end())
        {
            auto& status = status_by_id[c.first];
            if(status.failed)
            {
                // Recording context construction is failing (e.g. legacy nanots v1
                // file). Show the cause in the card so the user has a hint about
                // what's wrong without digging through logs.
                item.kbps = "failed to start";
                item.retention = status.failure_message;
                item.health = revere::stream_health::failed;

                // The most common cause is the recording file having gone missing
                // (moved aside by hand, or a failed/interrupted allocation). The
                // stream keeper can't recover from that on its own, so offer a
                // one-click re-create instead of making the user remove + re-add.
                const auto& cam = c.second;
                if(!cam.record_file_path.is_null() && !r_fs::file_exists(_get_storage_path(cam.record_file_path.value())))
                {
                    item.retention = "recording file missing";
                    item.action_label = "Repair";
                }
            }
            else
            {
                item.kbps = r_string_utils::format("%ld kbps", (status.bytes_per_second*8)/1024);
                auto retention_days = ((double)streamKeeper.get_retention_hours(status.camera.id).count()) / 24.0;
                item.retention = _format_retention_days(status.camera, status.bytes_per_second, retention_days);
                item.health = status.receiving_video ? revere::stream_health::healthy : revere::stream_health::not_receiving;
                item.motion_tier = status.motion_tier.tier;
                item.motion_tier_automatic = status.motion_tier.automatic;
                item.motion_tier_reason = status.motion_tier.reason;
                item.motion_tier_checked = status.motion_tier.checked;
                item.motion_tier_matched = status.motion_tier.matched;
            }
        }
        else
        {
            item.health = revere::stream_health::unknown;
            item.starting = true;
        }

        ui_state.recording_items.push_back(item);
    }

    // Use cached version to avoid blocking the UI thread
    auto all_cameras = devices.get_all_cameras_cached();

    ui_state.discovered_items.clear();
    for(int i = 0; i < (int)all_cameras.size(); ++i)
    {
        auto c = all_cameras[i];

        if(assigned.find(c.id) != assigned.end())
            continue;

        revere::sidebar_list_ui_item item;
        item.label = c.camera_name.value();
        item.sub_label = c.ipv4.value();
        item.camera_id = c.id;
        ui_state.discovered_items.push_back(item);
    }

    // Invalidate cached text size calculations since lists changed
    ui_state.recording_largest_label = -1.0f;
    ui_state.discovered_largest_label = -1.0f;
}

void _create_motion_files(const string& motion_path)
{
    if(r_fs::file_exists(motion_path))
        return;

    // One motion flag (RING_MOTION_FLAG_SIZE, a byte) per second, 11 x 30 days of them: about 330 days, 28.5 MB.
    // The 11 dates from the first version and the file has always held this many one-byte flags (the ring counts them
    // from the file's size); spelled out, not changed, so motion history stays as long as recordings can be kept.
    r_storage::r_ring::allocate(motion_path, r_vss::RING_MOTION_FLAG_SIZE, 11 * 2592000);

    // Also allocate metadata storage for analytics (person detection, etc.)
    // Use 512KB blocks, 30 blocks total
    r_storage::r_md_storage_file::allocate(motion_path, 524288, 30);
}

// Notices the user said not to show again (a toast's "Don't show again"),
// one id per line in config/dismissed_notices.txt.
static std::string _dismissed_notices_path()
{
    return revere::sub_dir("config") + PATH_SLASH + "dismissed_notices.txt";
}

static bool _notice_dismissed(const std::string& id)
{
    try
    {
        auto path = _dismissed_notices_path();
        if(!r_fs::file_exists(path))
            return false;
        auto bytes = r_fs::read_file(path);
        std::string text(bytes.begin(), bytes.end());
        for(const auto& line : r_string_utils::split(text, '\n'))
            if(r_string_utils::strip(line) == id)
                return true;
    }
    catch(const std::exception& e)
    {
        R_LOG_ERROR("Could not read dismissed notices: %s", e.what());
    }
    return false;
}

static void _dismiss_notice(const std::string& id)
{
    if(_notice_dismissed(id))
        return;
    try
    {
        auto path = _dismissed_notices_path();
        std::string text;
        if(r_fs::file_exists(path))
        {
            auto bytes = r_fs::read_file(path);
            text.assign(bytes.begin(), bytes.end());
        }
        text += id + "\n";
        r_fs::write_file((const uint8_t*)text.data(), text.size(), path);
    }
    catch(const std::exception& e)
    {
        R_LOG_ERROR("Could not save dismissed notice %s: %s", id.c_str(), e.what());
    }
}

// Helper to get storage file path - handles both legacy (filename only) and new (full path) formats
static std::string _get_storage_path(const std::string& record_file_path)
{
    // Check if it's already a full path (contains path separators)
    if(record_file_path.find('/') != std::string::npos || record_file_path.find('\\') != std::string::npos)
        return record_file_path;
    // Legacy format: just filename, prepend default video directory
    return revere::join_path(revere::sub_dir("video"), record_file_path);
}

void _delete_camera_files(const r_disco::r_camera& camera)
{
    source_info_reads_stopped no_reads(camera.id);

    // Delete the main storage file (.nts)
    if(!camera.record_file_path.is_null())
    {
        auto storage_path = _get_storage_path(camera.record_file_path.value());
        if(r_fs::file_exists(storage_path))
        {
            try
            {
                r_fs::remove_file(storage_path);
                R_LOG_INFO("Deleted camera storage file: %s", storage_path.c_str());
            }
            catch(const std::exception& e)
            {
                R_LOG_ERROR("Failed to delete storage file %s: %s", storage_path.c_str(), e.what());
            }
        }

        // The substream's ring beside it (r_substream_recorder.h).
        auto ring_path = r_vss::substream_ring_path(storage_path);
        if(r_fs::file_exists(ring_path))
        {
            try
            {
                r_fs::remove_file(ring_path);
                R_LOG_INFO("Deleted camera substream file: %s", ring_path.c_str());
            }
            catch(const std::exception& e)
            {
                R_LOG_ERROR("Failed to delete substream file %s: %s", ring_path.c_str(), e.what());
            }
        }

        // Its thumbnail strip and its event pictures, with their catalogs and journals (r_storage/r_thumb_storage_file.h).
        for(const auto& thumb_file : r_storage::camera_picture_files(storage_path))
        {
            if(!r_fs::file_exists(thumb_file))
                continue;
            try
            {
                r_fs::remove_file(thumb_file);
                R_LOG_INFO("Deleted camera thumbnail file: %s", thumb_file.c_str());
            }
            catch(const std::exception& e)
            {
                R_LOG_ERROR("Failed to delete thumbnail file %s: %s", thumb_file.c_str(), e.what());
            }
        }
    }

    // Delete motion detection files (.mdb and .mdnts)
    if(!camera.motion_detection_file_path.is_null())
    {
        auto motion_base_path = _get_storage_path(camera.motion_detection_file_path.value());

        // Delete .mdb file (ring buffer)
        if(r_fs::file_exists(motion_base_path))
        {
            try
            {
                r_fs::remove_file(motion_base_path);
                R_LOG_INFO("Deleted camera motion file: %s", motion_base_path.c_str());
            }
            catch(const std::exception& e)
            {
                R_LOG_ERROR("Failed to delete motion file %s: %s", motion_base_path.c_str(), e.what());
            }
        }

        // Delete .db file (SQLite database for ring buffer)
        auto mdb_db_path = motion_base_path;
        if(mdb_db_path.size() >= 4 && mdb_db_path.substr(mdb_db_path.size() - 4) == ".mdb")
        {
            mdb_db_path = mdb_db_path.substr(0, mdb_db_path.size() - 4) + ".db";
            if(r_fs::file_exists(mdb_db_path))
            {
                try
                {
                    r_fs::remove_file(mdb_db_path);
                    R_LOG_INFO("Deleted camera motion database file: %s", mdb_db_path.c_str());
                }
                catch(const std::exception& e)
                {
                    R_LOG_ERROR("Failed to delete motion database file %s: %s", mdb_db_path.c_str(), e.what());
                }
            }
        }

        // Delete .mdnts file (metadata storage)
        auto mdnts_path = motion_base_path;
        if(mdnts_path.size() >= 4 && mdnts_path.substr(mdnts_path.size() - 4) == ".mdb")
        {
            mdnts_path = mdnts_path.substr(0, mdnts_path.size() - 4) + ".mdnts";
            if(r_fs::file_exists(mdnts_path))
            {
                try
                {
                    r_fs::remove_file(mdnts_path);
                    R_LOG_INFO("Deleted camera metadata file: %s", mdnts_path.c_str());
                }
                catch(const std::exception& e)
                {
                    R_LOG_ERROR("Failed to delete metadata file %s: %s", mdnts_path.c_str(), e.what());
                }
            }

            // Delete .mdnts.db file (SQLite database for metadata storage)
            auto mdnts_db_path = mdnts_path + ".db";
            if(r_fs::file_exists(mdnts_db_path))
            {
                try
                {
                    r_fs::remove_file(mdnts_db_path);
                    R_LOG_INFO("Deleted camera metadata database file: %s", mdnts_db_path.c_str());
                }
                catch(const std::exception& e)
                {
                    R_LOG_ERROR("Failed to delete metadata database file %s: %s", mdnts_db_path.c_str(), e.what());
                }
            }

            // Delete SQLite WAL-mode journal files (-shm and -wal)
            auto mdnts_db_shm_path = mdnts_db_path + "-shm";
            if(r_fs::file_exists(mdnts_db_shm_path))
            {
                try
                {
                    r_fs::remove_file(mdnts_db_shm_path);
                    R_LOG_INFO("Deleted SQLite shared memory file: %s", mdnts_db_shm_path.c_str());
                }
                catch(const std::exception& e)
                {
                    R_LOG_ERROR("Failed to delete SQLite shm file %s: %s", mdnts_db_shm_path.c_str(), e.what());
                }
            }

            auto mdnts_db_wal_path = mdnts_db_path + "-wal";
            if(r_fs::file_exists(mdnts_db_wal_path))
            {
                try
                {
                    r_fs::remove_file(mdnts_db_wal_path);
                    R_LOG_INFO("Deleted SQLite WAL file: %s", mdnts_db_wal_path.c_str());
                }
                catch(const std::exception& e)
                {
                    R_LOG_ERROR("Failed to delete SQLite wal file %s: %s", mdnts_db_wal_path.c_str(), e.what());
                }
            }
        }
    }
}

// The dialogs' side of a storage operation; progress, status and the
// running/done/error/cancel flags come from r_vss::r_storage_op, which the
// operations themselves (r_vss/r_storage_ops.h) report through.
struct storage_op_state : r_vss::r_storage_op
{
    std::string camera_id;
    std::string camera_name;
    std::string new_dir;
    bool start_fresh{false};
    bool delete_confirmed{false};

    // Change-retention op: target ring geometry derived from byte_rate + days.
    bool motion_detection{false};
    double retention_days{0.0};
    int64_t byte_rate{0};
    int64_t new_num_blocks{0};
    int64_t new_block_size{0};

    // Repair op (missing recording file): 0 = re-create fresh files,
    // 1 = adopt an existing .nts at locate_path.
    int repair_mode{0};
    std::string locate_path;
    std::string missing_path;
};

static storage_op_state s_storage_op;

// "Sync Camera Time" (camera properties): a worker sets the clock, then shows
// the result. generation goes up when one starts or is cancelled, so a worker
// whose wait was cancelled drops its result.
struct sync_time_state
{
    std::atomic<int> generation {0};
    std::mutex mtx;
    std::string title;
    std::string message;
};
static sync_time_state s_sync_time;

// A clock offset in words: "4 seconds", "3 minutes 12 seconds", "2 hours 5 minutes", "3 days".
static string _describe_offset(int64_t seconds)
{
    seconds = (seconds < 0) ? -seconds : seconds;
    auto unit = [](int64_t n, const char* name) {
        return r_string_utils::int_to_s((int)n) + " " + name + (n == 1 ? "" : "s");
    };
    if(seconds < 60)
        return unit(seconds, "second");
    if(seconds < 3600)
        return unit(seconds / 60, "minute") + ((seconds % 60) ? " " + unit(seconds % 60, "second") : string());
    if(seconds < 86400)
        return unit(seconds / 3600, "hour") + (((seconds % 3600) / 60) ? " " + unit((seconds % 3600) / 60, "minute") : string());
    return unit(seconds / 86400, "day");
}

static string _describe_time_sync(const r_onvif::onvif_time_sync& r)
{
    if(!r.changed)
        return "The camera's clock already matches this computer's, so Revere left it as it is.";
    string msg = "The camera's clock was " + _describe_offset(r.offset_before) + (r.offset_before > 0 ? " ahead" : " behind") +
                 ". It now matches this computer's.";
    if(r.was_ntp)
        msg += "\n\nThe camera was set to get its time from an NTP server, which wasn't keeping it right. "
               "It now keeps its own time, so check its NTP settings if you want it to sync on its own again.";
    return msg;
}

// What the logger writes, for the main window's log pane (View > Show log).
static revere::log_tail s_log_tail;

// The storage operations live in r_vss (r_storage_ops.h), shared with the web
// UI's endpoints; these run them against this process's data dir.
static string _storage_top_dir()
{
    return r_fs::platform_path(revere::top_dir());
}

static void _do_move_storage(r_vss::r_stream_keeper& stream_keeper, r_disco::r_devices& devices, r_disco::r_camera camera, const string& new_dir, storage_op_state& op)
{
    r_vss::storage_move(_storage_top_dir(), stream_keeper, devices, camera, new_dir, op);
}

static void _do_reset_storage(r_vss::r_stream_keeper& stream_keeper, r_disco::r_devices& devices, r_disco::r_camera camera, const string& new_dir, storage_op_state& op)
{
    r_vss::storage_reset(_storage_top_dir(), stream_keeper, devices, camera, new_dir, op);
}

static void _do_locate_storage(r_vss::r_stream_keeper& stream_keeper, r_disco::r_devices& devices, r_disco::r_camera camera, const string& nts_path, storage_op_state& op)
{
    r_vss::storage_locate(_storage_top_dir(), stream_keeper, devices, camera, nts_path, op);
}

static void _do_change_retention(r_vss::r_stream_keeper& stream_keeper, r_disco::r_devices& devices, r_disco::r_camera camera, int64_t new_num_blocks, int64_t new_block_size, double retention_days, storage_op_state& op)
{
    r_vss::storage_change_retention(_storage_top_dir(), stream_keeper, devices, camera, new_num_blocks, new_block_size, retention_days, op);
}

void _on_new_file(revere::assignment_state& as, r_ui_utils::wizard& camera_setup_wizard, r_disco::r_devices& devices, revere_ui_state& ui_state, r_vss::r_stream_keeper& streamKeeper)
{
    // Use selected storage directory (defaults to standard video path)
    auto video_path = as.storage_dir.empty() ? revere::sub_dir("video") : as.storage_dir;

    auto c = as.camera.value();

    auto storage_path = revere::join_path(video_path, as.file_name);

    if(r_fs::file_exists(storage_path))
    {
        as.error_message = "Storage file already exists";
        camera_setup_wizard.next("error_modal");
        return;
    }

    // A file another camera records to, even one gone from the disk, is not for this camera too.
    if(r_disco::record_file_owner(devices.get_assigned_cameras(), storage_path, c.id))
    {
        as.error_message = "Another camera already uses this storage file";
        camera_setup_wizard.next("error_modal");
        return;
    }

    uint64_t fs_size = 0;
    uint64_t fs_free = 0;
    r_fs::get_fs_usage(video_path, fs_size, fs_free);

    // The recording file and the camera's picture files, made together below: what the dialog said it needs.
    const uint64_t strip_bytes = r_storage::camera_pictures_bytes_for_days(as.continuous_retention_days, as.do_motion_detection);
    if(fs_free < (uint64_t)(as.storage_file_block_size.value() * as.num_storage_file_blocks.value()) + strip_bytes)
    {
        as.error_message = "Not enough free space on storage device.";
        camera_setup_wizard.next("error_modal");
        return;
    }

    if(as.do_motion_detection)
    {
        auto dot_pos = as.file_name.find_last_of('.');
        auto motion_file_name = (dot_pos == string::npos)?as.file_name+".mdb":as.file_name.substr(0, dot_pos)+".mdb";

        auto motion_path = revere::join_path(video_path, motion_file_name);

        _create_motion_files(motion_path);

        // Store motion file as full path
        as.motion_detection_file_path = motion_path;
    }
    
    camera_setup_wizard.cancel();

    r_storage::r_storage_file::allocate(storage_path, as.storage_file_block_size.value(), as.num_storage_file_blocks.value());
    r_vss::allocate_camera_pictures(storage_path, as.continuous_retention_days, as.do_motion_detection);

    // Store full path in file_name so it gets saved to database
    as.file_name = storage_path;

    try
    {
        _assign_camera(as, devices);
    }
    catch(const std::exception& e)
    {
        R_LOG_ERROR("Could not assign camera %s: %s", c.id.c_str(), e.what());
    }

    _update_list_ui(ui_state, devices, streamKeeper);
}

static AVCodecID _r_encoding_to_avcodec_id(r_pipeline::r_encoding e)
{
    switch(e)
    {
    case r_pipeline::r_encoding::H264_ENCODING:
        return AV_CODEC_ID_H264;
    case r_pipeline::r_encoding::H265_ENCODING:
        return AV_CODEC_ID_HEVC;
    case r_pipeline::r_encoding::AAC_LATM_ENCODING:
        return AV_CODEC_ID_AAC_LATM;
    case r_pipeline::r_encoding::AAC_GENERIC_ENCODING:
        return AV_CODEC_ID_AAC;
    case r_pipeline::r_encoding::PCMU_ENCODING:
        return AV_CODEC_ID_PCM_MULAW;
    case r_pipeline::r_encoding::PCMA_ENCODING:
        return AV_CODEC_ID_PCM_ALAW;
    default:
        R_THROW(("Unknown encoding!"));
    }
}

static void _append_extradata(std::vector<uint8_t>& ed, const std::vector<uint8_t>& start_code, const std::string& base64_data)
{
    auto sprop_buffer = r_string_utils::from_base64(base64_data);
    auto current_size = ed.size();
    ed.resize(current_size + sprop_buffer.size() + start_code.size());
    memcpy(&ed[current_size], &start_code[0], start_code.size());
    memcpy(&ed[current_size + start_code.size()], sprop_buffer.data(), sprop_buffer.size());
}

static r_nullable<shared_ptr<vector<uint8_t>>> _decode_frame(const r_pipeline::sample_context& sample_ctx, const vector<uint8_t>& key_frame, uint16_t output_width, uint16_t output_height, AVPixelFormat fmt)
{
    auto video_enc = sample_ctx.video_encoding();
    if(video_enc.is_null())
        return r_nullable<shared_ptr<vector<uint8_t>>>();

    // Enable parsing to properly handle Annex B streams with multiple NAL units
    auto codec_id = _r_encoding_to_avcodec_id(video_enc.value());
    r_av::r_video_decoder decoder(codec_id, r_av::r_find_best_hw_accel(codec_id), true);

    std::vector<uint8_t> ed;
    std::vector<uint8_t> start_code = {0x00, 0x00, 0x00, 0x01};

    auto vps = sample_ctx.sprop_vps();
    auto sps = sample_ctx.sprop_sps();
    auto pps = sample_ctx.sprop_pps();

    if(!vps.is_null() && !vps.value().empty())
        _append_extradata(ed, start_code, vps.value());
    if(!sps.is_null() && !sps.value().empty())
        _append_extradata(ed, start_code, sps.value());
    if(!pps.is_null() && !pps.value().empty())
        _append_extradata(ed, start_code, pps.value());

    // Check if keyframe has inline SPS (NAL type 7)
    bool has_inline_sps = false;
    for(size_t i = 0; i + 4 < key_frame.size() && i < 500; ++i)
    {
        if(key_frame[i] == 0x00 && key_frame[i+1] == 0x00 &&
           key_frame[i+2] == 0x00 && key_frame[i+3] == 0x01)
        {
            uint8_t nal_type = key_frame[i+4] & 0x1F;
            if(nal_type == 7) // SPS
            {
                has_inline_sps = true;
                break;
            }
        }
    }

    // Only set extradata if stream doesn't have inline SPS/PPS
    // When parsing is enabled and stream has inline params, let the parser handle them
    if(ed.size() > 0 && !has_inline_sps)
        decoder.set_extradata(ed);

    decoder.attach_buffer(&key_frame[0], key_frame.size());

    int attempt = 0;
    r_av::r_codec_state state = r_av::R_CODEC_STATE_INITIALIZED;
    while(attempt < 10 && state != r_av::R_CODEC_STATE_HAS_OUTPUT && state != r_av::R_CODEC_STATE_AGAIN_HAS_OUTPUT)
    {
        state = decoder.decode();
        ++attempt;
    }

    // If decoder accepted data but hasn't produced output yet, flush to force output
    if(state == r_av::R_CODEC_STATE_HUNGRY)
    {
        while(attempt < 20 && state != r_av::R_CODEC_STATE_HAS_OUTPUT && state != r_av::R_CODEC_STATE_AGAIN_HAS_OUTPUT)
        {
            state = decoder.flush();
            ++attempt;
        }
    }

    r_nullable<shared_ptr<vector<uint8_t>>> output;
    if(state == r_av::R_CODEC_STATE_HAS_OUTPUT || state == r_av::R_CODEC_STATE_AGAIN_HAS_OUTPUT)
        output.set_value(decoder.get(fmt, output_width, output_height, 1));

    return output;
}

// After a stop or a start from this window that worked: the list now, and the camera's card as it now is. The
// devices cache catches up just after set_camera_stopped answers, so the card is set here too: it never offers Stop
// again for a camera already stopped (a second Stop would write a new stop time).
static void _show_stop_now(revere_ui_state& ui_state, r_disco::r_devices& devices, r_vss::r_stream_keeper& stream_keeper,
                           const std::string& camera_id, bool stopped)
{
    _update_list_ui(ui_state, devices, stream_keeper);
    for(auto& item : ui_state.recording_items)
    {
        if(item.camera_id != camera_id || item.stopped == stopped)
            continue;
        item.stopped = stopped;
        if(stopped)
        {
            const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
            item.health = revere::stream_health::stopped;
            item.stopped_notice = revere::stopped_notice("desktop", now_ms, _local_time_text);
        }
        else
        {
            item.health = revere::stream_health::unknown;
            item.starting = true;
            item.stopped_notice.clear();
        }
    }
}

void configure_camera_setup_wizard(
    revere::assignment_state& as,
    revere::rtsp_source_camera_config& rscc,
    r_ui_utils::wizard& camera_setup_wizard,
    r_ui_utils::texture_loader& tl,
    r_disco::r_agent& agent,
    r_disco::r_devices& devices,
    r_vss::r_stream_keeper& stream_keeper,
    revere_ui_state& ui_state
)
{
    camera_setup_wizard.add_step(
        "error_modal",
        [&as, &camera_setup_wizard](){
            ImGui::OpenPopup("Error");
            revere::error_modal(
                GImGui,
                "Error",
                as.error_message.value(),
                [&](){camera_setup_wizard.cancel();}
            );
        }
    );
    // Sets or clears the local web password directly (r_stream_keeper), not
    // through /set_password, so the appliance rule (only the local token may set
    // an appliance's password, r_vss/r_appliance.h) doesn't apply here. This
    // window never opens on a headless appliance, so it can't be reached there.
    camera_setup_wizard.add_step(
        "set_system_password",
        [&as, &camera_setup_wizard, &stream_keeper](){
            ImGui::OpenPopup(revere::web_password_text::name);
            revere::web_password_modal(
                revere::web_password_text::name,
                stream_keeper.system_password_set(),
                [&](const std::string& pw){
                    try
                    {
                        stream_keeper.set_system_password(pw);
                        camera_setup_wizard.cancel();
                    }
                    catch(const std::exception& e)
                    {
                        as.error_message = e.what();
                        camera_setup_wizard.next("error_modal");
                    }
                },
                [&](){ camera_setup_wizard.cancel(); },
                [&](){
                    try
                    {
                        stream_keeper.clear_system_password();
                        camera_setup_wizard.cancel();
                    }
                    catch(const std::exception& e)
                    {
                        as.error_message = e.what();
                        camera_setup_wizard.next("error_modal");
                    }
                }
            );
        }
    );
    camera_setup_wizard.add_step(
        "remote_access",
        [&as, &camera_setup_wizard, &stream_keeper](){
            ImGui::OpenPopup(revere::remote_access_text::name);
            revere::remote_access_modal(
                revere::remote_access_text::name,
                stream_keeper.remote_access_configured(),
                stream_keeper.remote_access_active(),
                stream_keeper.tls_fingerprint(),
                stream_keeper.system_password_set(),
                [&](bool enabled){
                    try
                    {
                        stream_keeper.set_remote_access(enabled);
                        camera_setup_wizard.cancel();
                    }
                    catch(const std::exception& e)
                    {
                        as.error_message = e.what();
                        camera_setup_wizard.next("error_modal");
                    }
                },
                [&](){ camera_setup_wizard.cancel(); }
            );
        }
    );
    camera_setup_wizard.add_step(
        "camera_credentials",
        [&](){
            as.wizard_step = 1;
            auto title = as.step_title("Camera credentials");
            ImGui::OpenPopup(title.c_str());
            revere::rtsp_credentials_modal(
                GImGui,
                title,
                as.rtsp_username,
                as.rtsp_password,
                [&]() {
                    // First, unselect the discovered camera so that when we move it to recording
                    // we're not left with an index pointing at a UI list element that no longer exists.
                    ui_state.discovered_selected_item = -1;

                    auto camera = as.camera.value();
                    as.selected_profile_token = "";
                    as.selected_profile_idx = 0;
                    as.profiles_were_filtered = false;

                    // Switch to please_wait BEFORE starting the worker: if it finishes
                    // (or fails) instantly, its next() must not be overwritten by ours.
                    as.interrogation_phase.store(1);  // ONVIF profiles
                    as.interrogation_start = std::chrono::steady_clock::now();
                    camera_setup_wizard.next("please_wait");

                    std::thread th([&, camera](){
                        try
                        {
                            auto all_profiles = agent.get_camera_profiles(
                                camera.ipv4.value(),
                                camera.xaddrs.value(),
                                as.rtsp_username,
                                as.rtsp_password,
                                camera.onvif_port,
                                camera.onvif_protocol
                            );

                            as.available_profiles.clear();
                            for(auto& p : all_profiles)
                            {
                                if(p.encoding == "H264" || p.encoding == "H265")
                                    as.available_profiles.push_back(p);
                            }
                            as.profiles_were_filtered = as.available_profiles.size() < all_profiles.size();
                            // Largest first, so the list reads the way Auto picks.
                            std::stable_sort(as.available_profiles.begin(), as.available_profiles.end(),
                                [](const r_onvif::onvif_profile_info& a, const r_onvif::onvif_profile_info& b){
                                    return (uint32_t)a.width * a.height > (uint32_t)b.width * b.height;
                                });

                            if(as.available_profiles.empty())
                            {
                                std::string found;
                                for(auto& p : all_profiles)
                                    found += (found.empty() ? "" : ", ") + p.encoding;
                                R_THROW(("Camera has no supported stream profiles (found: " + found + ")."));
                            }

                            if(as.available_profiles.size() == 1)
                            {
                                as.selected_profile_token = as.available_profiles[0].token;
                                camera_setup_wizard.next("complete_interrogation");
                            }
                            else
                            {
                                if(camera_setup_wizard.active())
                                    camera_setup_wizard.next("profile_selection");
                            }
                        }
                        catch(const r_utils::r_unauthorized_exception&)
                        {
                            as.error_message = "Invalid credentials";
                            camera_setup_wizard.next("error_modal");
                        }
                        catch(const std::exception& e)
                        {
                            as.error_message = _user_friendly_error(e);
                            camera_setup_wizard.next("error_modal");
                        }
                    });
                    th.detach();
                },
                [&](){camera_setup_wizard.cancel();}
            );
        }
    );
    camera_setup_wizard.add_step(
        "profile_selection",
        [&as, &camera_setup_wizard, &agent, &devices](){
            as.wizard_step = 3;
            auto title = as.step_title("Select stream profile");
            ImGui::OpenPopup(title.c_str());
            revere::profile_selection_modal(
                title,
                as,
                [&](){ camera_setup_wizard.next("complete_interrogation"); },
                [&](){ camera_setup_wizard.cancel(); }
            );
        }
    );
    camera_setup_wizard.add_step(
        "complete_interrogation",
        [&as, &camera_setup_wizard, &agent, &devices](){
            auto camera = as.camera.value();
            as.interrogation_phase.store(0);
            as.interrogation_start = std::chrono::steady_clock::now();
            camera_setup_wizard.next("please_wait");
            std::thread th([&, camera](){
                try
                {
                    as.interrogation_phase.store(1);  // ONVIF interrogation
                    agent.interrogate_camera(
                        camera.camera_name.value(),
                        camera.ipv4.value(),
                        camera.xaddrs.value(),
                        camera.address.value(),
                        as.rtsp_username,
                        as.rtsp_password,
                        as.selected_profile_token,
                        camera.onvif_port,
                        camera.onvif_protocol
                    );
                    as.camera = devices.get_camera_by_id(as.camera_id);

                    // The transport chosen with the stream profile
                    {
                        auto c = as.camera.value();
                        c.rtsp_transport.set_value(as.rtsp_transport);
                        devices.save_camera(c);
                        as.camera = c;
                    }

                    as.interrogation_phase.store(2);  // RTSP probe
                    auto cp = r_pipeline::fetch_camera_params(as.camera.value().rtsp_url.value(), as.rtsp_username, as.rtsp_password, as.rtsp_transport);

                    if(cp.sdp_medias.empty() || cp.bytes_per_second == 0)
                        R_THROW(("Unable to communicate with camera."));

                    as.byte_rate = cp.bytes_per_second;
                    as.sdp_medias = cp.sdp_medias;

                    as.interrogation_phase.store(3);  // Decoding key frame
                    as.maybe_key_frame = _decode_frame(cp.sample_ctx, cp.video_key_frame, 320, 240, AV_PIX_FMT_BGRA);

                    as.key_frame_texture.reset();
                    if(!as.maybe_key_frame.is_null())
                    {
                        as.key_frame_texture = r_ui_utils::texture::create_from_rgb(
                            g_renderer,
                            as.maybe_key_frame.raw()->data(),
                            320,
                            240
                        );
                    }

                    // The camera's smaller stream, for live view and analysis. Whatever happens here, the camera is
                    // set up: it just doesn't get one (and says why).
                    as.interrogation_phase.store(4);
                    as.sub_can_ask = true;
                    try
                    {
                        auto cam = as.camera.value();
                        if(!as.selected_profile_token.empty())
                            cam.onvif_profile_token = as.selected_profile_token;
                        std::string vcodec, vparams; int vtb = 0;
                        std::tie(vcodec, vparams, vtb) = r_pipeline::sdp_media_map_to_s(r_pipeline::VIDEO_MEDIA, cp.sdp_medias);
                        auto main_size = r_disco::main_picture_size(vcodec, vparams);
                        auto choice = agent.find_camera_substream(cam, as.rtsp_username, as.rtsp_password, main_size.first, main_size.second);
                        as.sub_found = cam;
                        as.sub_line = choice.found ?
                            "Found: " + _stream_summary(cam) + "." :
                            "No smaller stream to use (" + choice.reason + "). Live view uses the main stream.";
                    }
                    catch(const std::exception& e)
                    {
                        R_LOG_INFO("substream: not looked for: %s", e.what());
                        r_disco::substream_clear(as.sub_found, "couldn't ask the camera");
                        as.sub_line = "No smaller stream to use. Live view uses the main stream.";
                    }

                    as.interrogation_phase.store(5);  // Done
                    if(camera_setup_wizard.active())
                        camera_setup_wizard.next("friendly_name");
                }
                catch(const r_utils::r_unauthorized_exception&)
                {
                    as.error_message = "Invalid credentials";
                    camera_setup_wizard.next("error_modal");
                }
                catch(const std::exception& e)
                {
                    as.error_message = _user_friendly_error(e);
                    camera_setup_wizard.next("error_modal");
                }
            });
            th.detach();
        }
    );
    camera_setup_wizard.add_step(
        "interrogate_rtsp_source",
        [&as, &camera_setup_wizard, &devices](){
            auto camera = as.camera.value();
            as.interrogation_phase.store(0);
            as.interrogation_start = std::chrono::steady_clock::now();
            camera_setup_wizard.next("please_wait");
            std::thread th([&, camera]() mutable {
                try
                {
                    // Manually-added RTSP camera: no ONVIF. Probe the RTSP URL
                    // directly for bitrate + a key frame, and derive the codec
                    // params from the SDP (the RTSP equivalent of interrogation).
                    as.interrogation_phase.store(2);  // RTSP probe
                    auto cp = r_pipeline::fetch_camera_params(camera.rtsp_url.value(), as.rtsp_username, as.rtsp_password,
                        camera.rtsp_transport.is_null() ? string(r_pipeline::RTSP_DEFAULT_PROTOCOLS) : camera.rtsp_transport.value());

                    if(cp.sdp_medias.empty() || cp.bytes_per_second == 0)
                        R_THROW(("Unable to communicate with camera."));
                    if(cp.sdp_medias.find("video") == cp.sdp_medias.end())
                        R_THROW(("Camera stream has no video media."));

                    std::string vcodec, vparams; int vtb = 0;
                    std::tie(vcodec, vparams, vtb) = r_pipeline::sdp_media_map_to_s(r_pipeline::VIDEO_MEDIA, cp.sdp_medias);
                    camera.video_codec.set_value(vcodec);
                    camera.video_codec_parameters.set_value(vparams);
                    camera.video_timebase.set_value(vtb);
                    if(cp.sdp_medias.find("audio") != cp.sdp_medias.end())
                    {
                        std::string acodec, aparams; int atb = 0;
                        std::tie(acodec, aparams, atb) = r_pipeline::sdp_media_map_to_s(r_pipeline::AUDIO_MEDIA, cp.sdp_medias);
                        camera.audio_codec.set_value(acodec);
                        camera.audio_codec_parameters.set_value(aparams);
                        camera.audio_timebase.set_value(atb);
                    }
                    devices.save_camera(camera);
                    as.camera = camera;

                    as.byte_rate = cp.bytes_per_second;
                    as.sdp_medias = cp.sdp_medias;

                    as.interrogation_phase.store(3);  // Decoding key frame
                    as.maybe_key_frame = _decode_frame(cp.sample_ctx, cp.video_key_frame, 320, 240, AV_PIX_FMT_BGRA);

                    as.key_frame_texture.reset();
                    if(!as.maybe_key_frame.is_null())
                    {
                        as.key_frame_texture = r_ui_utils::texture::create_from_rgb(
                            g_renderer,
                            as.maybe_key_frame.raw()->data(),
                            320,
                            240
                        );
                    }

                    as.interrogation_phase.store(5);  // Done
                    if(camera_setup_wizard.active())
                        camera_setup_wizard.next("friendly_name");
                }
                catch(const r_utils::r_unauthorized_exception&)
                {
                    as.error_message = "Invalid credentials";
                    camera_setup_wizard.next("error_modal");
                }
                catch(const std::exception& e)
                {
                    as.error_message = _user_friendly_error(e);
                    camera_setup_wizard.next("error_modal");
                }
            });
            th.detach();
        }
    );
    camera_setup_wizard.add_step(
        "friendly_name",
        [&as, &camera_setup_wizard](){
            as.wizard_step = 4;
            auto title = as.step_title("Camera name");
            ImGui::OpenPopup(title.c_str());
            revere::friendly_name_modal(
                GImGui,
                title,
                as,
                as.camera_friendly_name,
                [&]() {
                    camera_setup_wizard.next("motion_detection");
                },
                [&](){camera_setup_wizard.cancel();}
            );
        }
    );
    camera_setup_wizard.add_step(
        "please_wait",
        [&as, &camera_setup_wizard](){
            as.wizard_step = 2;
            auto title = as.step_title("Connecting");
            ImGui::OpenPopup(title.c_str());

            // Build a per-phase status line so the user can see what the
            // interrogation thread is actually doing (and how long it's taken).
            const char* phase_text = "Starting...";
            switch(as.interrogation_phase.load())
            {
                case 0: phase_text = "Starting..."; break;
                case 1: phase_text = "Querying camera (ONVIF)..."; break;
                case 2: phase_text = "Probing video stream (RTSP)..."; break;
                case 3: phase_text = "Decoding key frame..."; break;
                case 4: phase_text = "Looking for the camera's smaller stream..."; break;
                case 5: phase_text = "Done."; break;
            }
            auto elapsed = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::steady_clock::now() - as.interrogation_start).count();
            auto status_line = r_string_utils::format("%s  (%llds)", phase_text, (long long)elapsed);

            revere::please_wait_modal(
                GImGui,
                title,
                status_line,
                [&](){camera_setup_wizard.cancel();}
            );
        }
    );
    camera_setup_wizard.add_step(
        "motion_detection",
        [&as, &camera_setup_wizard](){
            as.wizard_step = 5;
            auto title = as.step_title("Motion detection");
            ImGui::OpenPopup(title.c_str());
            revere::motion_detection_modal(
                GImGui,
                title,
                as.do_motion_detection,
                [&](){camera_setup_wizard.next("new_or_existing");},
                [&](){camera_setup_wizard.cancel();}
            );
        }
    );
    camera_setup_wizard.add_step(
        "new_or_existing",
        [&as, &camera_setup_wizard, &devices, &ui_state](){
            as.wizard_step = 6;
            auto title = as.step_title("Storage");
            ImGui::OpenPopup(title.c_str());
            revere::new_or_existing_modal(
                GImGui,
                title,
                [&](){
                    // In flatpak/snap, skip storage location dialog - we can only write to the default location
                    const char* flatpak_id = getenv("FLATPAK_ID");
                    const char* snap_id = getenv("SNAP");
                    if(flatpak_id != nullptr || snap_id != nullptr)
                    {
                        as.storage_dir = revere::sub_dir("video");
                        as.wizard_total_steps = 8;
                        camera_setup_wizard.next("retention");
                    }
                    else
                    {
                        camera_setup_wizard.next("choose_storage_location");
                    }
                },
                [&](){
                    as.wizard_total_steps = 5;
                    camera_setup_wizard.next("choose_file");
                },
                [&](){camera_setup_wizard.cancel();}
            );
        }
    );
    camera_setup_wizard.add_step(
        "choose_storage_location",
        [&as, &camera_setup_wizard](){
            as.wizard_step = 7;
            auto default_path = revere::sub_dir("video");
            auto title = as.step_title("Storage location");
            ImGui::OpenPopup(title.c_str());
            revere::storage_location_modal(
                GImGui,
                title,
                default_path,
                [&, default_path](){
                    // Use default location
                    as.storage_dir = default_path;
                    camera_setup_wizard.next("retention");
                },
                [&](){
                    // Choose custom location
                    camera_setup_wizard.next("choose_storage_dir");
                },
                [&](){camera_setup_wizard.cancel();}
            );
        }
    );
    camera_setup_wizard.add_step(
        "choose_storage_dir",
        [&as, &camera_setup_wizard](){
            // Default to standard video directory for the picker starting point
            if(as.storage_dir.empty())
                as.storage_dir = revere::sub_dir("video");

            // Only open if not already open to avoid resetting state while user edits path
            if(!ImGuiFileDialog::Instance()->IsOpened("ChooseDirDlgKey"))
                ImGuiFileDialog::Instance()->OpenDialog("ChooseDirDlgKey", "Choose storage location", nullptr, as.storage_dir, "", 1, nullptr, 0);
            if(ImGuiFileDialog::Instance()->Display("ChooseDirDlgKey", ImGuiWindowFlags_None, ImVec2(800, 350)))
            {
                if(ImGuiFileDialog::Instance()->IsOk())
                {
                    as.storage_dir = ImGuiFileDialog::Instance()->GetCurrentPath();
                    camera_setup_wizard.next("retention");
                }
                else
                {
                    camera_setup_wizard.cancel();
                }
                ImGuiFileDialog::Instance()->Close();
            }
        }
    );
    camera_setup_wizard.add_step(
        "choose_file",
        [&as, &camera_setup_wizard, &devices, &ui_state, &stream_keeper](){
            // Only open if not already open to avoid resetting state while user edits path
            if(!ImGuiFileDialog::Instance()->IsOpened("ChooseFileDlgKey"))
                ImGuiFileDialog::Instance()->OpenDialog("ChooseFileDlgKey", "Choose file", ".nts", revere::sub_dir("video"));
            if(ImGuiFileDialog::Instance()->Display("ChooseFileDlgKey", ImGuiWindowFlags_None, ImVec2(800, 350)))
            {
                if(ImGuiFileDialog::Instance()->IsOk())
                {
                    // Store full path instead of just filename
                    std::string filePathName = ImGuiFileDialog::Instance()->GetFilePathName();
                    as.file_name = filePathName;

                    auto dotPos = filePathName.find_last_of('.');
                    auto mdbPathName = (dotPos == std::string::npos) ? filePathName + ".mdb" : filePathName.substr(0, dotPos) + ".mdb";
                    if(r_fs::file_exists(mdbPathName))
                    {
                        as.do_motion_detection = true;
                        as.motion_detection_file_path = mdbPathName;  // Store full path
                    }

                    try
                    {
                        _assign_camera(as, devices);
                    }
                    catch(const std::exception& e)
                    {
                        // The file is another camera's (r_disco/r_record_file.h): the camera stays unassigned, and the
                        // error is shown.
                        R_LOG_ERROR("Could not assign camera: %s", e.what());
                        as.error_message = e.what();
                        ImGuiFileDialog::Instance()->Close();
                        camera_setup_wizard.next("error_modal");
                        return;
                    }

                    ui_state.reset_selection();

                    _update_list_ui(ui_state, devices, stream_keeper);

                    camera_setup_wizard.cancel();
                }
                else camera_setup_wizard.cancel();

                ImGuiFileDialog::Instance()->Close();
            }
        }
    );
    camera_setup_wizard.add_step(
        "retention",
        [&as, &camera_setup_wizard](){
            as.wizard_step = as.wizard_total_steps - 1;
            auto title = as.step_title("Configure retention");
            ImGui::OpenPopup(title.c_str());
            revere::retention_modal(
                GImGui,
                title,
                as,
                [&](){camera_setup_wizard.next("new_file_name");},
                [&](){camera_setup_wizard.cancel();}
            );
        }
    );
    camera_setup_wizard.add_step(
        "new_file_name",
        [&as, &camera_setup_wizard, &devices, &ui_state, &stream_keeper](){
            as.wizard_step = as.wizard_total_steps;
            as.file_name = _make_file_name(as.camera_friendly_name);
            auto title = as.step_title("New file name");
            ImGui::OpenPopup(title.c_str());
            revere::new_file_name_modal(
                GImGui,
                title,
                as.file_name,
                [&](){_on_new_file(as, camera_setup_wizard, devices, ui_state, stream_keeper);},
                [&](){camera_setup_wizard.cancel();}
            );
        }
    );
    camera_setup_wizard.add_step(
        "about_revere",
        [&camera_setup_wizard, &stream_keeper](){
            // Which build this is and each loaded plugin's version, for support.
            std::vector<std::string> lines = {
                "Revere " + r_vss::revere_version() + " (build " + std::to_string(r_vss::revere_build_number()) + ")",
                "Built " + r_vss::revere_build_time(),
                "Revision " + r_vss::revere_git_revision()
            };
            std::string copy_text = r_vss::revere_build_summary();
            for(const auto& name : stream_keeper.get_loaded_system_plugins())
            {
                auto v = stream_keeper.get_system_plugin_version(name);
                // The plugin's own name for itself (its status "name"), else its short name.
                revere::plugin_view pv;
                pv.name = name;
                revere::parse_plugin_status(stream_keeper.get_system_plugin_status(name), pv);
                std::string label = revere::plugin_display_name(pv);
                std::string line = label + " " + (v.empty() ? "(version unknown)" : v);
                lines.push_back(line);
                copy_text += " \xC2\xB7 " + line;
            }

            ImGui::OpenPopup("About Revere");
            revere::about_revere_modal(
                GImGui,
                "About Revere",
                lines,
                copy_text,
                [&](){camera_setup_wizard.cancel();}
            );
        }
    );

    camera_setup_wizard.add_step(
        "about_revere_cloud",
        [&camera_setup_wizard, &stream_keeper](){
            static revere::about_revere_cloud_state about_cloud;
            ImGui::OpenPopup("About Revere Cloud");
            revere::about_revere_cloud_modal(
                GImGui,
                "About Revere Cloud",
                stream_keeper.get_cloud_install_status(),
                about_cloud,
                [&](bool accept_terms){
                    std::string why;
                    if(!stream_keeper.start_cloud_install(accept_terms ? r_vss::REVERE_CLOUD_TERMS_VERSION : "", why))
                        R_LOG_ERROR("Revere Cloud install didn't start: %s", why.c_str());
                },
                [&](){
                    revere::open_url_in_browser(revere::revere_cloud_download_url(r_vss::revere_release_version(), revere::this_cloud_platform()));
                },
                [&](const std::string& url){
                    revere::open_url_in_browser(url);
                },
                [&](){camera_setup_wizard.cancel();}
            );
        }
    );

    // The Plugins window: what the release's signed list offers, with Install, Update, Remove, Undo and Restart now.
    camera_setup_wizard.add_step(
        "plugin_store",
        [&camera_setup_wizard, &stream_keeper, &ui_state](){
            // What the last action was refused with, shown in the window until the next action.
            static std::string last_error;
            ImGui::OpenPopup("Plugins");
            revere::plugin_store_modal(
                GImGui,
                "Plugins",
                stream_keeper.plugin_store().status(),
                true,    // Settings opens the plugin's settings in its pane
                stream_keeper.can_restart(),
                last_error,
                [&](const r_vss::r_store_entry& e, revere::store_action action){
                    auto& store = stream_keeper.plugin_store();
                    std::string why;
                    bool ok = true;
                    last_error.clear();
                    switch(action)
                    {
                        case revere::store_action::install:
                        case revere::store_action::update:
                            ok = store.install(e.entry.id, e.needs_terms ? e.entry.terms_version : 0, why);
                            break;
                        case revere::store_action::remove: ok = store.remove(e.entry.id, why); break;
                        case revere::store_action::undo: ok = store.undo_remove(e.entry.id, why); break;
                        case revere::store_action::restart:
                            ui_state.plugin_to_uninstall_label = "the removed plugins";
                            ui_state.restart_requested = true;
                            break;
                        case revere::store_action::open_site: revere::open_url_in_browser(e.entry.url); break;
                        case revere::store_action::view_terms: revere::open_url_in_browser(e.entry.terms_url); break;
                        case revere::store_action::settings:
                        {
                            // The loaded plugin is named by its file without the extension (r_plugin_store.cpp).
                            auto stem = std::filesystem::u8path(e.entry.file).stem().u8string();
                            ui_state.open_plugin_settings = std::string(stem.begin(), stem.end());
                            camera_setup_wizard.cancel();
                            break;
                        }
                    }
                    if(!ok)
                    {
                        R_LOG_ERROR("Plugins: %s: %s", e.entry.id.c_str(), why.c_str());
                        last_error = e.entry.name + ": " + why;
                    }
                },
                [&](){ last_error.clear(); stream_keeper.plugin_store().open(); },
                [&](){ last_error.clear(); camera_setup_wizard.cancel(); }
            );
        }
    );

    camera_setup_wizard.add_step(
        "update_revere_cloud",
        [&camera_setup_wizard, &stream_keeper](){
            ImGui::OpenPopup("Update Revere Cloud");
            revere::update_revere_cloud_modal(
                GImGui,
                "Update Revere Cloud",
                stream_keeper.get_cloud_install_status(),
                [&](bool accept_terms){
                    std::string why;
                    if(!stream_keeper.start_cloud_install(accept_terms ? r_vss::REVERE_CLOUD_TERMS_VERSION : "", why))
                        R_LOG_ERROR("Revere Cloud update didn't start: %s", why.c_str());
                },
                [&](const std::string& url){
                    revere::open_url_in_browser(url);
                },
                [&](){camera_setup_wizard.cancel();}
            );
        }
    );

    camera_setup_wizard.add_step(
        "uninstall_plugin_modal",
        [&ui_state, &camera_setup_wizard, &stream_keeper](){
            ImGui::OpenPopup("Uninstall plugin");
            revere::uninstall_plugin_modal(
                GImGui,
                "Uninstall plugin",
                ui_state.plugin_to_uninstall_label,
                [&](){
                    std::string why;
                    if(stream_keeper.mark_system_plugin_for_uninstall(ui_state.plugin_to_uninstall, why))
                        ui_state.restart_requested = true;
                    else
                    {
                        R_LOG_ERROR("Couldn't uninstall %s: %s", ui_state.plugin_to_uninstall.c_str(), why.c_str());
                        ui_state.uninstall_error = "Couldn't uninstall " + ui_state.plugin_to_uninstall_label + ": " + why;
                    }
                    camera_setup_wizard.cancel();
                },
                [&](){camera_setup_wizard.cancel();}
            );
        }
    );

    camera_setup_wizard.add_step(
        "configure_rtsp_source_camera",
        [&ui_state, &camera_setup_wizard, &rscc, &devices](){
            ImGui::OpenPopup("Add RTSP camera");
            revere::configure_rtsp_source_camera_modal(
                GImGui,
                "Add RTSP camera",
                rscc,
                [&](){
                    r_disco::r_camera c;
                    c.id = r_uuid::generate();
                    c.camera_name.set_value(rscc.camera_name);
                    c.ipv4.set_value(rscc.ipv4);
                    c.rtsp_url.set_value(rscc.rtsp_url);
                    c.rtsp_transport.set_value(rscc.rtsp_transport);
                    if(rscc.rtsp_username.size() > 0)
                    {
                        c.rtsp_username.set_value(rscc.rtsp_username);
                        c.rtsp_password.set_value(rscc.rtsp_password);
                    }

                    devices.save_camera(c);

                    camera_setup_wizard.cancel();
                },
                [&](){camera_setup_wizard.cancel();}
            );
        }
    );

    camera_setup_wizard.add_step(
        "sync_camera_time_wait",
        [&camera_setup_wizard](){
            ImGui::OpenPopup("Syncing camera time");
            revere::please_wait_modal(
                GImGui,
                "Syncing camera time",
                "",
                [&](){
                    ++s_sync_time.generation;
                    camera_setup_wizard.cancel();
                }
            );
        }
    );

    camera_setup_wizard.add_step(
        "sync_camera_time_result",
        [&camera_setup_wizard](){
            string title, message;
            {
                std::lock_guard<std::mutex> g(s_sync_time.mtx);
                title = s_sync_time.title;
                message = s_sync_time.message;
            }
            ImGui::OpenPopup(title.c_str());
            revere::error_modal(
                GImGui,
                title,
                message,
                [&](){ camera_setup_wizard.cancel(); }
            );
        }
    );

    camera_setup_wizard.add_step(
        "move_storage_modal",
        [&camera_setup_wizard, &devices, &stream_keeper](){
            ImGui::OpenPopup("Move storage");

            string status_copy;
            {
                std::lock_guard<std::mutex> g(s_storage_op.mtx);
                status_copy = s_storage_op.status;
            }

            revere::move_storage_modal(
                GImGui,
                "Move storage",
                s_storage_op.camera_name,
                s_storage_op.new_dir,
                s_storage_op.start_fresh,
                s_storage_op.delete_confirmed,
                s_storage_op.progress.load(),
                s_storage_op.running.load(),
                s_storage_op.done.load(),
                s_storage_op.error.load(),
                status_copy,
                [&](){
                    auto maybe_camera = devices.get_camera_by_id(s_storage_op.camera_id);
                    if(maybe_camera.is_null()) return;
                    s_storage_op.running = true;
                    s_storage_op.done = false;
                    s_storage_op.error = false;
                    s_storage_op.progress = 0.f;
                    s_storage_op.cancel_requested = false;
                    {
                        std::lock_guard<std::mutex> g(s_storage_op.mtx);
                        s_storage_op.status.clear();
                    }
                    auto camera = maybe_camera.value();
                    auto new_dir = s_storage_op.new_dir;
                    bool start_fresh = s_storage_op.start_fresh;
                    if(start_fresh)
                    {
                        std::thread([&stream_keeper, &devices, camera, new_dir](){
                            _do_reset_storage(stream_keeper, devices, camera, new_dir, s_storage_op);
                        }).detach();
                    }
                    else
                    {
                        std::thread([&stream_keeper, &devices, camera, new_dir](){
                            _do_move_storage(stream_keeper, devices, camera, new_dir, s_storage_op);
                        }).detach();
                    }
                },
                [&](){
                    s_storage_op.cancel_requested = false;
                    s_storage_op.new_dir.clear();
                    s_storage_op.running = false;
                    s_storage_op.done = false;
                    s_storage_op.error = false;
                    s_storage_op.progress = 0.f;
                    s_storage_op.start_fresh = false;
                    s_storage_op.delete_confirmed = false;
                    {
                        std::lock_guard<std::mutex> g(s_storage_op.mtx);
                        s_storage_op.status.clear();
                    }
                    camera_setup_wizard.cancel();
                },
                [&](){
                    // Cancel in-progress op: signal thread, then wait for done before closing
                    s_storage_op.cancel_requested = true;
                }
            );
        }
    );

    camera_setup_wizard.add_step(
        "repair_storage_modal",
        [&camera_setup_wizard, &devices, &stream_keeper](){
            ImGui::OpenPopup("Repair recording storage");

            string status_copy;
            {
                std::lock_guard<std::mutex> g(s_storage_op.mtx);
                status_copy = s_storage_op.status;
            }

            revere::repair_storage_modal(
                GImGui,
                "Repair recording storage",
                s_storage_op.camera_name,
                s_storage_op.missing_path,
                s_storage_op.repair_mode,
                s_storage_op.locate_path,
                s_storage_op.progress.load(),
                s_storage_op.running.load(),
                s_storage_op.done.load(),
                s_storage_op.error.load(),
                status_copy,
                [&](){
                    auto maybe_camera = devices.get_camera_by_id(s_storage_op.camera_id);
                    if(maybe_camera.is_null()) return;
                    s_storage_op.running = true;
                    s_storage_op.done = false;
                    s_storage_op.error = false;
                    s_storage_op.progress = 0.f;
                    s_storage_op.cancel_requested = false;
                    {
                        std::lock_guard<std::mutex> g(s_storage_op.mtx);
                        s_storage_op.status.clear();
                    }
                    auto camera = maybe_camera.value();
                    if(s_storage_op.repair_mode == 1)
                    {
                        auto path = s_storage_op.locate_path;
                        std::thread([&stream_keeper, &devices, camera, path](){
                            _do_locate_storage(stream_keeper, devices, camera, path, s_storage_op);
                        }).detach();
                    }
                    else
                    {
                        // Empty new_dir = re-create in place, using the stored block geometry.
                        std::thread([&stream_keeper, &devices, camera](){
                            _do_reset_storage(stream_keeper, devices, camera, "", s_storage_op);
                        }).detach();
                    }
                },
                [&](){
                    s_storage_op.running = false;
                    s_storage_op.done = false;
                    s_storage_op.error = false;
                    s_storage_op.progress = 0.f;
                    s_storage_op.start_fresh = false;
                    s_storage_op.repair_mode = 0;
                    s_storage_op.locate_path.clear();
                    {
                        std::lock_guard<std::mutex> g(s_storage_op.mtx);
                        s_storage_op.status.clear();
                    }
                    camera_setup_wizard.cancel();
                }
            );
        }
    );

    camera_setup_wizard.add_step(
        "change_retention_modal",
        [&camera_setup_wizard, &devices, &stream_keeper](){
            ImGui::OpenPopup("Change retention");

            string status_copy;
            {
                std::lock_guard<std::mutex> g(s_storage_op.mtx);
                status_copy = s_storage_op.status;
            }

            revere::change_retention_modal(
                GImGui,
                "Change retention",
                s_storage_op.camera_name,
                s_storage_op.byte_rate,
                s_storage_op.motion_detection,
                s_storage_op.retention_days,
                s_storage_op.delete_confirmed,
                s_storage_op.new_num_blocks,
                s_storage_op.new_block_size,
                s_storage_op.progress.load(),
                s_storage_op.running.load(),
                s_storage_op.done.load(),
                s_storage_op.error.load(),
                status_copy,
                [&](){
                    auto maybe_camera = devices.get_camera_by_id(s_storage_op.camera_id);
                    if(maybe_camera.is_null()) return;
                    s_storage_op.running = true;
                    s_storage_op.done = false;
                    s_storage_op.error = false;
                    s_storage_op.progress = 0.f;
                    s_storage_op.cancel_requested = false;
                    {
                        std::lock_guard<std::mutex> g(s_storage_op.mtx);
                        s_storage_op.status.clear();
                    }
                    auto camera = maybe_camera.value();
                    int64_t nb = s_storage_op.new_num_blocks;
                    int64_t bs = s_storage_op.new_block_size;
                    double days = s_storage_op.retention_days;
                    std::thread([&stream_keeper, &devices, camera, nb, bs, days](){
                        _do_change_retention(stream_keeper, devices, camera, nb, bs, days, s_storage_op);
                    }).detach();
                },
                [&](){
                    s_storage_op.running = false;
                    s_storage_op.done = false;
                    s_storage_op.error = false;
                    s_storage_op.progress = 0.f;
                    s_storage_op.delete_confirmed = false;
                    {
                        std::lock_guard<std::mutex> g(s_storage_op.mtx);
                        s_storage_op.status.clear();
                    }
                    camera_setup_wizard.cancel();
                },
                [&](){
                    s_storage_op.cancel_requested = true;
                }
            );
        }
    );

    camera_setup_wizard.add_step(
        "stop_camera_modal",
        [&ui_state, &camera_setup_wizard, &devices, &stream_keeper](){
            ImGui::OpenPopup("Stop recording");
            revere::stop_camera_modal(
                GImGui,
                "Stop recording",
                ui_state.camera_to_stop_name,
                [&](){
                    // Stopped here, by the person at this computer: the stream keeper ends its recording, and its
                    // video is kept (r_camera::stopped).
                    const auto id = ui_state.camera_to_stop_id;
                    ui_state.camera_to_stop_id.clear();
                    if(!id.empty() && devices.set_camera_stopped(id, true, "desktop"))
                    {
                        R_LOG_INFO("Camera %s stopped from the desktop app", id.c_str());
                        _show_stop_now(ui_state, devices, stream_keeper, id, true);
                    }
                    camera_setup_wizard.cancel();
                },
                [&](){
                    ui_state.camera_to_stop_id.clear();
                    camera_setup_wizard.cancel();
                }
            );
        }
    );

    camera_setup_wizard.add_step(
        "remove_camera_modal",
        [&ui_state, &camera_setup_wizard, &devices, &stream_keeper](){
            ImGui::OpenPopup("Remove camera");
            revere::remove_camera_modal(
                GImGui,
                "Remove camera",
                ui_state.camera_to_remove_name,
                ui_state.delete_camera_files,
                [&](){
                    // Delete files callback
                    auto camera_id = ui_state.selected_camera_id();
                    if(!camera_id.is_null())
                    {
                        auto maybe_camera = devices.get_camera_by_id(camera_id.value());
                        if(!maybe_camera.is_null())
                        {
                            auto camera = maybe_camera.value();

                            // First, unassign the camera - this will trigger stream_keeper
                            // to stop recording and close all file handles
                            devices.unassign_camera(camera);

                            // Wait until the stream keeper has actually torn down the
                            // recording context: is_recording() is answered on its thread
                            // after it reconciles assignments, so false means the writers
                            // are destroyed. Deleting files (notably the .mdnts.db) under a
                            // live writer crashes its destructor.
                            auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
                            bool stopped = false;
                            while(std::chrono::steady_clock::now() < deadline)
                            {
                                if(!stream_keeper.is_recording(camera.id))
                                {
                                    stopped = true;
                                    break;
                                }
                                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                            }

                            if(stopped)
                                _delete_camera_files(camera);
                            else R_LOG_ERROR("Camera %s still recording after 30s; not deleting its files", camera.id.c_str());
                        }
                    }
                    ui_state.reset_selection();
                    ui_state.delete_camera_files = false;
                    camera_setup_wizard.cancel();
                },
                [&](){
                    // Keep files callback
                    auto camera_id = ui_state.selected_camera_id();
                    if(!camera_id.is_null())
                    {
                        auto maybe_camera = devices.get_camera_by_id(camera_id.value());
                        if(!maybe_camera.is_null())
                        {
                            auto camera = maybe_camera.value();
                            devices.unassign_camera(camera);
                        }
                    }
                    ui_state.reset_selection();
                    ui_state.delete_camera_files = false;
                    camera_setup_wizard.cancel();
                },
                [&](){
                    // Cancel callback
                    ui_state.delete_camera_files = false;
                    camera_setup_wizard.cancel();
                }
            );
        }
    );
}

string _get_icon_path()
{
#ifdef IS_WINDOWS
    return r_fs::path_join(
        r_fs::working_directory(),
        "R.ico"
    );
#endif

#ifdef IS_MACOS
    // The bare mark as a template image (tools/icons/build-icons.sh), so it
    // fills the menu bar slot and takes the menu bar's colour.
    return r_fs::path_join(r_fs::working_directory(), "R-menubar.png");
#endif

#ifdef IS_LINUX
    // In Flatpak, use icon name (not path) for libappindicator compatibility
    const char* flatpak_id = getenv("FLATPAK_ID");
    if (flatpak_id != nullptr)
    {
        // Return just the icon name - libappindicator will find it in the icon theme
        return "io.github.dicroce.Revere";
    }

    // In Snap, use icon name (not path) for libappindicator compatibility
    const char* snap = getenv("SNAP");
    if (snap != nullptr)
    {
        // Return just the icon name - libappindicator will find it in the icon theme
        return "revere";
    }

    // Try AppImage-style icon path
    std::string rel_icon_path = "/../share/icons/hicolor/128x128/apps/revere.png";
    std::string full_icon_path = r_fs::path_join(r_fs::working_directory(), rel_icon_path);

    if (r_fs::file_exists(full_icon_path))
        return full_icon_path;

    // Fallback to local PNG icon
    return r_fs::path_join(r_fs::working_directory(), "R.png");
#endif
}

void _set_working_dir()
{
    // Set the current working directory to the directory of the executable
    auto exe_path = r_fs::current_exe_path();
    auto wd = exe_path.substr(0, exe_path.find_last_of(PATH_SLASH));
    R_LOG_INFO("wd: %s", wd.c_str());
    r_fs::change_working_directory(wd);
}

// The window's pixels to a point on Windows, where SDL keeps the window in points (SDL_HINT_WINDOWS_DPI_SCALING) and
// the renderer's output is in pixels: 1.5 at a 150% display scale. `last` while there's no size to read (minimized).
// 1 elsewhere: macOS keeps its own Retina handling, and Linux isn't DPI-aware.
static float _display_scale(SDL_Window* window, SDL_Renderer* renderer, float last)
{
#ifdef IS_WINDOWS
    int w = 0, h = 0, pw = 0, ph = 0;
    SDL_GetWindowSize(window, &w, &h);
    if(w <= 0 || SDL_GetRendererOutputSize(renderer, &pw, &ph) != 0 || pw <= 0)
        return last;
    return r_ui_utils::display_scale(pw, w);
#else
    (void)window;
    (void)renderer;
    (void)last;
    return 1.0f;
#endif
}

void _set_adaptive_window_size(SDL_Window* window)
{
    // Get display bounds (which excludes taskbars/menubars on some platforms)
    SDL_Rect display_bounds;
    if (SDL_GetDisplayUsableBounds(0, &display_bounds) != 0)
    {
        R_LOG_WARNING("Unable to detect display bounds, using default window size");
        return;
    }

    int monitor_x = display_bounds.x;
    int monitor_y = display_bounds.y;
    int monitor_width = display_bounds.w;
    int monitor_height = display_bounds.h;

    R_LOG_INFO("Monitor workarea: %dx%d at (%d, %d)", monitor_width, monitor_height, monitor_x, monitor_y);

    // Target window should be approximately 1/3 of monitor width and 1/3 of monitor height
    // On macOS, use a larger initial window size (75% instead of 1/3)
#ifdef IS_MACOS
    int target_width = (monitor_width * 3) / 4;
    int target_height = (monitor_height * 3) / 4;
#else
    int target_width = monitor_width / 3;
    int target_height = monitor_height / 3;
#endif

    // Ensure minimum usable size (640x360 is reasonable minimum)
    const int min_width = 640;
    const int min_height = 360;
    if (target_width < min_width || target_height < min_height)
    {
        R_LOG_WARNING("Calculated window size too small (%dx%d), using minimum", target_width, target_height);
        target_width = min_width;
        target_height = min_height;
    }

    // Ensure we don't exceed monitor workarea
    if (target_width > monitor_width)
        target_width = monitor_width;
    if (target_height > monitor_height)
        target_height = monitor_height;

    R_LOG_INFO("Setting adaptive window size: %dx%d", target_width, target_height);
    SDL_SetWindowSize(window, target_width, target_height);

    // Center window on monitor
    int window_x = monitor_x + (monitor_width - target_width) / 2;
    int window_y = monitor_y + (monitor_height - target_height) / 2;
    SDL_SetWindowPosition(window, window_x, window_y);
}

// Puts the main window where it was when Revere last ran, if enough of that
// spot is on a display connected now (moved fully on screen, shrunk if it no
// longer fits); otherwise the adaptive size, centered. SDL window coordinates
// are logical points, so a HiDPI display needs no conversion. Returns whether
// it was maximized, to maximize it again once it's shown.
static bool _place_window(SDL_Window* window, const revere::configure_state& cfg)
{
    auto saved = cfg.get_window_placement();
    if(saved)
    {
        std::vector<r_ui_utils::window_rect> displays;
        for(int i = 0; i < SDL_GetNumVideoDisplays(); ++i)
        {
            SDL_Rect b;
            if(SDL_GetDisplayUsableBounds(i, &b) == 0)
                displays.push_back({b.x, b.y, b.w, b.h});
        }

        // Room for the title bar above the client area (0 where SDL can't tell).
        int top = 0;
        SDL_GetWindowBordersSize(window, &top, nullptr, nullptr, nullptr);

        auto r = r_ui_utils::restore_window_rect(saved->rect, displays, top);
        if(r)
        {
            R_LOG_INFO("Restoring window: %dx%d at (%d, %d)%s", r->w, r->h, r->x, r->y, saved->maximized ? ", maximized" : "");
            SDL_SetWindowSize(window, r->w, r->h);
            SDL_SetWindowPosition(window, r->x, r->y);
            return saved->maximized;
        }
        R_LOG_INFO("Saved window position %dx%d at (%d, %d) is off every display; centering",
                   saved->rect.w, saved->rect.h, saved->rect.x, saved->rect.y);
    }

    _set_adaptive_window_size(window);
    return false;
}

// Remembers where the window is now. Hidden (in the tray) or minimized, the
// last record stands; maximized, it keeps the normal size and position to come
// back to.
static void _record_window_placement(SDL_Window* window, revere::configure_state& cfg)
{
    auto flags = SDL_GetWindowFlags(window);
    if(flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED))
        return;

    revere::window_placement wp;
    wp.maximized = (flags & SDL_WINDOW_MAXIMIZED) != 0;
    auto prev = cfg.get_window_placement();
    if(wp.maximized && prev)
        wp.rect = prev->rect;
    else
    {
        SDL_GetWindowPosition(window, &wp.rect.x, &wp.rect.y);
        SDL_GetWindowSize(window, &wp.rect.w, &wp.rect.h);
    }
    cfg.set_window_placement(wp);
}

void _set_window_icon(SDL_Window* window)
{
    int x, y, channels;
    unsigned char* pixels = stbi_load_from_memory(R_32x32_png, R_32x32_png_len, &x, &y, &channels, 4);
    if (pixels)
    {
        // Create SDL surface from pixel data
        SDL_Surface* icon = SDL_CreateRGBSurfaceFrom(
            pixels, x, y, 32, x * 4,
            0x000000FF, 0x0000FF00, 0x00FF0000, 0xFF000000
        );
        if (icon)
        {
            SDL_SetWindowIcon(window, icon);
            SDL_FreeSurface(icon);
        }
        stbi_image_free(pixels);
    }
}

// ---- systemd service install/uninstall (Linux only) -----------------------
// Opt-in: a desktop user just runs revere; someone who wants a 24/7 daemon runs
// `sudo revere --install-service`. Decoupled from `make install` so the desktop
// install never drags in a service/user/state dir. Mirrors the Windows
// "Start Revere with system" deliberate action.
#ifdef IS_LINUX
#include <unistd.h>
#include <pwd.h>
#include <grp.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <cstdlib>
#include <cstdio>

static const char* REVERE_SERVICE_USER = "revere";
static const char* REVERE_SERVICE_UNIT = "/etc/systemd/system/revere.service";

// Lets the service user hold logind's "sleep" inhibitor, so Revere can keep
// the computer awake while it records: polkit's default for a user with no
// session is to ask for an admin password, which a service can't give. polkit
// 0.106+ reads JavaScript rules; 0.105 (Ubuntu 22.04) reads .pkla files. Each
// is written where its directory exists.
static const char* REVERE_POLKIT_RULES = "/etc/polkit-1/rules.d/50-revere-keep-awake.rules";
static const char* REVERE_POLKIT_PKLA = "/etc/polkit-1/localauthority/50-local.d/50-revere-keep-awake.pkla";

static bool _dir_exists(const std::string& path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

static int _install_keep_awake_rule()
{
    if(geteuid() != 0)
    {
        fprintf(stderr, "revere --install-keep-awake-rule must be run as root.\n");
        return 1;
    }

    const std::string rules =
        "// Written by revere --install-service: lets the Revere service keep this\n"
        "// computer from sleeping while it records cameras.\n"
        "polkit.addRule(function(action, subject) {\n"
        "    if (action.id == \"org.freedesktop.login1.inhibit-block-sleep\" &&\n"
        "        subject.user == \"" + std::string(REVERE_SERVICE_USER) + "\") {\n"
        "        return polkit.Result.YES;\n"
        "    }\n"
        "});\n";
    const std::string pkla =
        "# Written by revere --install-service: lets the Revere service keep this\n"
        "# computer from sleeping while it records cameras.\n"
        "[Revere keep this computer awake]\n"
        "Identity=unix-user:" + std::string(REVERE_SERVICE_USER) + "\n"
        "Action=org.freedesktop.login1.inhibit-block-sleep\n"
        "ResultAny=yes\n"
        "ResultInactive=yes\n"
        "ResultActive=yes\n";

    bool wrote = false;
    auto write = [&](const char* path, const std::string& text) {
        try
        {
            r_fs::write_file(reinterpret_cast<const uint8_t*>(text.data()), text.size(), path);
            chmod(path, 0644);
            printf("Wrote %s\n", path);
            wrote = true;
        }
        catch(const std::exception& e)
        {
            fprintf(stderr, "Warning: could not write %s: %s\n", path, e.what());
        }
    };
    if(_dir_exists("/etc/polkit-1/rules.d"))
        write(REVERE_POLKIT_RULES, rules);
    if(_dir_exists("/etc/polkit-1/localauthority/50-local.d"))
        write(REVERE_POLKIT_PKLA, pkla);

    if(!wrote)
        printf("No polkit rules directory found: the service may not be able to keep this computer awake.\n");
    return 0;
}

static void _uninstall_keep_awake_rule()
{
    for(auto path : {REVERE_POLKIT_RULES, REVERE_POLKIT_PKLA})
    {
        if(!r_fs::file_exists(path))
            continue;
        try
        {
            r_fs::remove_file(path);
            printf("Removed %s\n", path);
        }
        catch(const std::exception& e)
        {
            fprintf(stderr, "Failed to remove %s: %s\n", path, e.what());
        }
    }
}

// stat() of one place, for service_access.h.
static revere::path_entry _stat_path(const std::string& path)
{
    revere::path_entry e;
    struct stat st;
    if(stat(path.c_str(), &st) != 0)
        return e;
    e.exists = true;
    e.is_dir = S_ISDIR(st.st_mode);
    e.mode = st.st_mode & 07777;
    e.uid = st.st_uid;
    e.gid = st.st_gid;
    if(struct passwd* owner = getpwuid(st.st_uid))
        e.owner = owner->pw_name;
    return e;
}

// Asks the system itself whether `pw` may do `want` (R_OK | W_OK | X_OK) to `path`: a child takes on that user, its
// group and its other groups, and calls access(). Mode bits, ACLs and security modules all have their say.
static bool _user_may(uid_t uid, gid_t gid, const std::vector<gid_t>& groups, const std::string& path, int want)
{
    pid_t pid = fork();
    if(pid < 0)
        return true;    // can't ask: don't refuse on a guess
    if(pid == 0)
    {
        if(setgroups(groups.size(), groups.data()) != 0 || setgid(gid) != 0 || setuid(uid) != 0)
            _exit(2);
        _exit(access(path.c_str(), want) == 0 ? 0 : 1);
    }
    int status = 0;
    if(waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
        return true;
    return WEXITSTATUS(status) != 1;
}

// Why the service user can't use the program, the data folder or the secret folder, or empty when it can. A folder
// that isn't there yet is judged by the nearest one above it, where the service will make it. Copies what it needs
// from `pw` first: getpwuid() in _stat_path reuses the record it points to.
static std::string _service_access_refusal(const struct passwd* pw,
                                           const std::string& exe_path,
                                           const std::string& data_dir,
                                           const std::string& secret_dir)
{
    revere::service_identity who;
    who.name = pw->pw_name;
    who.uid = pw->pw_uid;
    who.gid = pw->pw_gid;

    int ngroups = 64;
    std::vector<gid_t> groups(ngroups);
    if(getgrouplist(who.name.c_str(), who.gid, groups.data(), &ngroups) < 0)
    {
        groups.resize(ngroups);
        if(getgrouplist(who.name.c_str(), who.gid, groups.data(), &ngroups) < 0)
            ngroups = 0;
    }
    groups.resize(ngroups);
    for(auto g : groups)
        who.groups.push_back(g);

    struct need { const char* what; std::string path; unsigned want; };
    const unsigned rwx = revere::want_read | revere::want_write | revere::want_search;
    const need needs[] = {
        {"program", exe_path, revere::want_search},
        {"data folder", data_dir, rwx},
        {"secret folder", secret_dir, rwx},
    };
    for(const auto& n : needs)
    {
        std::string probe = n.path;
        unsigned want = n.want;
        while(!r_fs::file_exists(probe) && probe != "/")
        {
            auto slash = probe.find_last_of('/');
            probe = (slash == 0 || slash == std::string::npos) ? std::string("/") : probe.substr(0, slash);
            want = revere::want_write | revere::want_search;
        }
        if(_user_may(who.uid, who.gid, groups, probe, (int)want))
            continue;
        auto blocker = revere::service_access_blocker(n.path, n.want, who, _stat_path);
        return revere::service_access_refusal(n.what, n.path, blocker, who.name);
    }
    return std::string();
}

static std::string _env(const char* name)
{
    const char* v = getenv(name);
    return v ? std::string(v) : std::string();
}

static int _install_systemd_service(const std::string& data_dir_arg, const std::string& secret_dir_arg)
{
    // Before the root check: there's no point in running it again with sudo.
    auto refusal = revere::service_install_refusal(r_fs::current_exe_path(), _env("APPDIR"), _env("SNAP"));
    if(!refusal.empty())
    {
        fprintf(stderr, "%s\n", refusal.c_str());
        return 1;
    }

    if(geteuid() != 0)
    {
        fprintf(stderr, "revere --install-service must be run as root (try: sudo revere --install-service)\n");
        return 1;
    }

    // The unit runs from / and not from here, so relative paths are made absolute against where this was run.
    const auto cwd = r_fs::working_directory();
    std::string data_dir   = revere::absolute_service_path(data_dir_arg.empty() ? std::string("/var/lib/revere") : data_dir_arg, cwd);
    std::string secret_dir = secret_dir_arg.empty() ? (data_dir + "/secret") : revere::absolute_service_path(secret_dir_arg, cwd);
    std::string exe_path   = r_fs::current_exe_path();

    // Where they are decides two of the unit's sandbox options (service_unit.h).
    const auto places = revere::service_places_of({exe_path, data_dir, secret_dir});
    std::string unit = revere::service_unit_text(exe_path, data_dir, secret_dir, REVERE_SERVICE_USER, places);
    if(unit.empty())
    {
        fprintf(stderr, "systemd can't run a path with a line break or another control character in it: %s, %s or %s\n",
                exe_path.c_str(), data_dir.c_str(), secret_dir.c_str());
        return 1;
    }

    // 1. Create the dedicated system user if it doesn't exist.
    if(getpwnam(REVERE_SERVICE_USER) == nullptr)
    {
        std::string cmd = std::string("useradd --system --no-create-home --shell /usr/sbin/nologin ") + REVERE_SERVICE_USER;
        if(system(cmd.c_str()) != 0)
        {
            fprintf(stderr, "Failed to create system user '%s'.\n", REVERE_SERVICE_USER);
            return 1;
        }
        printf("Created system user '%s'.\n", REVERE_SERVICE_USER);
    }

    struct passwd* pw = getpwnam(REVERE_SERVICE_USER);
    if(pw == nullptr)
    {
        fprintf(stderr, "System user '%s' not found after creation.\n", REVERE_SERVICE_USER);
        return 1;
    }

    // 2. Create + own the data dir (revere creates video/logs/config/db and the
    //    secret/ subdir inside it itself on first run).
    bool made_data_dir = false;
    try
    {
        if(!r_fs::file_exists(data_dir))
        {
            r_fs::mkdir_p(data_dir);
            made_data_dir = true;
        }
    }
    catch(const std::exception& e)
    {
        fprintf(stderr, "Failed to create data dir %s: %s\n", data_dir.c_str(), e.what());
        return 1;
    }
    if(chown(data_dir.c_str(), pw->pw_uid, pw->pw_gid) != 0)
        fprintf(stderr, "Warning: could not chown %s to %s.\n", data_dir.c_str(), REVERE_SERVICE_USER);
    chmod(data_dir.c_str(), 0700);

    // The service runs as that user: it must be able to run the program and get to its folders, or it would fail at
    // every start (a folder in a home that's closed to others, say).
    auto access_refusal = _service_access_refusal(pw, exe_path, data_dir, secret_dir);
    if(!access_refusal.empty())
    {
        fprintf(stderr, "%s", access_refusal.c_str());
        // The folder this made is no use to anyone: take it back (only if it's still empty).
        if(made_data_dir)
            rmdir(data_dir.c_str());
        return 1;
    }

    // 3. Write the unit with the running binary's absolute path baked in.
    try
    {
        r_fs::write_file(reinterpret_cast<const uint8_t*>(unit.data()), unit.size(), REVERE_SERVICE_UNIT);
    }
    catch(const std::exception& e)
    {
        fprintf(stderr, "Failed to write %s: %s\n", REVERE_SERVICE_UNIT, e.what());
        return 1;
    }
    printf("Wrote %s\n", REVERE_SERVICE_UNIT);
    printf("%s", revere::service_sandbox_notes(places).c_str());

    // 4. Let it keep the computer awake while it records.
    _install_keep_awake_rule();

    // 5. Reload, enable and start.
    if(system("systemctl daemon-reload") != 0)
        fprintf(stderr, "Warning: 'systemctl daemon-reload' failed.\n");
    if(system("systemctl enable --now revere.service") != 0)
    {
        fprintf(stderr, "Failed to enable/start revere.service. Check: systemctl status revere\n");
        return 1;
    }

    printf("\nRevere is installed and running as a system service.\n");
    printf("  Data dir:  %s\n", data_dir.c_str());
    printf("  Status:    systemctl status revere\n");
    printf("  Logs:      journalctl -u revere -f\n");
    printf("  Web UI:    http://localhost:8088/ (on this machine only; from another computer, open\n");
    printf("             a tunnel first: ssh -L 8088:localhost:8088 <this machine>)\n");
    return 0;
}

static int _uninstall_systemd_service()
{
    if(geteuid() != 0)
    {
        fprintf(stderr, "revere --uninstall-service must be run as root (try: sudo revere --uninstall-service)\n");
        return 1;
    }

    // Best-effort: stop + disable, remove the unit, reload. Leaves the data dir
    // and the 'revere' user intact so recordings/credentials aren't destroyed.
    system("systemctl disable --now revere.service");

    // Where the unit kept its data, to say so once the unit is gone.
    std::string data_dir, secret_dir;
    if(r_fs::file_exists(REVERE_SERVICE_UNIT))
    {
        try
        {
            auto bytes = r_fs::read_file(REVERE_SERVICE_UNIT);
            std::string text(bytes.begin(), bytes.end());
            data_dir = revere::service_unit_option(text, "--data-dir");
            secret_dir = revere::service_unit_option(text, "--secret-dir");
        }
        catch(const std::exception& e)
        {
            fprintf(stderr, "Could not read %s: %s\n", REVERE_SERVICE_UNIT, e.what());
        }

        try
        {
            r_fs::remove_file(REVERE_SERVICE_UNIT);
            printf("Removed %s\n", REVERE_SERVICE_UNIT);
        }
        catch(const std::exception& e)
        {
            fprintf(stderr, "Failed to remove %s: %s\n", REVERE_SERVICE_UNIT, e.what());
        }
    }
    system("systemctl daemon-reload");

    _uninstall_keep_awake_rule();

    printf("\nRevere service removed. The '%s' user and its data dir were left intact.\n", REVERE_SERVICE_USER);
    if(!data_dir.empty())
        printf("  Remove recordings + credentials:  sudo rm -rf %s\n", revere::shell_quote(data_dir).c_str());
    if(!secret_dir.empty() && (data_dir.empty() || secret_dir.rfind(data_dir + "/", 0) != 0))
        printf("  Remove the encryption key:        sudo rm -rf %s\n", revere::shell_quote(secret_dir).c_str());
    printf("  Remove the service user:          sudo userdel %s\n", REVERE_SERVICE_USER);
    return 0;
}
#endif

static std::string _help_text()
{
    return
        "Revere Video Surveillance System\n"
        "\n"
        "Usage:\n"
        "  revere [options]\n"
        "\n"
        "With no options Revere starts the desktop application (minimizes to the\n"
        "system tray).\n"
        "\n"
        "General:\n"
        "  --help, -h               Show this message and exit.\n"
        "  --version                Show the version and build type, then exit.\n"
        "  --start_minimized        Start minimized to the system tray.\n"
        "  --quit                   Signal a running instance to quit, then exit.\n"
        "\n"
        "Headless / daemon:\n"
        "  --headless               Run without a GUI: recording, discovery and the\n"
        "                           REST API + web UI on http://localhost:8088/.\n"
        "  --data-dir <path>        Store database, recordings, logs and config under\n"
        "                           <path> (default: per-user data directory).\n"
        "  --secret-dir <path>      Store the master encryption key under <path>\n"
        "                           (default: per-user config directory).\n"
        "  --tray                   Show only a tray icon for a Revere that is already\n"
        "                           running (e.g. the headless service): its status and\n"
        "                           a link to the web UI. Records nothing itself.\n"
        "\n"
        "Service management (Linux only, run with sudo):\n"
        "  --install-service        Create the 'revere' user and a systemd unit that\n"
        "                           runs Revere headless on boot, then enable + start.\n"
        "  --uninstall-service      Stop and remove the systemd unit (keeps the data\n"
        "                           directory and the 'revere' user).\n"
        "  --install-keep-awake-rule\n"
        "                           Write the polkit rule that lets the service keep\n"
        "                           the computer awake (--install-service does this).\n"
        "\n"
        "Diagnostics:\n"
        "  --sim_mttf_seconds <n>   Simulate random stream failures ~every n seconds\n"
        "                           (robustness / leak testing).\n"
        "\n"
        "Examples:\n"
        "  revere\n"
        "  revere --headless --data-dir /var/lib/revere --secret-dir /var/lib/revere/secret\n"
        "  sudo revere --install-service\n";
}

#ifdef IS_WINDOWS
// revere.exe is a GUI-subsystem binary with no console of its own. Attach to the
// launching console (if any) and write directly to it so `revere --help` from a
// terminal actually shows output.
static void _emit_console_text(const std::string& text)
{
    if(AttachConsole(ATTACH_PARENT_PROCESS))
    {
        HANDLE h = CreateFileA("CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if(h != INVALID_HANDLE_VALUE)
        {
            DWORD written = 0;
            WriteFile(h, text.data(), (DWORD)text.size(), &written, nullptr);
            CloseHandle(h);
        }
    }
}
#else
static void _emit_console_text(const std::string& text)
{
    fputs(text.c_str(), stdout);
}
#endif

// Lines for someone who started Revere from a terminal. On Linux the log goes to the system log, not to the screen,
// and on Windows to a file; macOS's log is on stdout already. Under a service manager stderr isn't a terminal.
static void _say_in_terminal(const std::string& text)
{
#if defined(IS_WINDOWS)
    _emit_console_text(text + "\n");
#elif defined(IS_LINUX)
    if(isatty(STDERR_FILENO))
        fprintf(stderr, "%s\n", text.c_str());
#else
    (void)text;
#endif
}

// The renderer: Metal on macOS (software if it won't start); software first on Windows and Linux, as before (Direct3D
// and OpenGL have misbehaved on some drivers, and OpenGL is a packaging problem for AppImage and Snap). REVERE_RENDERER=
// accelerated opts in to the GPU renderer there; =software forces software everywhere. Which was chosen is logged.
static SDL_Renderer* _create_renderer(SDL_Window* window)
{
    const auto mode = revere::renderer_mode_from(getenv("REVERE_RENDERER"));
#if defined(IS_WINDOWS)
    const auto platform = revere::render_platform::windows;
#elif defined(IS_MACOS)
    const auto platform = revere::render_platform::macos;
#else
    const auto platform = revere::render_platform::linux_;
#endif
    SDL_Renderer* renderer = nullptr;
    // No PRESENTVSYNC: SDL_RenderPresent() with vsync can block indefinitely on old/buggy GPU drivers, freezing the
    // entire UI. The loop's SDL_WaitEventTimeout(100) paces it.
    for(const auto& attempt : revere::renderer_attempts(mode, platform))
    {
        SDL_SetHint(SDL_HINT_RENDER_DRIVER, attempt.driver.empty() ? nullptr : attempt.driver.c_str());
        renderer = SDL_CreateRenderer(window, -1, attempt.accelerated ? SDL_RENDERER_ACCELERATED : SDL_RENDERER_SOFTWARE);
        if(renderer)
            break;
        R_LOG_WARNING("%s renderer%s%s did not start: %s", attempt.accelerated ? "Accelerated" : "Software",
            attempt.driver.empty() ? "" : " ", attempt.driver.c_str(), SDL_GetError());
    }
    SDL_SetHint(SDL_HINT_RENDER_DRIVER, nullptr);
    if(renderer)
    {
        SDL_RendererInfo info;
        if(SDL_GetRendererInfo(renderer, &info) == 0)
            R_LOG_INFO("Renderer: %s (%s)", info.name, (info.flags & SDL_RENDERER_ACCELERATED) ? "accelerated" : "software");
    }
    return renderer;
}

// A hash of what ImGui built for this frame: its vertices, indices and draw commands. The same hash as the frame
// before means the window already shows it, so it is not drawn again.
static uint64_t _draw_data_hash(const ImDrawData* dd)
{
    // Textures created or updated in place (same id, new pixels) change what a frame looks like without changing its draw data.
    uint64_t h = revere::hash_value(r_ui_utils::texture_generation().load(std::memory_order_relaxed), 1469598103934665603ULL);
    h = revere::hash_value(dd->DisplaySize.x, h);
    h = revere::hash_value(dd->DisplaySize.y, h);
    h = revere::hash_value(dd->FramebufferScale.x, h);
    h = revere::hash_value(dd->FramebufferScale.y, h);
    for(int n = 0; n < dd->CmdListsCount; ++n)
    {
        const ImDrawList* list = dd->CmdLists[n];
        h = revere::hash_bytes(list->VtxBuffer.Data, (size_t)list->VtxBuffer.Size * sizeof(ImDrawVert), h);
        h = revere::hash_bytes(list->IdxBuffer.Data, (size_t)list->IdxBuffer.Size * sizeof(ImDrawIdx), h);
        for(const ImDrawCmd& cmd : list->CmdBuffer)
        {
            h = revere::hash_value(cmd.ClipRect, h);
            h = revere::hash_value(cmd.TextureId, h);
            h = revere::hash_value(cmd.VtxOffset, h);
            h = revere::hash_value(cmd.IdxOffset, h);
            h = revere::hash_value(cmd.ElemCount, h);
            h = revere::hash_value(cmd.UserCallback, h);
        }
    }
    return h;
}

// Whether the window can be seen. Hidden to the tray or minimised (SDL's flags), and on macOS also covered by other
// windows, on another desktop or hidden with the app, which SDL has no event for.
static bool _window_drawable(SDL_Window* window)
{
    const Uint32 flags = SDL_GetWindowFlags(window);
    const bool shown = (flags & SDL_WINDOW_SHOWN) && !(flags & SDL_WINDOW_HIDDEN);
    const bool minimised = (flags & SDL_WINDOW_MINIMIZED) != 0;
#ifdef IS_MACOS
    const bool occluded = macos_window_unseen(window);
#else
    const bool occluded = false;
#endif
    return revere::window_drawable(shown, minimised, occluded);
}

#ifdef IS_WINDOWS
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR pCmdLine, int)
#endif
#if defined(IS_LINUX) || defined(IS_MACOS)
int main(int argc, char** argv)
#endif
{
    // Parse arguments early — needed for --quit before single-instance check
#ifdef IS_WINDOWS
    int argc;
    // Use GetCommandLineW() to get the FULL command line including exe path
    // pCmdLine only contains arguments without the exe name
    LPWSTR* argv_p = CommandLineToArgvW(GetCommandLineW(), &argc);
    vector<string> arg_storage;
    for(int i = 0; i < argc; i++)
        arg_storage.push_back(r_string_utils::convert_wide_string_to_multi_byte_string(argv_p[i]));
    argc = (int)arg_storage.size();
    vector<char*> argv(argc);
    for(int i = 0; i < argc; i++)
        argv[i] = const_cast<char*>(arg_storage[i].c_str());
#endif
    auto args = r_args::parse_arguments(argc, &argv[0]);

    // Before anything allocates large buffers; logged once the logger is up.
    const auto malloc_note = r_utils::r_malloc_tuning::apply();

    // Started by r_restart::restart() (uninstalling a plugin): the copy that
    // started this one must be gone first, with its lock, ports and plugins.
    r_utils::r_restart::wait_for_predecessor();

    if(r_args::check_argument(args, "--help") || r_args::check_argument(args, "-h"))
    {
        _emit_console_text(_help_text());
        return 0;
    }

    if(r_args::check_argument(args, "--version"))
    {
        _emit_console_text(r_vss::revere_build_summary() + "\n");
        return 0;
    }

    auto maybe_quit = r_args::check_argument(args, "--quit");

    // Path overrides must be applied before anything resolves top_dir() or the
    // secure-store key path (lock file, db, recordings, credentials all derive
    // from these). --data-dir relocates bulk state; --secret-dir relocates the
    // master key (defaults to the home-based location when omitted).
    std::string data_dir_arg;
    if(r_args::check_argument(args, "--data-dir", data_dir_arg) && !data_dir_arg.empty())
        revere::set_data_dir(r_fs::platform_path(data_dir_arg));

    std::string secret_dir_arg;
    if(r_args::check_argument(args, "--secret-dir", secret_dir_arg) && !secret_dir_arg.empty())
        r_utils::r_secure_store::set_key_dir(r_fs::platform_path(secret_dir_arg));

    // One-shot service management. Linux-only — on other platforms it says so
    // and exits rather than silently launching the GUI. Runs before the single-
    // instance lock / GUI / core startup.
    if(r_args::check_argument(args, "--install-service") || r_args::check_argument(args, "--uninstall-service"))
    {
        if(!r_utils::r_platform::is_linux())
        {
            fprintf(stderr, "--install-service / --uninstall-service are only supported on Linux (this is %s).\n",
                    r_utils::r_platform::os_name());
            return 1;
        }
#ifdef IS_LINUX
        if(r_args::check_argument(args, "--install-service"))
            return _install_systemd_service(data_dir_arg, secret_dir_arg);
        return _uninstall_systemd_service();
#endif
    }

#ifdef IS_LINUX
    // For the .deb's postinst: a service installed before the rule existed.
    if(r_args::check_argument(args, "--install-keep-awake-rule"))
        return _install_keep_awake_rule();
#endif

    // A data directory that can't be made or written to: say which and why, and stop before anything is started in
    // it. (Revere used to end in an uncaught exception and a core dump here.)
    {
        auto problem = revere::data_dir_problem();
        if(!problem.empty())
        {
#ifdef IS_WINDOWS
            if(r_args::check_argument(args, "--headless"))
                _emit_console_text(problem + "\n");
            else
                MessageBoxW(NULL, r_string_utils::convert_multi_byte_string_to_wide_string(problem).c_str(), L"Revere", MB_OK | MB_ICONERROR);
#else
            fprintf(stderr, "%s\n", problem.c_str());
#endif
            return 1;
        }
    }

    // Tray companion for a Revere running elsewhere (usually the headless
    // service). Before the single-instance lock, which that Revere holds.
    if(r_args::check_argument(args, "--tray"))
    {
        r_logger::install_terminate();
        r_logger::install_logger(r_fs::platform_path(revere::sub_dir("logs")), "revere_tray_log_");
        _set_working_dir();
        return revere::run_tray_companion(_get_icon_path());
    }

    // Compute top_dir early for lock file path
    auto top_dir = revere::top_dir();
    auto lock_file_path = r_fs::platform_path(top_dir + "/revere.lock");

    if(maybe_quit)
    {
        // --quit mode: signal the running instance to exit and wait for it.
        // Used by the installer before replacing binaries.
        return r_app_instance::request_quit(REVERE_INSTANCE_NAME, lock_file_path, chrono::seconds(10), chrono::seconds(5)) ? 0 : 1;
    }

#ifdef IS_LINUX
    // The desktop app needs a desktop session. Without one GTK can't start, the
    // tray icon's constructor throws, and Revere used to end there with an abort
    // and a core dump. Say what's wrong instead, before the lock is taken or
    // anything is started. (GTK is initialized here rather than by the tray icon
    // a little later; the tray's own call then does nothing.)
    if(!r_args::check_argument(args, "--headless") && gtk_init_check(nullptr, nullptr) != TRUE)
    {
        fprintf(stderr,
                "Revere's desktop app needs a desktop session and couldn't connect to one\n"
                "(check that WAYLAND_DISPLAY or DISPLAY is set in this terminal).\n"
                "To run Revere without a desktop, use: revere --headless\n");
        return 1;
    }
#endif

    // Single instance check: prevent multiple revere processes from running.
    // It also takes --quit's requests (a named event on Windows, SIGTERM on
    // Linux/macOS).
    r_app_instance app_instance(REVERE_INSTANCE_NAME, lock_file_path);
    if(!app_instance.held())
    {
#ifdef IS_WINDOWS
        MessageBoxW(NULL, L"Revere is already running.", L"Revere", MB_OK | MB_ICONINFORMATION);
#else
        fprintf(stderr, "Revere is already running.\n");
#endif
        return 1;
    }

    // Releasing the process lock unblocks any waiting --quit process,
    // signalling that we have shut down.
    auto release_process_lock = [&]() { app_instance.release(); };

    // A camera's teardown still stuck when the stream keeper stopped (it is
    // logged by name): the rest of the cleanup would free what that thread may
    // still use, so leave now. The OS reclaims the rest, and storage recovers
    // from an unclean stop.
    auto exit_with_stuck_teardown = [&]() {
        R_LOG_ERROR("A camera teardown is still stuck; exiting without the rest of the cleanup");
        release_process_lock();
        std::_Exit(0);
    };

    r_logger::install_terminate();

    auto log_path = revere::sub_dir("logs");
    revere::sub_dir("config");  // Ensure config dir exists for plugins

    r_logger::install_logger(r_fs::platform_path(log_path), "revere_log_");
    if(!malloc_note.empty())
        R_LOG_INFO("%s", malloc_note.c_str());

    // "Start at login" written by an older revere may launch a path that's
    // gone (an AppImage's temporary mount); bring it up to date.
    r_startup::refresh_autostart("Revere", r_fs::current_exe_path(), "--start_minimized");
    r_logger::set_log_callback([](r_logger::LOG_LEVEL, const std::string& line) { s_log_tail.add(line); });

    // After the logger, so a settings file that can't be read is in the log.
    revere::configure_state cfg_state(r_fs::platform_path(top_dir));
    cfg_state.load();

    // Install before any worker threads start, so nothing can crash unwatched.
    // Dumps land beside the logs so "send me your logs directory" collects the
    // crash evidence too.
    r_crash_handler::install_crash_handler(
        r_fs::platform_path(revere::sub_dir("crashdumps")), "revere_crash_"
    );

    // UI state needs to be created before we can register the log callback
    // We'll register it after creating ui_state

    R_LOG_INFO("%s", r_vss::revere_build_summary().c_str());

    // Debug: Log all parsed arguments
    R_LOG_INFO("argc = %d", argc);
    for(int i = 0; i < argc; ++i)
        R_LOG_INFO("argv[%d] = '%s'", i, argv[i]);
    R_LOG_INFO("Parsed %zu arguments:", args.size());
    for(size_t i = 0; i < args.size(); ++i)
        R_LOG_INFO("  args[%zu]: name='%s', value='%s'", i, args[i].name.c_str(), args[i].value.c_str());

    auto maybe_start_minimized = r_args::check_argument(args, "--start_minimized");

    std::string sim_mttf_str;
    uint32_t sim_mttf_seconds = 0;
    if(r_args::check_argument(args, "--sim_mttf_seconds", sim_mttf_str))
        sim_mttf_seconds = (uint32_t)std::stoul(sim_mttf_str);

    R_LOG_INFO("Starting Revere: start_minimized = %s", maybe_start_minimized ? "true" : "false");

    r_raw_socket::socket_startup();

    // Headless, the web UI and the local API are how Revere is used: started without them it would record with
    // nothing able to reach it, and it used to say "Web UI: http://localhost:8088/" all the same. Stop instead, and a
    // service manager tries again later. Before the stream keeper, whose web server takes the port. (The desktop app
    // goes on without them.)
    if(r_args::check_argument(args, "--headless"))
    {
        auto problem = revere::web_port_problem(revere::WEB_PORT);
        if(!problem.empty())
        {
            R_LOG_ERROR("%s", problem.c_str());
            _say_in_terminal(problem);
            r_raw_socket::socket_cleanup();
            r_logger::clear_log_callback();
            r_logger::uninstall_logger();
            return 1;
        }
    }

    _set_working_dir();

    r_pipeline::gstreamer_init();

    // The last steps of a clean stop, run when main() is left: declared before the workers below, so they run after
    // every one of them is destroyed. They used to run at the end of main(), before its return destroyed the workers:
    // the stream keeper then let go of its RTSP server, mounts and whatever was still open on them after GStreamer had
    // been shut down, with the log already closed and the process lock already released. A stop that hung there said
    // "Shutdown complete", logged nothing more, and --quit, seeing the lock free, left the process running.
    bool stopped_cleanly = false;
    revere::scope_end last_steps(stopped_cleanly, [&]() {
        R_LOG_INFO("Discovery agent freed");
        r_pipeline::gstreamer_deinit();
        r_raw_socket::socket_cleanup();

        R_LOG_INFO("Shutdown complete");
        r_logger::clear_log_callback();
        r_logger::uninstall_logger();

        // Release the process lock last: we have fully shut down.
        release_process_lock();
    });

    // Setup Dear ImGui context early so we can pass it to stream keeper
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();

    r_disco::r_agent agent(r_fs::platform_path(top_dir));
    // Whether a camera that moves to an address that can't be checked (no MAC on file or readable there) is followed
    // without waiting for a person: the last value the cloud sent, or off (held until confirmed) when it never sent
    // one (r_disco::load_camera_move_policy). A different MAC is always held.
    agent.set_follow_unverified_moves(r_disco::load_camera_move_policy(r_fs::platform_path(top_dir)));
    // A line on either side of each worker going, so a stop that hangs in one of them shows which.
    revere::scope_end devices_freed(stopped_cleanly, []() { R_LOG_INFO("Devices freed; freeing the discovery agent..."); });
    r_disco::r_devices devices(r_fs::platform_path(top_dir));
    revere::scope_end keeper_freed(stopped_cleanly, []() { R_LOG_INFO("Stream keeper freed; freeing devices..."); });
    r_vss::r_stream_keeper streamKeeper(devices, agent, r_fs::platform_path(top_dir));
    revere::scope_end freeing_keeper(stopped_cleanly, []() { R_LOG_INFO("Freeing the stream keeper..."); });

    // The web API's port is taken, nearly always by another Revere the
    // single-instance check didn't see. Nothing can reach this one, and two
    // recorders on one set of files is worse than none: leave. Nothing is
    // started yet, so this is a clean stop.
    if(!streamKeeper.local_api_listening())
    {
        R_LOG_ERROR("Could not listen on the web API port; another Revere is probably running. Exiting.");
#ifdef IS_WINDOWS
        if(!r_args::check_argument(args, "--headless"))
            MessageBoxW(NULL, L"Revere could not open its local port (8088). Another copy of Revere is probably already running.", L"Revere", MB_OK | MB_ICONERROR);
#else
        fprintf(stderr, "Revere could not open its local port (8088). Another copy of Revere is probably already running.\n");
#endif
        stopped_cleanly = true;
        return 1;
    }
    streamKeeper.set_system_plugin_api_result_cb([&cfg_state](const std::string& name, const std::string& json) {
        if(name == "camera_answers")
        {
            try
            {
                auto j = nlohmann::json::parse(json);
                for(auto& [camera_id, answers_j] : j.items())
                {
                    std::map<int, std::string> answers;
                    for(auto& [num_str, answer] : answers_j.items())
                        answers[std::stoi(num_str)] = answer.get<std::string>();
                    cfg_state.set_camera_answers(camera_id, answers);
                }
            }
            catch(const std::exception& e)
            {
                R_LOG_ERROR("api_result \"camera_answers\" parse error: %s", e.what());
            }
        }
    });

    streamKeeper.set_motion_tuning_fn([&cfg_state](const std::string& camera_id) -> r_vss::r_motion_tuning {
        auto size = cfg_state.get_camera_answer(camera_id, 34);
        if(!size.has_value())
            return {};
        if(*size == "close")
            return {0.010, 25.0};
        if(*size == "distant" || *size == "mixed")
            return {0.001, 6.0};
        return {};  // "Medium" or unrecognized → defaults
    });

    if(sim_mttf_seconds > 0)
    {
        R_LOG_WARNING("*** SIMULATED FAILURE MODE: streams will die randomly near every %u seconds ***", sim_mttf_seconds);
        streamKeeper.set_sim_mttf_seconds(sim_mttf_seconds);
    }

    agent.set_stream_change_cb(bind(&r_disco::r_devices::insert_or_update_devices, &devices, placeholders::_1));
    // A found camera dropped to make room is one discovery must report again if it still answers.
    devices.set_discovered_dropped_cb(bind(&r_disco::r_agent::discovered_camera_dropped, &agent, placeholders::_1));
    agent.set_credential_cb(bind(&r_disco::r_devices::get_credentials, &devices, placeholders::_1));
    agent.set_is_recording_cb(bind(&r_vss::r_stream_keeper::is_recording, &streamKeeper, placeholders::_1));
    agent.set_receiving_video_cb(bind(&r_vss::r_stream_keeper::receiving_video_now, &streamKeeper, placeholders::_1));

    // Background re-interrogation pipeline: when ONVIF discovery sees an
    // assigned camera move (new IP after a router reboot etc.), r_agent uses
    // these to refresh the stored rtsp_url silently, or to raise a per-camera
    // alert when the change is too significant to auto-apply (codec/profile
    // changed) and the user needs to remove + re-add the camera.
    agent.set_camera_lookup_cb(bind(&r_disco::r_devices::get_camera_by_id, &devices, placeholders::_1));
    agent.set_save_camera_cb(bind(&r_disco::r_devices::save_camera, &devices, placeholders::_1));
    agent.set_camera_alert_cb([&devices](const std::string& id, const std::string& msg){
        if(msg.empty())
            devices.clear_camera_alert(id);
        else
            devices.set_camera_alert(id, msg);
    });
    // A different device answers at an assigned camera's address (see r_disco/r_address_check.h): the camera is held,
    // and the stream keeper stops its recording. Kept on r_devices for the stream keeper, the UI and /cameras.
    agent.set_address_check_cb([&devices](const std::string& id, const r_utils::r_nullable<r_disco::r_address_check>& check){
        if(check.is_null())
            devices.clear_address_check(id);
        else
            devices.set_address_check(id, check.value());
    });
    // An assigned camera found at a new address (see r_disco/r_camera_move.h):
    // held until it can be followed, or followed. Kept on r_devices for the
    // UI and for /cameras (the cloud plugin reads it there).
    agent.set_camera_move_cb([&devices](const std::string& id, const r_utils::r_nullable<r_disco::r_camera_move>& move){
        if(move.is_null())
            devices.clear_camera_move(id);
        else
            devices.set_camera_move(id, move.value());
    });
    // Lets the ONVIF provider unicast-probe assigned cameras (and sweep the
    // subnet) to relocate any that changed IP and don't answer multicast Probe.
    agent.set_assigned_cameras_cb(bind(&r_disco::r_devices::get_assigned_cameras_cached, &devices));

    // Note: streamKeeper, devices, and agent will be started after log callback is registered

    // Headless mode: run the recording/discovery/web core with no GUI and block
    // until told to stop. Everything the web UI drives — camera setup/recording,
    // the REST API and bundled web UI on :8088 — works without the desktop
    // window. This is the entry point for running Revere as a Linux/macOS daemon.
    // The Plugins page's "Restart now": the window restarts itself; a headless run only where a service manager
    // starts it again (systemd sets INVOCATION_ID for a service; Windows has no such restart here).
#ifdef IS_WINDOWS
    streamKeeper.set_can_restart(!r_args::check_argument(args, "--headless"));
#else
    streamKeeper.set_can_restart(!r_args::check_argument(args, "--headless") || getenv("INVOCATION_ID") != nullptr);
#endif
    if(r_args::check_argument(args, "--headless"))
    {
        R_LOG_INFO("========================================");
        R_LOG_INFO("Revere Video Surveillance System (headless)");
        R_LOG_INFO("========================================");

        r_shutdown_signal::arm("RevereHeadlessStop");   // arm before starting worker threads

        // Cameras held for a different device at their address stay held across a restart: before the keeper connects.
        agent.restore_address_holds();
        streamKeeper.start();
        devices.start();
        agent.start();

        R_LOG_INFO("Revere running headless. Web UI: http://localhost:8088/");
#ifdef IS_LINUX
        // Run by hand, nothing else would show: the log goes to the system log (to a file in a Snap or a Flatpak).
        _say_in_terminal(std::string("Revere is running headless. Its web UI is on this machine: http://localhost:8088/\n") +
                         ((getenv("SNAP") || getenv("FLATPAK_ID"))
                              ? "Its log is in " + revere::sub_dir("logs") + "\n"
                              : std::string("Its log goes to the system log (with systemd: journalctl -t revere -f)\n")) +
                         "Ctrl+C stops it.");
#endif

        // A plugin's action asked for from the web is run by one thread of our own, as the window's loop does
        // with a window: system_plugin_action is never called from the web's threads.
        std::atomic<bool> actions_stop {false};
        std::thread actions_thread([&]{
            while(!actions_stop)
            {
                streamKeeper.run_queued_system_plugin_actions();
                // "Restart now" from the web UI: exit the way a stop does, and the service manager (systemd's
                // Restart=always) starts it again.
                if(streamKeeper.take_restart_request())
                {
#ifdef IS_WINDOWS
                    R_LOG_WARNING("A restart was asked for; a headless Revere on Windows can't restart itself. Restart it from its service.");
#else
                    R_LOG_INFO("Stopping for the restart the Plugins page asked for");
                    kill(getpid(), SIGTERM);
#endif
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
            }
        });

        r_shutdown_signal::wait();

        // This join waits for an action in progress. A plugin whose system_plugin_action never returns would stop the
        // shutdown here, before the stuck-teardown check below can end the process.
        actions_stop = true;
        actions_thread.join();

        R_LOG_INFO("Stopping...");
        if(!streamKeeper.stop())
            exit_with_stuck_teardown();
        R_LOG_INFO("Stopping discovery agent...");
        agent.stop();
        R_LOG_INFO("Discovery agent stopped");
        // devices.stop() runs from its destructor after streamKeeper is gone, and GStreamer is shut down after both
        // (last_steps).
        stopped_cleanly = true;
        return 0;
    }

#ifdef IS_WINDOWS
    // Per-monitor DPI aware (v2) rather than stretched by Windows, with SDL's window, mouse and display coordinates in
    // points: the ImGui renderer draws them at the monitor's pixels, and the fonts are made at its scale
    // (_display_scale), so text is sharp at any display scale and stays so on a monitor with another one. Set before
    // SDL_Init, which declares the process's awareness.
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
    SDL_SetHint(SDL_HINT_WINDOWS_DPI_SCALING, "1");
#endif

    // Setup SDL2
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_TIMER) != 0)
    {
        R_LOG_ERROR("Unable to initialize SDL: %s", SDL_GetError());
        return 1;
    }

    // Allow display sleep - SDL2 prevents it by default
    SDL_EnableScreenSaver();

    // Create window with SDL2
    // If starting minimized, create window hidden to avoid showing it briefly
    Uint32 window_flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI;
    if (maybe_start_minimized)
    {
        window_flags |= SDL_WINDOW_HIDDEN;
        R_LOG_INFO("Creating window with SDL_WINDOW_HIDDEN flag");
    }

    SDL_Window* window = SDL_CreateWindow(
        "Revere",
        SDL_WINDOWPOS_CENTERED,
        SDL_WINDOWPOS_CENTERED,
        960, 540,
        window_flags
    );

    if (window == nullptr)
    {
        R_LOG_ERROR("Unable to create SDL window: %s", SDL_GetError());
        SDL_Quit();
        return 1;
    }

    // A monitor going away makes RandR requests fail; without this Xlib ends the app on the first one.
    revere::install_x11_error_handler(window);

#ifdef IS_WINDOWS
    // Make the native title bar dark so it matches the app's theme instead of
    // clashing with a bright OS title bar. DWMWA_USE_IMMERSIVE_DARK_MODE is 20
    // on Windows 10 2004+/11; some older 10 builds used 19 — try both.
    {
        SDL_SysWMinfo wmInfo;
        SDL_VERSION(&wmInfo.version);
        if (SDL_GetWindowWMInfo(window, &wmInfo))
        {
            HWND hwnd = wmInfo.info.win.window;
            BOOL dark = TRUE;
            if (FAILED(DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark))))
                DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
        }
    }
#endif

    SDL_Renderer* renderer = _create_renderer(window);

    if (renderer == nullptr)
    {
        R_LOG_ERROR("Unable to create SDL renderer: %s", SDL_GetError());
        SDL_DestroyWindow(window);
        SDL_Quit();
        return 1;
    }

    // Store global renderer pointer for texture operations
    g_renderer = renderer;

#ifdef IS_MACOS
    // On macOS with high DPI displays, set logical size to match window size
    // This ensures SDL handles the 2x scaling properly for Retina displays
    int window_w, window_h;
    SDL_GetWindowSize(window, &window_w, &window_h);
    SDL_RenderSetLogicalSize(renderer, window_w, window_h);
    R_LOG_INFO("Set SDL logical size to %dx%d for Retina display support", window_w, window_h);
#endif

    // Where it was last time, else the adaptive size based on monitor resolution
    bool maximize_when_shown = _place_window(window, cfg_state);
    if(maximize_when_shown && !maybe_start_minimized)
    {
        SDL_MaximizeWindow(window);
        maximize_when_shown = false;
    }

#ifdef IS_MACOS
    {
        auto vision_app = find_vision_app(r_fs::working_directory());
        if(vision_app.empty())
            R_LOG_ERROR("vision: no runnable vision.app next to revere.app or in /Applications; View and Launch Vision won't work");
        else
            R_LOG_INFO("vision: %s", vision_app.c_str());
    }
#else
    string vision_cmd = string("vision") + r_platform::exe_suffix();

    r_process vision_process(vision_cmd, true); // Use detached process
#endif

#if !defined(IS_MACOS)
    _set_window_icon(window);
#endif

    std::atomic<bool> close_requested{false};
    bool user_close_handled = false;

    R_LOG_INFO("wd=%s\n",r_fs::working_directory().c_str());

    auto icon_path = _get_icon_path();

    R_LOG_INFO("icon_path=%s\n",icon_path.c_str());

    // No tray icon is not a reason to end Revere (the constructor throws when the
    // desktop has nowhere to put one). Without it the window is the only way back
    // in, so it is never hidden: closing it quits, and Minimize minimizes.
    std::unique_ptr<Tray::Tray> tray;
    try
    {
        tray = std::make_unique<Tray::Tray>("Revere", icon_path);
    }
    catch(const std::exception& e)
    {
        R_LOG_ERROR("No system tray icon: %s. Closing the window will quit Revere.", e.what());
    }
    if(tray)
    {
        tray->setTooltip("Revere video surveillance");
        tray->addEntry(Tray::Button("Show", [&]{
            SDL_ShowWindow(window);
            SDL_RaiseWindow(window);
        }));
        tray->addEntry(Tray::Button("Hide", [&]{
            SDL_HideWindow(window);
        }));
        tray->addEntry(Tray::Button("Launch Vision", [&]{
#ifdef IS_MACOS
            _launch_vision({});
#else
            if(!vision_process.running())
                vision_process.start();
#endif
        }));
        tray->addEntry(Tray::Button("Open local web UI", [&]{
            // Called from the tray's own callback, which an exception can't unwind through.
            try { revere::open_url_in_browser("http://localhost:8088"); }
            catch(const std::exception& e) { R_LOG_ERROR("Could not open the web UI: %s", e.what()); }
        }));
        tray->addEntry(Tray::Separator());
        tray->addEntry(Tray::Button("Exit", [&]{
            close_requested = true;
        }));
    }

    // Configure Dear ImGui (context already created earlier)
    ImGuiIO& io = ImGui::GetIO(); (void)io;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    // ImGui sets the OS cursor (hand on links and switches, resize arrows on
    // the splitters). This app used to set ImGuiConfigFlags_NoMouseCursorChange,
    // with no recorded reason; the vision app still does.

    // Setup Dear ImGui style
    r_ui_utils::apply_revere_style(ImGui::GetStyle());

    // Setup Platform/Renderer backends for SDL2
    ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer_Init(renderer);

    // Font sizes in points. macOS and Windows (DPI aware, so its points are the display's, as a Mac's are) share
    // them; Linux, which isn't DPI aware, keeps the larger ones.
#if defined(IS_MACOS) || defined(IS_WINDOWS)
    const float FONT_SIZE_24 = 18.0f;
    const float FONT_SIZE_22 = 16.0f;
    const float FONT_SIZE_20 = 15.0f;
    const float FONT_SIZE_18 = 14.0f;
    const float FONT_SIZE_14 = 15.0f;
#else
    const float FONT_SIZE_24 = 24.0f;
    const float FONT_SIZE_22 = 22.0f;
    const float FONT_SIZE_20 = 20.0f;
    const float FONT_SIZE_18 = 18.0f;
    const float FONT_SIZE_14 = 16.0f;
#endif

    // The fonts, made for the display's scale (1 but on Windows): again when the window reaches a monitor with
    // another scale (see the frame loop).
    auto load_ui_fonts = [&](float scale) {
        io.Fonts->Clear();
        r_ui_utils::fonts.clear();
        for(float size : {FONT_SIZE_24, FONT_SIZE_22, FONT_SIZE_20, FONT_SIZE_18, FONT_SIZE_14})
            r_ui_utils::load_fonts(io, size, scale, r_ui_utils::fonts);
        r_ui_utils::build_fonts(io, scale);
        io.FontDefault = r_ui_utils::fonts[r_string_utils::float_to_s(FONT_SIZE_24, 2)].inter_tight_regular;
    };
    float font_scale = _display_scale(window, renderer, 1.0f);
    R_LOG_INFO("Display scale %.2f", font_scale);
    load_ui_fonts(font_scale);

    // Generate font key strings for the loaded sizes
    auto FONT_KEY_24 = r_string_utils::float_to_s(FONT_SIZE_24, 2);
    auto FONT_KEY_22 = r_string_utils::float_to_s(FONT_SIZE_22, 2);
    auto FONT_KEY_20 = r_string_utils::float_to_s(FONT_SIZE_20, 2);
    auto FONT_KEY_18 = r_string_utils::float_to_s(FONT_SIZE_18, 2);
    auto FONT_KEY_14 = r_string_utils::float_to_s(FONT_SIZE_14, 2);

    ImVec4 clear_color = r_ui_utils::theme::surface_page;

    revere_ui_state ui_state;

    // Log startup banner
    R_LOG_INFO("========================================");
    R_LOG_INFO("Revere Video Surveillance System");
    R_LOG_INFO("Starting up...");
    R_LOG_INFO("========================================");

    // Benchmark disk write speed before starting recording services
    auto video_path = revere::sub_dir("video");
    uint64_t disk_bytes_per_second = r_vss::benchmark_disk_write_speed(video_path);

    // Start background services
    // Cameras held for a different device at their address stay held across a restart: before the keeper connects.
    agent.restore_address_holds();
    streamKeeper.start();
    devices.start();
    agent.start();

    r_ui_utils::texture_loader tl;
    tl.set_renderer(renderer);  // Set the SDL renderer for texture operations
    revere::assignment_state as;
    revere::rtsp_source_camera_config rscc;
    r_ui_utils::wizard camera_setup_wizard;
    configure_camera_setup_wizard(as, rscc, camera_setup_wizard, tl, agent, devices, streamKeeper, ui_state);

    // The camera pane's stats tiles: read for the selected camera off the UI
    // thread, at most every 5 s. Declared after devices
    // and the stream keeper, so it's destroyed (waiting for a read in
    // progress) before them.
    r_vss::camera_stats_cache camera_stats([&devices, top_dir](const r_disco::r_camera& camera) {
        auto now = chrono::system_clock::now();
        return r_vss::gather_camera_stats(top_dir, devices, camera, now, r_vss::local_day_start(now));
    });
    ui_state.camera_stats = &camera_stats;

    _update_list_ui(ui_state, devices, streamKeeper);

    // Initialize cached system plugins list
    ui_state.loaded_system_plugins = streamKeeper.get_loaded_system_plugins();

    // Auto-select first camera in Recording list if any exist
    if(ui_state.recording_items.size() > 0)
    {
        ui_state.recording_selected_item = 0;
    }

    auto last_ui_update_ts = chrono::steady_clock::now();
    bool force_ui_update = false;

    // The camera lists come from r_devices' caches, which its thread fills
    // just after start(), so the first _update_list_ui() above usually sees
    // them empty. Redraw the moment the first fill lands, and refresh every
    // 500 ms for a while after launch so stream status appears quickly too.
    const auto launch_ts = chrono::steady_clock::now();
    bool cameras_loaded = devices.cache_generation() > 0;


    bool window_visible = !maybe_start_minimized;  // Start hidden if minimized flag is set
    bool need_render = true;  // Render at least once on startup
    // Whether the window could be seen on the last pass, and what the frame on it was: nothing is built or drawn while
    // it can't be seen, and a frame the same as the one on the window is not drawn again.
    bool was_drawable = false;
    revere::frame_skipper frame_skipper;

    // The main window's list, detail pane and log. Each action does what the
    // matching button on the old camera cards did.
    revere::main_window_state main_window_state;
    if(!cfg_state.load_problem().empty())
        main_window_state.show_toast(cfg_state.load_problem(), "config_load_problem", 30.0);
    if(!tray)
        main_window_state.show_toast("Revere couldn't add its system tray icon, so it can't run in the background: closing this window quits Revere and stops recording.", std::string(), 30.0);
    // Sections the user closed stay closed across runs; the default is open.
    main_window_state.recording_open = cfg_state.get_section_open("recording", main_window_state.recording_open);
    main_window_state.discovered_open = cfg_state.get_section_open("discovered", main_window_state.discovered_open);
    main_window_state.plugins_open = cfg_state.get_section_open("plugins", main_window_state.plugins_open);
    // Records a section only when it's opened or closed, so one that's never
    // been touched keeps following the default.
    auto record_section = [&](const char* key, bool open, bool& last) {
        if(open != last)
        {
            cfg_state.set_section_open(key, open);
            last = open;
        }
    };
    bool last_recording_open = main_window_state.recording_open;
    bool last_discovered_open = main_window_state.discovered_open;
    bool last_plugins_open = main_window_state.plugins_open;
    revere::main_window_fonts main_window_fonts {FONT_KEY_24, FONT_KEY_22, FONT_KEY_18};
    bool tray_notice_pending = false;
    revere::g_dialog_fonts = main_window_fonts;
    revere::main_window_actions main_window_actions;
    main_window_actions.select_recording = [&](int i){
        ui_state.recording_selected_item = i;
        ui_state.discovered_selected_item = -1;
        force_ui_update = true;
    };
    main_window_actions.select_discovered = [&](int i){
        ui_state.reset_selection();
        ui_state.discovered_selected_item = i;
        ui_state.recording_selected_item = -1;
        force_ui_update = true;
    };
    main_window_actions.select_plugin = [&](){
        ui_state.reset_selection();
    };
    // A plugin's settings changed in its pane: from this recorder, so its recorder-only settings may be changed.
    main_window_actions.change_plugin_setup = [&](const std::string& name, const std::string& change){
        return streamKeeper.change_system_plugin_setup(name, change);
    };
    main_window_actions.record = [&](int i){
        ui_state.discovered_selected_item = i;
        ui_state.recording_selected_item = -1;
        force_ui_update = true;

        as.camera_id = ui_state.discovered_items[i].camera_id;
        as.camera = devices.get_camera_by_id(as.camera_id);
        if(as.camera.is_null())
            return;
        auto& cam = as.camera.value();
        as.ipv4 = cam.ipv4.is_null() ? "" : cam.ipv4.value();
        as.rtsp_transport = (!cam.rtsp_transport.is_null() && cam.rtsp_transport.value() == "UDP") ? "UDP" : "TCP";
        as.wizard_step = 1;
        as.wizard_total_steps = 9;
        as.sub_can_ask = false;
        as.use_substream = false;
        as.sub_found = r_disco::r_camera();
        as.sub_line.clear();

        // A manually-added RTSP camera has a stream URL but no
        // ONVIF address — skip the credentials/profile/ONVIF
        // steps and probe the RTSP URL directly, reusing the
        // credentials captured in the Add dialog.
        if(cam.xaddrs.is_null() && !cam.rtsp_url.is_null())
        {
            as.rtsp_username = cam.rtsp_username;
            as.rtsp_password = cam.rtsp_password;
            as.selected_profile_token = "";
            camera_setup_wizard.next("interrogate_rtsp_source");
        }
        else
        {
            camera_setup_wizard.next("camera_credentials");
        }
    };
    main_window_actions.forget = [&](int i){
        auto camera_id = ui_state.discovered_items[i].camera_id;
        auto camera = devices.get_camera_by_id(camera_id);
        if(!camera.is_null())
        {
            devices.remove_camera(camera.value());
            agent.forget(camera_id);
            ui_state.reset_selection();
            force_ui_update = true;
        }
    };
    main_window_actions.stop = [&](int i){
        auto maybe_c = devices.get_camera_by_id(ui_state.recording_items[i].camera_id);
        if(maybe_c.is_null())
            return;
        auto c = maybe_c.value();
        ui_state.camera_to_stop_id = c.id;
        ui_state.camera_to_stop_name = c.friendly_name.is_null() ? (c.camera_name.is_null() ? c.id : c.camera_name.value()) : c.friendly_name.value();
        camera_setup_wizard.next("stop_camera_modal");
    };
    main_window_actions.start = [&](int i){
        const auto camera_id = ui_state.recording_items[i].camera_id;
        if(devices.set_camera_stopped(camera_id, false, "desktop"))
        {
            R_LOG_INFO("Camera %s started from the desktop app", camera_id.c_str());
            _show_stop_now(ui_state, devices, streamKeeper, camera_id, false);
        }
    };
    main_window_actions.remove = [&](int i){
        // Set up the UI state for the remove dialog
        ui_state.recording_selected_item = i;
        ui_state.discovered_selected_item = -1;
        force_ui_update = true;

        auto maybe_c = devices.get_camera_by_id(ui_state.recording_items[i].camera_id);
        if(!maybe_c.is_null())
        {
            auto c = maybe_c.value();
            // Store camera name for display in the dialog
            ui_state.camera_to_remove_name = c.friendly_name.is_null() ?
                c.camera_name.value() : c.friendly_name.value();
            // Reset the delete files checkbox to false (unchecked by default)
            ui_state.delete_camera_files = false;
            // Show the removal confirmation dialog
            camera_setup_wizard.next("remove_camera_modal");
        }
    };
    // The camera's properties, edited in its pane (see camera_properties_pane.h) while main_window_state.properties_open.
    revere::camera_properties_session properties_session;
    // The Reboot section's view of the camera's reboot state, read every 2 s while the pane shows. Asks the camera nothing.
    std::chrono::steady_clock::time_point reboot_view_read;
    auto read_reboot_view = [&](const std::string& camera_id){
        reboot_view_read = std::chrono::steady_clock::now();
        auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        return revere::reboot_view_of(streamKeeper.camera_reboot_state(camera_id), now_ms);
    };
    // A change to a camera's auto-reboot, as POST /reboot takes it.
    auto reboot_request = [&](const std::string& body){
        auto reply = streamKeeper.camera_reboot_request(body);
        if(reply.status != 200)
            R_LOG_ERROR("Auto-reboot not changed: %s", reply.body.dump().c_str());
    };
    // Leaves the properties without saving: what they were opened from is gone.
    auto close_properties = [&](){
        ui_state.do_motion_detection = false;
        ui_state.do_motion_pruning = false;
        ui_state.min_continuous_recording_hours = "24";
        main_window_state.properties_open = false;
    };
    main_window_actions.draw_properties = [&](){
        auto& streams = as.streams;
        auto camera_id = ui_state.selected_camera_id();
        if(camera_id.is_null() || camera_id.value() != properties_session.camera_id)
        {
            // The selection moved on without leaving through the list (the camera went away).
            close_properties();
            return;
        }
        if(std::chrono::steady_clock::now() - reboot_view_read >= std::chrono::seconds(2))
            properties_session.reboot = read_reboot_view(camera_id.value());
        // The Doorbell section's view of its presses and email setup, read every 2 s while it shows; its login once.
        auto read_door_view = [&](bool now){
            if(!ui_state.is_doorbell)
                return;
            auto t = std::chrono::steady_clock::now();
            if(!now && ui_state.door_view.loaded && t - ui_state.door_view_read < std::chrono::seconds(2))
                return;
            ui_state.door_view_read = t;
            auto& v = ui_state.door_view;
            v.loaded = true;
            auto presses = streamKeeper.doorbell_presses(camera_id.value());
            if(!presses.is_null())
            {
                const auto& p = presses.value();
                v.saved_source = p.press_source;
                v.suggest_onvif = p.suggest_onvif;
                v.last_email_ms = p.last_email_ms.is_null() ? 0 : p.last_email_ms.value();
                v.test_any = p.test.any;
                v.test_open = p.test.open;
                v.test_ends_ms = p.test.ends_ms;
                v.test_sources.clear();
                for(auto& src : p.test.sources)
                    v.test_sources.push_back({src.source, src.seen, src.seen ? src.arrived_ms - src.press_ms : 0});
                v.test_other_mail = p.test.other_mail;
                v.clock_known = !p.clock_offset_ms.is_null();
                v.clock_offset_ms = v.clock_known ? p.clock_offset_ms.value() : 0;
            }
            auto mail = streamKeeper.doorbell_mail_setup(camera_id.value(), !v.has_login);
            v.has_mail = !mail.is_null();
            if(v.has_mail)
            {
                const auto& m = mail.value();
                v.server = m.setup.server;
                v.port = m.setup.port;
                v.sender = m.setup.sender;
                if(!v.has_login)
                {
                    v.password = m.setup.password;
                    v.has_login = true;
                }
                v.recipient = m.setup.recipient;
                v.listening = m.listening;
                v.other_mail = m.counts.other_mail;
                v.bad_logins = m.counts.bad_logins;
                v.locked_for_ms = m.locked_for_ms;
                v.last_error = m.counts.last_error;
            }
        };
        read_door_view(false);
        auto press_test = [&](){
            streamKeeper.start_doorbell_press_test(camera_id.value(), false);
            read_door_view(true);
        };
        // "New password", confirmed: a new email password, shown at once.
        auto new_password = [&](){
            auto made = streamKeeper.new_doorbell_mail_login(camera_id.value());
            if(made.is_null())
                return;
            auto& v = ui_state.door_view;
            v.password = made.value().setup.password;
            v.sender = made.value().setup.sender;
            v.has_login = true;
            v.reveal = true;
            read_door_view(true);
        };

        string record_path;
        bool can_sync_time = false;
        {
            auto camera_opt = devices.get_camera_by_id(camera_id.value());
            if(!camera_opt.is_null())
            {
                const auto& c = camera_opt.value();
                if(!c.record_file_path.is_null())
                    record_path = _get_storage_path(c.record_file_path.value());
                can_sync_time = !c.ipv4.is_null() && !c.xaddrs.is_null();
            }
        }

        auto move_storage = [&](){
            // Move Storage button
            auto cid = ui_state.selected_camera_id();
            if(!cid.is_null())
            {
                auto maybe_camera = devices.get_camera_by_id(cid.value());
                if(!maybe_camera.is_null())
                {
                    auto& c = maybe_camera.value();
                    s_storage_op.camera_id = c.id;
                    s_storage_op.camera_name = c.friendly_name.is_null() ? c.camera_name.value() : c.friendly_name.value();
                    s_storage_op.new_dir.clear();
                    s_storage_op.running = false;
                    s_storage_op.done = false;
                    s_storage_op.error = false;
                    s_storage_op.progress = 0.f;
                    s_storage_op.start_fresh = false;
                    s_storage_op.delete_confirmed = false;
                }
            }
            camera_setup_wizard.next("move_storage_modal");
        };

        auto change_retention = [&](){
            // Change Retention button
            auto cid = ui_state.selected_camera_id();
            if(!cid.is_null())
            {
                auto maybe_camera = devices.get_camera_by_id(cid.value());
                if(!maybe_camera.is_null())
                {
                    auto& c = maybe_camera.value();

                    // Live bitrate drives the new ring size (same source
                    // the recording list uses to show retention).
                    int64_t bps = 0;
                    for(auto& st : streamKeeper.fetch_stream_status())
                    {
                        if(st.camera.id == c.id) { bps = st.bytes_per_second; break; }
                    }

                    int64_t nb = c.n_record_file_blocks.is_null() ? 0 : c.n_record_file_blocks.value();
                    int64_t bs = c.record_file_block_size.is_null() ? 0 : c.record_file_block_size.value();
                    double cap_days = (bps > 0 && nb > 0 && bs > 0)
                        ? ((double)(nb * bs) / (double)bps / 86400.0) : 0.0;

                    s_storage_op.camera_id = c.id;
                    s_storage_op.camera_name = c.friendly_name.is_null() ? c.camera_name.value() : c.friendly_name.value();
                    s_storage_op.byte_rate = bps;
                    s_storage_op.motion_detection = !c.do_motion_detection.is_null() && c.do_motion_detection.value();
                    s_storage_op.retention_days = (cap_days > 0.0) ? cap_days : 1.0;
                    s_storage_op.new_num_blocks = nb;
                    s_storage_op.new_block_size = bs;
                    s_storage_op.running = false;
                    s_storage_op.done = false;
                    s_storage_op.error = false;
                    s_storage_op.progress = 0.f;
                    s_storage_op.delete_confirmed = false;
                    {
                        std::lock_guard<std::mutex> g(s_storage_op.mtx);
                        s_storage_op.status.clear();
                    }
                }
            }
            camera_setup_wizard.next("change_retention_modal");
        };

        auto streams_click = [&](const std::string& op, const std::string& token){
            // A click in the Streams section: Off, a smaller stream, or look again.
            auto cid = ui_state.selected_camera_id();
            if(cid.is_null())
                return;
            {
                std::lock_guard<std::mutex> g(streams.m);
                // A set up while another check runs is ignored below: nothing to remember.
                if(!(streams.working && op == "set_up"))
                    revere::streams_note_click(streams, op);
            }
            if(op == "undo")
                return;
            if(op == "analysis")
            {
                std::lock_guard<std::mutex> g(streams.m);
                streams.sub.sub_analysis.set_value(token == "1" ? 1 : 0);
                streams.changed = true;
                return;
            }
            if(op == "off")
            {
                std::lock_guard<std::mutex> g(streams.m);
                if(!streams.working)
                {
                    streams.sub.sub_mode.set_value("off");
                    streams.changed = true;
                }
                return;
            }
            auto maybe_camera = devices.get_camera_by_id(cid.value());
            if(maybe_camera.is_null())
                return;
            uint64_t gen = 0, attempt = 0;
            {
                std::lock_guard<std::mutex> g(streams.m);
                if(streams.working)
                    return;
                streams.working = true;
                gen = streams.generation;
                attempt = ++streams.attempt;
            }
            // Asking the camera and probing its streams takes seconds; off the UI thread.
            std::thread([&agent, &devices, &streams, camera = maybe_camera.value(), token, gen, attempt]() mutable {
                try
                {
                    auto creds = devices.get_credentials(camera.id);
                    std::pair<uint16_t, uint16_t> size {0, 0};
                    if(!camera.video_codec.is_null() && !camera.video_codec_parameters.is_null())
                        size = r_disco::main_picture_size(camera.video_codec.value(), camera.video_codec_parameters.value());
                    agent.find_camera_substream(camera, creds.first, creds.second, size.first, size.second, token);
                }
                catch(const std::exception& e)
                {
                    R_LOG_INFO("substream: not looked for: %s", e.what());
                    r_disco::substream_clear(camera, "couldn't ask the camera");
                }
                std::lock_guard<std::mutex> g(streams.m);
                if(streams.generation != gen || streams.attempt != attempt)
                    return;
                r_disco::substream_copy(camera, streams.sub);
                streams.changed = true;
                streams.working = false;
            }).detach();
        };

        auto sync_time = [&](){
            // Sync Camera Time button
            auto cid = ui_state.selected_camera_id();
            if(cid.is_null())
                return;
            auto maybe_camera = devices.get_camera_by_id(cid.value());
            if(maybe_camera.is_null() || maybe_camera.value().ipv4.is_null() || maybe_camera.value().xaddrs.is_null())
                return;
            auto camera = maybe_camera.value();
            int gen = ++s_sync_time.generation;

            // The wait first, so a worker that finishes at once isn't overwritten by it.
            camera_setup_wizard.next("sync_camera_time_wait");
            std::thread th([&agent, &streamKeeper, &camera_setup_wizard, camera, gen](){
                string title, message;
                try
                {
                    auto r = agent.sync_camera_time(
                        camera.ipv4.value(), camera.xaddrs.value(),
                        camera.rtsp_username, camera.rtsp_password,
                        camera.onvif_port, camera.onvif_protocol
                    );
                    // Its events subscription reads the new clock, for a doorbell's email ring times.
                    if(r.changed)
                        streamKeeper.camera_clock_set(camera.id);
                    title = "Camera time synced";
                    message = _describe_time_sync(r);
                }
                catch(const r_disco::r_ptz_error& e)
                {
                    R_LOG_ERROR("Sync camera time for %s failed (%s): %s", camera.id.c_str(), e.code().c_str(), e.what());
                    title = "Couldn't sync camera time";
                    if(e.code() == "unreachable")
                        message = "Revere couldn't reach the camera's ONVIF service. Check that the camera is on and has ONVIF turned on.";
                    else if(e.code() == "not_authorized")
                        message = "The camera wouldn't let Revere change its time. On most cameras that needs an administrator account; "
                                  "the account Revere uses for this camera may not be one.";
                    else
                        message = string("The camera didn't set its time.\n\n") + e.what();
                }
                catch(const std::exception& e)
                {
                    R_LOG_ERROR("Sync camera time for %s failed: %s", camera.id.c_str(), e.what());
                    title = "Couldn't sync camera time";
                    message = string("The camera didn't set its time.\n\n") + e.what();
                }

                if(gen != s_sync_time.generation.load())
                    return;  // the wait was cancelled
                {
                    std::lock_guard<std::mutex> g(s_sync_time.mtx);
                    s_sync_time.title = title;
                    s_sync_time.message = message;
                }
                camera_setup_wizard.next("sync_camera_time_result");
            });
            th.detach();
        };

        auto result = revere::camera_properties_pane(
            properties_session,
            ui_state.is_doorbell,
            ui_state.press_source,
            ui_state.door_view,
            ui_state.do_motion_detection,
            ui_state.do_motion_pruning,
            ui_state.min_continuous_recording_hours,
            ui_state.motion_tier,
            ui_state.motion_tier_status,
            ui_state.rtsp_transport,
            ui_state.rtsp_transport_status,
            ui_state.record_from,
            record_path,
            streams,
            can_sync_time,
            streams_click,
            sync_time,
            move_storage,
            change_retention,
            press_test,
            new_password
        );
        // Resume: auto-reboot off and on again, which ends a pause.
        if(properties_session.resume_reboot)
        {
            properties_session.resume_reboot = false;
            nlohmann::json off = {{"camera_id", camera_id.value()}, {"action", "set_auto"}, {"auto", false}};
            nlohmann::json on = {{"camera_id", camera_id.value()}, {"action", "set_auto"}, {"auto", true}};
            reboot_request(off.dump());
            reboot_request(on.dump());
            properties_session.reboot = read_reboot_view(camera_id.value());
        }
        if(result == revere::camera_properties_result::cancel)
            close_properties();
        else if(result == revere::camera_properties_result::save)
        {
            auto camera_id = ui_state.selected_camera_id();
            // Auto-reboot is saved apart from the camera: it doesn't restart its stream, so it alone closes the pane here.
            if(properties_session.reboot_dirty())
                reboot_request(revere::auto_reboot_body(camera_id.value(), properties_session.auto_reboot_now, properties_session.reboot_after,
                                                        properties_session.reboot_after_text));
            {
                bool streams_changed_now;
                {
                    std::lock_guard<std::mutex> g(streams.m);
                    streams_changed_now = streams.changed;
                }
                if(!properties_session.dirty(ui_state.is_doorbell, ui_state.do_motion_detection, ui_state.do_motion_pruning && ui_state.do_motion_detection,
                                             ui_state.motion_tier, ui_state.rtsp_transport, ui_state.record_from, streams_changed_now, ui_state.press_source))
                {
                    close_properties();
                    return;
                }
            }
            auto camera = devices.get_camera_by_id(camera_id.value()).value();

            string initial_md_file_name;
            if(!camera.motion_detection_file_path.is_null())
                initial_md_file_name = camera.motion_detection_file_path.value();

            string motion_file_name = initial_md_file_name;
            auto existing_path = _get_storage_path(motion_file_name);
            if(motion_file_name.empty() || !r_fs::file_exists(existing_path))
            {
                motion_file_name = camera.record_file_path.value();

                auto dot_pos = motion_file_name.find_last_of('.');

                motion_file_name = (dot_pos == string::npos)?motion_file_name+".mdb":motion_file_name.substr(0, dot_pos)+".mdb";

                auto motion_path = _get_storage_path(motion_file_name);

                _create_motion_files(motion_path);
            }

            camera.do_motion_detection.set_value(ui_state.do_motion_detection);
            camera.motion_detection_file_path.set_value(motion_file_name);
            camera.do_motion_pruning.set_value(ui_state.do_motion_pruning);
            camera.min_continuous_recording_hours.set_value(r_string_utils::s_to_int(ui_state.min_continuous_recording_hours));
            camera.motion_tier.set_value(ui_state.motion_tier);
            camera.rtsp_transport.set_value(ui_state.rtsp_transport);
            // The stream recorded: kept null (main) until the smaller one is chosen once, then kept as chosen.
            if(ui_state.record_from == "sub" || !camera.record_from.is_null())
                camera.record_from.set_value(ui_state.record_from == "sub" ? "sub" : "main");
            // Kept as a choice only once it differs from what the model suggests, or was chosen before.
            {
                const string kind = ui_state.is_doorbell ? "doorbell" : "camera";
                if(!camera.kind.is_null() || kind != r_disco::camera_kind(camera))
                    camera.kind.set_value(kind);
            }
            // A doorbell's press source, kept once it's chosen (onvif is what an unset one means).
            if(ui_state.is_doorbell && (!camera.press_source.is_null() || ui_state.press_source != "onvif"))
                camera.press_source.set_value(ui_state.press_source);
            {
                // The Streams section's choice, when it was changed.
                std::lock_guard<std::mutex> g(streams.m);
                if(streams.changed)
                    r_disco::substream_copy(streams.sub, camera);
            }
            devices.save_camera(camera);

            streamKeeper.bounce(camera_id.value());

            ui_state.do_motion_detection = false;
            ui_state.do_motion_pruning = false;
            ui_state.min_continuous_recording_hours = "24";

            main_window_state.properties_open = false;
        }
    };
    main_window_actions.properties = [&](int i){
        ui_state.recording_selected_item = i;
        ui_state.discovered_selected_item = -1;
        force_ui_update = true;

        // Go to camera properties modal
        auto camera = devices.get_camera_by_id(ui_state.selected_camera_id().value()).value();
        ui_state.is_doorbell = r_disco::camera_kind(camera) == "doorbell";
        ui_state.press_source = r_disco::camera_press_source(camera);
        ui_state.door_view = revere::doorbell_view();
        ui_state.record_from = r_disco::record_from_sub(camera) ? "sub" : "main";
        ui_state.do_motion_detection = camera.do_motion_detection.value();
        ui_state.do_motion_pruning = camera.do_motion_pruning.value();
        ui_state.min_continuous_recording_hours = r_string_utils::int_to_s(camera.min_continuous_recording_hours.value());
        ui_state.motion_tier = camera.motion_tier.is_null() ? string("auto") : camera.motion_tier.value();
        {
            auto ts = streamKeeper.motion_tier_status(camera.id);
            static const char* names[] = {"", "Revere's detection", "the camera's detection", "the camera's motion and Revere's objects"};
            ui_state.motion_tier_status = (ts.tier >= 1 && ts.tier <= 3)
                ? string("Using ") + names[ts.tier] + ": " + ts.reason + "."
                : string();
        }
        ui_state.rtsp_transport = (!camera.rtsp_transport.is_null() && camera.rtsp_transport.value() == "UDP") ? "UDP" : "TCP";
        ui_state.rtsp_transport_status.clear();
        for(const auto& st : streamKeeper.fetch_stream_status())
        {
            if(st.camera.id == camera.id && st.rtsp_transport_fallback)
                ui_state.rtsp_transport_status = "This camera wouldn't stream over TCP, so Revere is receiving it over UDP. "
                                                 "Choose UDP to keep it that way, or Save with TCP to try TCP again.";
        }
        {
            // Streams: the stream recorded and the substream now, then (in the background) the smaller streams the
            // camera offers.
            auto& streams = as.streams;
            uint64_t gen = 0;
            bool ask = false;
            {
                std::lock_guard<std::mutex> g(streams.m);
                gen = ++streams.generation;
                streams.onvif = !camera.xaddrs.is_null() && !camera.ipv4.is_null();
                ask = streams.onvif;
                streams.recording.clear();
                if(!camera.video_codec.is_null() && !camera.video_codec_parameters.is_null())
                {
                    auto size = r_disco::main_picture_size(camera.video_codec.value(), camera.video_codec_parameters.value());
                    streams.recording = _stream_title(camera.video_codec.value(), size.first, size.second);
                }
                streams.candidates.clear();
                streams.list_failed = false;
                streams.sub = r_disco::r_camera();
                r_disco::substream_copy(camera, streams.sub);
                streams.changed = false;
                streams.working = false;
                streams.set_up_for_record = false;
                streams.loading = ask;
            }
            if(ask)
            {
                std::thread([&agent, &devices, &streams, camera, gen](){
                    std::vector<revere::streams_state::candidate> list;
                    std::string main_title;
                    bool failed = false;
                    try
                    {
                        auto creds = devices.get_credentials(camera.id);
                        auto found = agent.list_substream_candidates(camera, creds.first, creds.second);
                        // The profile Revere recorded from, for when the camera record has no stream parameters to read.
                        main_title = _stream_title(found.main.encoding, found.main.width, found.main.height);
                        for(auto& c : found.candidates)
                            list.push_back({c.token, _stream_title(c.encoding, c.width, c.height)});
                    }
                    catch(const std::exception& e)
                    {
                        R_LOG_INFO("substream: couldn't list the camera's streams: %s", e.what());
                        failed = true;
                    }
                    std::lock_guard<std::mutex> g(streams.m);
                    if(streams.generation != gen)
                        return;
                    streams.candidates = list;
                    streams.list_failed = failed;
                    if(streams.recording.empty())
                        streams.recording = main_title;
                    streams.loading = false;
                }).detach();
            }
        }
        properties_session.begin(camera.id, ui_state.is_doorbell, ui_state.do_motion_detection, ui_state.do_motion_pruning && ui_state.do_motion_detection,
                                 ui_state.min_continuous_recording_hours, ui_state.motion_tier, ui_state.rtsp_transport, ui_state.record_from, ui_state.press_source);
        properties_session.begin_reboot(read_reboot_view(camera.id));
        main_window_state.properties_open = true;
    };
    // Selecting something else while the properties have unsaved changes asks first.
    std::function<void()> after_discard;
    main_window_actions.leave_properties = [&](std::function<void()> go){
        if(!main_window_state.properties_open)
        {
            go();
            return;
        }
        bool streams_changed;
        {
            std::lock_guard<std::mutex> g(as.streams.m);
            streams_changed = as.streams.changed;
        }
        if(!properties_session.dirty(ui_state.is_doorbell, ui_state.do_motion_detection, ui_state.do_motion_pruning && ui_state.do_motion_detection,
                                     ui_state.motion_tier, ui_state.rtsp_transport, ui_state.record_from, streams_changed, ui_state.press_source) &&
           !properties_session.reboot_dirty())
        {
            close_properties();
            go();
            return;
        }
        after_discard = std::move(go);
        camera_setup_wizard.next("discard_properties_modal");
    };
    camera_setup_wizard.add_step(
        "discard_properties_modal",
        [&](){
            ImGui::OpenPopup("Discard changes?");
            revere::discard_changes_modal(
                "Discard changes?",
                [&](){ after_discard = nullptr; camera_setup_wizard.cancel(); },
                [&](){
                    close_properties();
                    auto go = std::move(after_discard);
                    after_discard = nullptr;
                    camera_setup_wizard.cancel();
                    if(go)
                        go();
                }
            );
        }
    );
    main_window_actions.view = [&](int i){
        auto cid = ui_state.recording_items[i].camera_id;
        if(cid.empty())
            return;
#ifdef IS_MACOS
        if(!_launch_vision({"--camera", cid, "--overlay", "--revere-ip", "127.0.0.1"}))
        {
            as.error_message = VISION_NOT_FOUND;
            camera_setup_wizard.next("error_modal");
        }
#else
        _launch_detached(vision_cmd + " --camera " + cid + " --overlay --revere-ip 127.0.0.1");
#endif
    };
    // A held camera move: use the new address, or keep the current one. A
    // followed move's notice: seen. See r_disco/r_camera_move.h.
    main_window_actions.move_use = [&](int i){
        if(i >= 0 && i < (int)ui_state.recording_items.size())
            agent.confirm_camera_move(ui_state.recording_items[i].camera_id);
        force_ui_update = true;
    };
    main_window_actions.move_keep = [&](int i){
        if(i >= 0 && i < (int)ui_state.recording_items.size())
            agent.dismiss_camera_move(ui_state.recording_items[i].camera_id);
        force_ui_update = true;
    };
    // A camera held for a different device at its address: the person says it is theirs. The hold named is the one on
    // screen (the item's), so a device that took the address since is not vouched for: the agent says "changed".
    main_window_actions.address_confirm = [&](int i){
        if(i >= 0 && i < (int)ui_state.recording_items.size())
        {
            const auto& item = ui_state.recording_items[i];
            auto answer = agent.confirm_address_check(item.camera_id, item.address_since_ms);
            if(answer == r_disco::address_answer::changed)
                main_window_state.show_toast("A different device is at this camera's address now. Check it before you confirm.");
        }
        force_ui_update = true;
    };
    main_window_actions.move_ok = [&](int i){
        if(i >= 0 && i < (int)ui_state.recording_items.size())
            agent.clear_followed_move(ui_state.recording_items[i].camera_id);
        force_ui_update = true;
    };
    main_window_actions.repair = [&](int i){
        // "Repair" on a camera whose recording file is missing.
        ui_state.recording_selected_item = i;
        ui_state.discovered_selected_item = -1;
        force_ui_update = true;

        auto maybe_c = devices.get_camera_by_id(ui_state.recording_items[i].camera_id);
        if(maybe_c.is_null())
            return;
        auto c = maybe_c.value();
        s_storage_op.camera_id = c.id;
        s_storage_op.camera_name = c.friendly_name.is_null() ? c.camera_name.value() : c.friendly_name.value();
        s_storage_op.new_dir.clear();
        s_storage_op.start_fresh = true;
        s_storage_op.repair_mode = 0;
        s_storage_op.locate_path.clear();
        s_storage_op.missing_path = c.record_file_path.is_null() ? std::string() : _get_storage_path(c.record_file_path.value());
        s_storage_op.running = false;
        s_storage_op.done = false;
        s_storage_op.error = false;
        s_storage_op.progress = 0.f;
        {
            std::lock_guard<std::mutex> g(s_storage_op.mtx);
            s_storage_op.status.clear();
        }
        camera_setup_wizard.next("repair_storage_modal");
    };
    main_window_actions.set_plugin_enabled = [&](const std::string& name, bool enabled){
        streamKeeper.set_system_plugin_enabled(name, enabled);
    };
    main_window_actions.uninstall_plugin = [&](const std::string& name, const std::string& label){
        ui_state.plugin_to_uninstall = name;
        ui_state.plugin_to_uninstall_label = label;
        camera_setup_wizard.next("uninstall_plugin_modal");
    };
    main_window_actions.run_plugin_action = [&](const std::string& name, const std::string& action){
        // The Revere Cloud row revere adds itself (not the plugin's): update it from About Revere Cloud.
        if(action == "revere:open_plugins")
        {
            streamKeeper.plugin_store().open();
            camera_setup_wizard.next("plugin_store");
            return;
        }
        if(name == r_vss::REVERE_CLOUD_PLUGIN_NAME && action == "revere:install_cloud")
        {
            camera_setup_wizard.next("about_revere_cloud");
            return;
        }
        if(!streamKeeper.run_system_plugin_action(name, action))
            R_LOG_WARNING("Plugin %s has no action %s", name.c_str(), action.c_str());
    };
    main_window_actions.add_rtsp_camera = [&](){
        rscc.rtsp_transport = "TCP";
        camera_setup_wizard.next("configure_rtsp_source_camera");
    };
    main_window_actions.dismiss_notice = [](const std::string& id){
        _dismiss_notice(id);
    };
    main_window_actions.open_url = [](const std::string& url){
        try { revere::open_url_in_browser(url); }
        catch (const std::exception& e) { R_LOG_ERROR("Could not open %s: %s", url.c_str(), e.what()); }
    };
    // Moves and resizes are remembered a second after they stop, not on every event of a drag.
    const auto placement_debounce = chrono::seconds(1);
    bool placement_changed = false;
    auto placement_changed_at = chrono::steady_clock::now();
    // Whether this run asked to update Revere Cloud, and when the loop last looked.
    bool cloud_update_asked = false;
    auto cloud_update_checked_at = chrono::steady_clock::now();

    // Main loop
    while(!close_requested)
    {
        // Plugin actions asked for from the web run here, on the UI thread, as the panel's buttons do.
        streamKeeper.run_queued_system_plugin_actions();

        // Wait for events with timeout (event-driven rendering for low CPU usage)
        // Timeout allows periodic updates and tray pumping even when idle
        SDL_Event event;
        bool had_event = SDL_WaitEventTimeout(&event, 100);  // 100ms timeout

        // Always render on timeout to allow UI updates (tooltips, animations, etc.)
        if (!had_event)
            need_render = true;

        if (had_event)
        {
            need_render = true;
            do {
                ImGui_ImplSDL2_ProcessEvent(&event);
                if (event.type == SDL_QUIT)
                {
                    if (user_close_handled)
                    {
                        // User clicked X, the window close handler already showed the dialog.
                        user_close_handled = false;
                    }
                    else
                    {
                        // OS-initiated quit (system shutdown/restart). Actually quit.
                        close_requested = true;
                    }
                }
                if (event.type == SDL_WINDOWEVENT)
                {
                    if (event.window.event == SDL_WINDOWEVENT_CLOSE &&
                        event.window.windowID == SDL_GetWindowID(window))
                    {
                        if(tray)
                        {
                            user_close_handled = true;
                            ui_state.minimize_requested = true;
                        }
                        else
                            close_requested = true;     // nothing to bring a hidden window back
                    }
                    // What is on the window is not known after these: the next frame is drawn whatever it is.
                    if (event.window.event == SDL_WINDOWEVENT_SHOWN ||
                        event.window.event == SDL_WINDOWEVENT_EXPOSED ||
                        event.window.event == SDL_WINDOWEVENT_RESTORED ||
                        event.window.event == SDL_WINDOWEVENT_MAXIMIZED ||
                        event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
                        event.window.event == SDL_WINDOWEVENT_DISPLAY_CHANGED)
                        frame_skipper.invalidate();
                    if (event.window.event == SDL_WINDOWEVENT_SHOWN)
                    {
                        window_visible = true;
                        // Back from the tray: say where it was, until told not to.
                        if(tray_notice_pending)
                        {
                            tray_notice_pending = false;
                            main_window_state.show_toast("Revere kept recording while its window was closed. It runs in the system tray; to quit, use the tray icon's menu or Cameras > Exit.", "minimized_to_tray", 12.0);
                        }
                        if (maximize_when_shown)
                        {
                            maximize_when_shown = false;
                            SDL_MaximizeWindow(window);
                        }
                    }
                    if (event.window.event == SDL_WINDOWEVENT_MOVED ||
                        event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED ||
                        event.window.event == SDL_WINDOWEVENT_MAXIMIZED ||
                        event.window.event == SDL_WINDOWEVENT_RESTORED)
                    {
                        placement_changed = true;
                        placement_changed_at = chrono::steady_clock::now();
                    }
                    if (event.window.event == SDL_WINDOWEVENT_HIDDEN)
                        window_visible = false;
                    if (event.window.event == SDL_WINDOWEVENT_MINIMIZED)
                        window_visible = false;
                    if (event.window.event == SDL_WINDOWEVENT_RESTORED)
                    {
                        window_visible = true;
                        need_render = true;
                    }
                    if (event.window.event == SDL_WINDOWEVENT_EXPOSED)
                        need_render = true;
#ifdef IS_MACOS
                    // On macOS, update logical size when window is resized for proper Retina scaling
                    if (event.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
                    {
                        int new_w, new_h;
                        SDL_GetWindowSize(window, &new_w, &new_h);
                        SDL_RenderSetLogicalSize(renderer, new_w, new_h);
                    }
#endif
                }
                if (event.type == SDL_RENDER_TARGETS_RESET || event.type == SDL_RENDER_DEVICE_RESET)
                {
                    R_LOG_WARNING("Render device reset - recreating GPU resources");
                    frame_skipper.invalidate();
                    ImGui_ImplSDLRenderer_DestroyDeviceObjects();
                    ImGui_ImplSDLRenderer_CreateDeviceObjects();
                    force_ui_update = true;
                }
            } while (SDL_PollEvent(&event));
        }

        if(tray)
            tray->pump();

        // "Restart now" from the web UI's Plugins tab: the same restart.
        if(streamKeeper.take_restart_request())
        {
            ui_state.plugin_to_uninstall_label = "the removed plugins";
            ui_state.restart_requested = true;
        }

        // A plugin marked for uninstall: restart, and the new copy deletes it. The
        // window is wanted back, so not --start_minimized even if this one was.
        if(ui_state.restart_requested)
        {
            ui_state.restart_requested = false;
            std::string why;
            if(r_utils::r_restart::restart(false, {"--start_minimized"}, why))
            {
                R_LOG_INFO("Restarting Revere to uninstall %s", ui_state.plugin_to_uninstall.c_str());
                close_requested = true;
            }
            else
            {
                R_LOG_ERROR("Revere couldn't restart itself: %s", why.c_str());
                main_window_state.show_toast(ui_state.plugin_to_uninstall_label + " will be uninstalled the next time Revere starts. Revere couldn't restart itself: " + why, std::string(), 30.0);
            }
        }
        if(!ui_state.uninstall_error.empty())
        {
            main_window_state.show_toast(ui_state.uninstall_error, std::string(), 30.0);
            ui_state.uninstall_error.clear();
        }

        // Check for external shutdown signals (from --quit / installer)
        if(app_instance.quit_requested())
            close_requested = true;

        if(maybe_start_minimized)
        {
            maybe_start_minimized = false;
            if(tray)
            {
                SDL_HideWindow(window);
                window_visible = false;
            }
            else
            {
                // Created hidden for the tray; without one, minimized is as far out of the way as it can go.
                SDL_ShowWindow(window);
                SDL_MinimizeWindow(window);
                window_visible = true;
            }
        }

        if(placement_changed && chrono::steady_clock::now() - placement_changed_at >= placement_debounce)
        {
            placement_changed = false;
            _record_window_placement(window, cfg_state);
        }

        if(cfg_state.need_save())
            cfg_state.save();

        // Nothing to do while the window can't be seen (hidden to the tray, minimised, covered, on another desktop):
        // no UI is built or drawn, and the first frame after it can be seen again is drawn whatever it is.
        if(!window_visible || !_window_drawable(window))
        {
            was_drawable = false;
            continue;
        }
        if(!was_drawable)
        {
            was_drawable = true;
            frame_skipper.invalidate();
            force_ui_update = true;
            need_render = true;
        }

        auto now = chrono::steady_clock::now();

        // Never blocks: starts a stats read when one is due, and redraws when one lands.
        if(camera_stats.poll(ui_state.selected_recording_camera(), now))
            force_ui_update = true;

        // Check if periodic data update is needed
        if(!cameras_loaded && devices.cache_generation() > 0)
        {
            cameras_loaded = true;
            force_ui_update = true;
        }
        const auto refresh_interval = (now - launch_ts) < chrono::seconds(10) ? chrono::milliseconds(500) : chrono::milliseconds(5000);
        bool need_data_update = ((now - last_ui_update_ts) > refresh_interval) || force_ui_update;

        if(need_data_update)
        {
            last_ui_update_ts = now;
            force_ui_update = false;
            need_render = true;  // Data changed, need to render

            _update_list_ui(ui_state, devices, streamKeeper);

            // Update cached system plugins list (only every 5 seconds, not every frame)
            ui_state.loaded_system_plugins = streamKeeper.get_loaded_system_plugins();

            // Also update stream status for selected camera (only every 5 seconds, not every frame)
            auto maybe_camera_id = ui_state.selected_camera_id();
            if(!maybe_camera_id.is_null())
            {
                auto stream_status = streamKeeper.fetch_stream_status();

                for(const auto& status : stream_status)
                {
                    if(status.camera.id == maybe_camera_id.value())
                    {
                        ui_state.friendly_name = status.camera.friendly_name.value();
                        ui_state.ipv4 = status.camera.ipv4.value();
                        // With the credential, so the URL works as copied (e.g. into VLC), and at the path the camera is
                        // mounted at: a name's spaces are underscores there, so the raw name gave a 404.
                        ui_state.restream_url = r_vss::restream_url("127.0.0.1", 8554, ui_state.friendly_name,
                            r_vss::r_rtsp_auth::RTSP_USER, streamKeeper.rtsp_password());
                        ui_state.kbps = r_string_utils::format("%ld kbps", (status.bytes_per_second*8)/1024);
                        auto retention_days = ((double)streamKeeper.get_retention_hours(status.camera.id).count()) / 24.0;
                        ui_state.retention = _format_retention_days(status.camera, status.bytes_per_second, retention_days);
                    }
                }
            }
        }

        // Skip rendering if nothing changed
        if (!need_render)
            continue;

        need_render = false;  // Reset for next iteration

        // The window is on a monitor with another scale (moved, or the display's scale was changed): the fonts again,
        // sharp at it. The renderer makes their texture again in its NewFrame.
        {
            const float scale = _display_scale(window, renderer, font_scale);
            if(scale != font_scale)
            {
                R_LOG_INFO("Display scale %.2f, was %.2f", scale, font_scale);
                font_scale = scale;
                ImGui_ImplSDLRenderer_DestroyFontsTexture();
                load_ui_fonts(scale);
                frame_skipper.invalidate();
            }
        }

        // Start the Dear ImGui frame
        ImGui_ImplSDLRenderer_NewFrame();
        ImGui_ImplSDL2_NewFrame();
        ImGui::NewFrame();

        auto window_size = ImGui::GetIO().DisplaySize;
        auto window_width = (uint16_t)window_size.x;
        auto window_height = (uint16_t)window_size.y;

        ImGui::PushFont(r_ui_utils::fonts[FONT_KEY_24].inter_tight_regular);

        auto client_top = revere::main_menu(
            [&](){
                close_requested = true;
            },
            [&](){
                ui_state.minimize_requested = true;
            },
            [&](){
                camera_setup_wizard.next("configure_rtsp_source_camera");
            },
            [&](){
#ifdef IS_MACOS
                if(!_launch_vision({}))
                {
                    as.error_message = VISION_NOT_FOUND;
                    camera_setup_wizard.next("error_modal");
                }
#else
                if(!vision_process.running())
                    vision_process.start();
#endif
            },
            [&](){
                camera_setup_wizard.next("about_revere_cloud");
            },
            [&]() -> bool {
                // Get current startup state
                return r_startup::is_autostart_enabled("Revere");
            },
            [&](bool enabled){
                // Set startup state
                auto exe_path = r_fs::current_exe_path();
                bool success = r_startup::set_autostart(enabled, "Revere", exe_path, "--start_minimized");

                // Say what that means, only when enabling worked.
                if (enabled && success)
                    main_window_state.show_toast("Revere will start when you log in, minimized to the system tray.");
            },
            [&]() -> r_vss::r_keep_awake_settings {
                return streamKeeper.keep_awake().get_settings();
            },
            [&](const r_vss::r_keep_awake_settings& settings){
                streamKeeper.keep_awake().set_settings(settings);
            },
            [&](){
                revere::open_url_in_browser("http://localhost:8088");
            },
            [&](){
                camera_setup_wizard.next("set_system_password");
            },
            [&](){
                camera_setup_wizard.next("remote_access");
            },
            [&](){
                camera_setup_wizard.next("about_revere");
            },
            [&](){
                // The window was opened: the only thing that asks for the plugin list.
                streamKeeper.plugin_store().open();
                camera_setup_wizard.next("plugin_store");
            },
            streamKeeper.plugin_store().not_running().size()
        );
        revere::main_window_view_menu(main_window_state);
        revere::settings_pressure_menu([&]() { return streamKeeper.pressure_enabled(); },
                                       [&](bool on) { streamKeeper.set_pressure_enabled(on); });

        r_utils::r_nullable<std::string> main_status;

        // Check for queue overflow warnings and display in status bar
        auto overflow_flags = streamKeeper.get_current_overflow_flags();
        if(overflow_flags != r_vss::r_overflow_type::none)
        {
            std::string warning_msg = "WARNING: System under heavy load - ";
            if(r_vss::has_overflow(overflow_flags, r_vss::r_overflow_type::motion_detection))
                warning_msg += "Motion detection ";
            if(r_vss::has_overflow(overflow_flags, r_vss::r_overflow_type::live_restream))
                warning_msg += "Live restreaming ";
            warning_msg += "dropping frames (" + std::to_string(streamKeeper.get_total_dropped_frames()) + " total)";
            main_status.set_value(warning_msg);
        }
        else
        {
            // Said once the OS has refused, until it's held (retried each minute).
            auto keep_awake_problem = streamKeeper.keep_awake().get_status().problem;
            if(!keep_awake_problem.empty())
                main_status.set_value(string(revere::keep_awake_text::refused) + keep_awake_problem);
            else
                main_status.set_value(string("Revere running"));
        }

        if(!ui_state.open_plugin_settings.empty())
        {
            main_window_actions.select_plugin();
            revere::open_plugin_settings(main_window_state, ui_state.open_plugin_settings);
            ui_state.open_plugin_settings.clear();
        }
        std::vector<revere::plugin_view> plugin_views;
        for(const auto& plugin_name : ui_state.loaded_system_plugins)
        {
            revere::plugin_view pv;
            pv.name = plugin_name;
            pv.enabled = streamKeeper.is_system_plugin_enabled(plugin_name);
            pv.can_uninstall = streamKeeper.can_uninstall_system_plugin(plugin_name);
            revere::parse_plugin_status(streamKeeper.get_system_plugin_status(plugin_name), pv);
            pv.status_message = streamKeeper.get_system_plugin_status_message(plugin_name);
            // Its settings only while its pane shows them: they're read again each frame, as its status is.
            if(main_window_state.selected_plugin == plugin_name)
                pv.setup = streamKeeper.get_system_plugin_setup(plugin_name);
            plugin_views.push_back(std::move(pv));
        }

        // Revere Cloud when it's there but not loaded (built for an older Revere, or
        // tampered with), or being installed: a row of its own, whose button opens
        // About Revere Cloud to update it. Once an install loads it, it's listed
        // at once rather than at the next 5 second refresh.
        {
            auto cloud = streamKeeper.get_cloud_install_status();
            const bool listed = std::find(ui_state.loaded_system_plugins.begin(), ui_state.loaded_system_plugins.end(),
                                          r_vss::REVERE_CLOUD_PLUGIN_NAME) != ui_state.loaded_system_plugins.end();
            if(cloud.state == r_vss::r_cloud_state::installed && !listed)
                ui_state.loaded_system_plugins = streamKeeper.get_loaded_system_plugins();
            else if(!listed && (cloud.state == r_vss::r_cloud_state::needs_update ||
                                cloud.state == r_vss::r_cloud_state::failed_check ||
                                cloud.state == r_vss::r_cloud_state::installing))
            {
                revere::plugin_view pv;
                pv.name = r_vss::REVERE_CLOUD_PLUGIN_NAME;
                pv.display_name = "Revere Cloud";
                pv.has_status = true;
                pv.has_toggle = false;
                pv.can_uninstall = cloud.state != r_vss::r_cloud_state::installing &&
                                   streamKeeper.can_uninstall_system_plugin(pv.name);
                const std::string state = r_vss::cloud_state_name(cloud.state);
                nlohmann::json line;
                if(cloud.state == r_vss::r_cloud_state::installing)
                {
                    pv.status_label = "Installing";
                    pv.status_color = r_ui_utils::theme::status_neutral_dot;
                    line["text"] = "Installing Revere Cloud...";
                }
                else
                {
                    pv.status_label = revere::cloud_skipped_label(state);
                    pv.status_color = cloud.state == r_vss::r_cloud_state::needs_update ? r_ui_utils::theme::status_warning_dot
                                                                                        : r_ui_utils::theme::status_danger_dot;
                    line["text"] = revere::cloud_skipped_text(state);
                    if(cloud.can_install)
                    {
                        line["action"] = "revere:install_cloud";
                        line["action_label"] = cloud.state == r_vss::r_cloud_state::needs_update ? "Update Revere Cloud" : "Reinstall Revere Cloud";
                    }
                }
                nlohmann::json lines = nlohmann::json::array({line});
                auto error = revere::cloud_install_error_text(cloud.error_kind);
                if(!error.empty() && cloud.state != r_vss::r_cloud_state::installing)
                    lines.push_back({{"text", error}});
                pv.status_message = nlohmann::json{{"lines", lines}}.dump();
                plugin_views.push_back(std::move(pv));
            }
        }

        // Any other plugin that's there but not running because it needs an update: a row that says so and
        // points at the Plugins window.
        for(const auto& name : streamKeeper.plugin_store().not_running())
        {
            if(name == r_vss::REVERE_CLOUD_PLUGIN_NAME)
                continue;   // its own row, above
            revere::plugin_view pv;
            pv.name = name;
            pv.display_name = name;
            pv.has_status = true;
            pv.has_toggle = false;
            pv.status_label = "Needs updating";
            pv.status_color = r_ui_utils::theme::status_warning_dot;
            nlohmann::json line = {{"text", "Not running: needs an update. Open Plugins."}, {"action", "revere:open_plugins"}, {"action_label", "Open Plugins"}};
            pv.status_message = nlohmann::json{{"lines", nlohmann::json::array({line})}}.dump();
            plugin_views.push_back(std::move(pv));
        }

        main_window_state.cameras_loaded = cameras_loaded;
        main_window_state.discovery_warning = agent.discovery_warning();
        revere::main_window(
            client_top,
            window_width,
            window_height,
            main_window_state,
            ui_state.recording_selected_item,
            ui_state.discovered_selected_item,
            ui_state.recording_items,
            ui_state.discovered_items,
            plugin_views,
            main_status.is_null() ? string() : main_status.value(),
            overflow_flags != r_vss::r_overflow_type::none,
            string("Revere ") + r_vss::revere_release_version(),
            s_log_tail,
            main_window_actions,
            main_window_fonts
        );
        // A click on a section header saves on this pass of the loop (need_save),
        // so a crash or force-quit keeps it.
        record_section("recording", main_window_state.recording_open, last_recording_open);
        record_section("discovered", main_window_state.discovered_open, last_discovered_open);
        record_section("plugins", main_window_state.plugins_open, last_plugins_open);

        // Revere Cloud was built for an older Revere and its update was found: ask
        // the user once a run, when no other dialog is up. A minimized window asks
        // when it's shown. Not while revere may still update it by itself
        // (auto_updating): then there is nothing to ask, and it ends up installed.
        if(!cloud_update_asked && !camera_setup_wizard.active() &&
           chrono::steady_clock::now() - cloud_update_checked_at >= chrono::seconds(1))
        {
            cloud_update_checked_at = chrono::steady_clock::now();
            auto cloud = streamKeeper.get_cloud_install_status();
            if(cloud.state == r_vss::r_cloud_state::needs_update && cloud.can_install && !cloud.auto_updating &&
               cloud.update_check == r_vss::r_cloud_update_check::available)
            {
                cloud_update_asked = true;
                camera_setup_wizard.next("update_revere_cloud");
            }
            else if(cloud.state == r_vss::r_cloud_state::installed)
                cloud_update_asked = true;   // nothing to ask this run
        }

        camera_setup_wizard();

        ImGui::PopFont();

        tl.work();

        if(ui_state.minimize_requested)
        {
            ui_state.minimize_requested = false;
            if(tray)
            {
                tray_notice_pending = !_notice_dismissed("minimized_to_tray");
                SDL_HideWindow(window);
                window_visible = false;
            }
            else
                SDL_MinimizeWindow(window);
        }

        ImGui::Render();

        // The same frame as the one on the window: nothing to draw. (The UI is still built every pass so that anything
        // that changed, a tooltip, a toast, a result from another thread, is seen at once; it is drawing that costs.)
        if(!frame_skipper.should_render(_draw_data_hash(ImGui::GetDrawData())))
            continue;

        // Clear with background color
        SDL_SetRenderDrawColor(renderer,
            (Uint8)(clear_color.x * 255),
            (Uint8)(clear_color.y * 255),
            (Uint8)(clear_color.z * 255),
            (Uint8)(clear_color.w * 255));
        SDL_RenderClear(renderer);

#ifdef IS_WINDOWS
        // Points to the window's pixels: this ImGui renderer doesn't scale its vertices itself, it leaves that to the
        // SDL renderer's scale (macOS gets it from SDL_RenderSetLogicalSize).
        SDL_RenderSetScale(renderer, ImGui::GetIO().DisplayFramebufferScale.x, ImGui::GetIO().DisplayFramebufferScale.y);
#endif

        // Render ImGui
        ImGui_ImplSDLRenderer_RenderDrawData(ImGui::GetDrawData());

        SDL_RenderPresent(renderer);
    }

    R_LOG_INFO("Frames drawn: %llu, skipped as unchanged: %llu",
        (unsigned long long)frame_skipper.rendered(), (unsigned long long)frame_skipper.skipped());

    // Where the window is as Revere exits (unless it's in the tray: then where it was last shown).
    _record_window_placement(window, cfg_state);
    if(cfg_state.need_save())
        cfg_state.save();

    if(tray)
        tray->exit();

    // Cleanup — order matters:
    // 1. Stop background workers first so they stop touching SDL textures
    if(!streamKeeper.stop())
        exit_with_stuck_teardown();
    R_LOG_INFO("Stopping discovery agent...");
    agent.stop();
    R_LOG_INFO("Discovery agent stopped");
    // Note: devices.stop() is called by its destructor AFTER streamKeeper is destroyed
    // This order is important because plugins may use devices during their shutdown

    // 2. Tear down ImGui and SDL after all workers are stopped
    ImGui_ImplSDLRenderer_Shutdown();
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();

    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();

    // 3. The workers are destroyed as main() returns, and then the last steps run: GStreamer shut down, the log
    // closed, the process lock released (last_steps, above).
    stopped_cleanly = true;
    return 0;
}
