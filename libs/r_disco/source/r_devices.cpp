
#include "r_disco/r_devices.h"
#include "r_disco/r_url_login.h"
#include "r_disco/r_record_file.h"
#include "r_utils/r_file.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_functional.h"
#include "r_utils/r_secure_store.h"
#include "r_utils/r_credential_crypto.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_logger.h"
#include "r_utils/3rdparty/json/json.h"
#include <thread>
#include <algorithm>
#include <iterator>
#include <chrono>
#include <set>

using namespace r_disco;
using namespace r_db;
using namespace r_utils;
using namespace r_utils::r_string_utils;
using namespace r_utils::r_funky;
using namespace std;

r_devices::r_devices(const string& top_dir) :
    _th(),
    _running(false),
    _top_dir(top_dir),
    _master_key(),
    _master_key_loaded(false)
{
}

r_devices::~r_devices() noexcept
{
    stop();
}

void r_devices::start()
{
    _running = true;
    _th = thread(&r_devices::_entry_point, this);
}

void r_devices::stop()
{
    if(_running)
    {
        _running = false;
        _db_work_q.wake();
        _th.join();
    }
}

void r_devices::insert_or_update_devices(const vector<pair<r_stream_config, string>>& stream_configs)
{
    try
    {
        r_devices_cmd cmd;
        cmd.type = INSERT_OR_UPDATE_DEVICES;
        cmd.configs = stream_configs;

        _db_work_q.post(cmd);
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }    
}

r_nullable<r_camera> r_devices::get_camera_by_id(const string& id)
{
    r_nullable<r_camera> camera;

    try
    {
        r_devices_cmd cmd;
        cmd.type = GET_CAMERA_BY_ID;
        cmd.id = id;

        auto result = _db_work_q.post(cmd).get();

        if(!result.cameras.empty())
            camera = result.cameras.front();
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }

    return camera;
}

vector<r_camera> r_devices::get_all_cameras()
{
    vector<r_camera> cameras;

    try
    {
        r_devices_cmd cmd;
        cmd.type = GET_ALL_CAMERAS;
        cameras = _db_work_q.post(cmd).get().cameras;
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }

    return cameras;
}

vector<r_camera> r_devices::get_assigned_cameras()
{
    vector<r_camera> cameras;

    try
    {
        r_devices_cmd cmd;
        cmd.type = GET_ASSIGNED_CAMERAS;
        cameras = _db_work_q.post(cmd).get().cameras;
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }

    return cameras;
}

vector<r_camera> r_devices::get_all_cameras_cached() const
{
    lock_guard<mutex> g(_cache_mutex);
    return _all_cameras_cache;
}

vector<r_camera> r_devices::get_assigned_cameras_cached() const
{
    lock_guard<mutex> g(_cache_mutex);
    return _assigned_cameras_cache;
}

void r_devices::save_camera(const r_camera& camera)
{
    try
    {
        r_devices_cmd cmd;
        cmd.type = SAVE_CAMERA;
        cmd.cameras.push_back(camera);
        _db_work_q.post(cmd).wait();
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }
}

map<string, r_camera_talk> r_devices::get_talk_capabilities()
{
    r_devices_cmd cmd;
    cmd.type = GET_TALK_CAPABILITIES;
    return _db_work_q.post(cmd).get().talk;
}

void r_devices::set_talk_capability(const string& camera_id, const r_camera_talk& talk)
{
    try
    {
        r_devices_cmd cmd;
        cmd.type = SET_TALK_CAPABILITY;
        cmd.id = camera_id;
        cmd.talk = talk;
        _db_work_q.post(cmd).wait();
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }
}

bool r_devices::set_camera_stopped(const string& camera_id, bool stopped, const string& by)
{
    try
    {
        r_devices_cmd cmd;
        cmd.type = SET_CAMERA_STOPPED;
        cmd.id = camera_id;
        cmd.stopped = stopped;
        cmd.stopped_by = by;
        return !_db_work_q.post(cmd).get().cameras.empty();
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
        return false;
    }
}

bool r_devices::set_camera_files(const r_camera& from, const r_camera& to)
{
    r_devices_cmd cmd;
    cmd.type = SET_CAMERA_FILES;
    cmd.cameras = {from, to};
    return !_db_work_q.post(cmd).get().cameras.empty();
}

void r_devices::remove_camera(const r_camera& camera)
{
    try
    {
        r_devices_cmd cmd;
        cmd.type = REMOVE_CAMERA;
        cmd.cameras.push_back(camera);
        _db_work_q.post(cmd).wait();
        clear_camera_alert(camera.id);
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }
}

void r_devices::assign_camera(r_camera& camera)
{
    // Two cameras writing one recording file would corrupt both: refused, and said.
    if(!camera.record_file_path.is_null())
    {
        auto assigned = get_assigned_cameras();
        auto owner = record_file_owner(assigned, camera.record_file_path.value(), camera.id);
        if(!owner)
            owner = substream_file_owner(assigned, camera.record_file_path.value(), camera.id);
        if(owner)
        {
            R_LOG_ERROR("Not assigning camera %s: its recording file %s is already used by camera %s",
                camera.id.c_str(), camera.record_file_path.value().c_str(), owner->id.c_str());
            R_STHROW(r_utils::r_invalid_argument_exception, ("The recording file %s is already used by another camera.", camera.record_file_path.value().c_str()));
        }
    }

    camera.state = "assigned";
    save_camera(camera);
    clear_camera_alert(camera.id);
}

void r_devices::unassign_camera(r_camera& camera)
{
    camera.state = "discovered";
    save_camera(camera);
    clear_camera_alert(camera.id);
}

pair<r_nullable<string>, r_nullable<string>> r_devices::get_credentials(const std::string& id)
{
    pair<r_nullable<string>, r_nullable<string>> result;
    try
    {
        r_devices_cmd cmd;
        cmd.type = GET_CREDENTIALS_BY_ID;
        cmd.id = id;
        result = _db_work_q.post(cmd).get().credentials;
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }

    return result;
}

void r_devices::set_camera_alert(const std::string& camera_id, const std::string& message)
{
    lock_guard<mutex> g(_camera_alerts_mutex);
    _camera_alerts[camera_id] = message;
}

void r_devices::set_address_check(const std::string& camera_id, const r_address_check& check)
{
    lock_guard<mutex> g(_address_checks_mutex);
    _address_checks[camera_id] = check;
}

void r_devices::clear_address_check(const std::string& camera_id)
{
    lock_guard<mutex> g(_address_checks_mutex);
    _address_checks.erase(camera_id);
}

r_nullable<r_address_check> r_devices::get_address_check(const std::string& camera_id) const
{
    lock_guard<mutex> g(_address_checks_mutex);
    auto it = _address_checks.find(camera_id);
    r_nullable<r_address_check> result;
    if(it != _address_checks.end())
        result.set_value(it->second);
    return result;
}

r_nullable<r_camera> r_devices::get_camera_to_contact(const std::string& id)
{
    return get_address_check(id).is_null() ? get_camera_by_id(id) : r_nullable<r_camera>();
}

vector<r_camera> r_devices::get_assigned_cameras_to_contact()
{
    auto cameras = get_assigned_cameras();
    cameras.erase(remove_if(cameras.begin(), cameras.end(), [this](const r_camera& c){ return !get_address_check(c.id).is_null(); }), cameras.end());
    return cameras;
}

bool r_devices::may_contact_at(const std::string& id, const std::string& ipv4)
{
    if(!get_address_check(id).is_null())
        return false;
    auto camera = get_camera_by_id(id);
    return camera.is_null() || camera.value().ipv4.is_null() || camera.value().ipv4.value() == ipv4;
}

void r_devices::set_camera_move(const std::string& camera_id, const r_camera_move& move)
{
    lock_guard<mutex> g(_camera_moves_mutex);
    _camera_moves[camera_id] = move;
}

void r_devices::clear_camera_move(const std::string& camera_id)
{
    lock_guard<mutex> g(_camera_moves_mutex);
    _camera_moves.erase(camera_id);
}

r_nullable<r_camera_move> r_devices::get_camera_move(const std::string& camera_id) const
{
    lock_guard<mutex> g(_camera_moves_mutex);
    auto it = _camera_moves.find(camera_id);
    r_nullable<r_camera_move> result;
    if(it != _camera_moves.end())
        result.set_value(it->second);
    return result;
}

void r_devices::clear_camera_alert(const std::string& camera_id)
{
    lock_guard<mutex> g(_camera_alerts_mutex);
    _camera_alerts.erase(camera_id);
}

r_nullable<string> r_devices::get_camera_alert(const std::string& camera_id) const
{
    lock_guard<mutex> g(_camera_alerts_mutex);
    auto it = _camera_alerts.find(camera_id);
    if(it == _camera_alerts.end())
        return r_nullable<string>();
    r_nullable<string> result;
    result.set_value(it->second);
    return result;
}

vector<r_camera> r_devices::get_modified_cameras(const vector<r_camera>& cameras)
{
    vector<r_camera> modified_cameras;
    try
    {
        r_devices_cmd cmd;
        cmd.type = GET_MODIFIED_CAMERAS;
        cmd.cameras = cameras;
        modified_cameras = _db_work_q.post(cmd).get().cameras;
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }

    return modified_cameras;
}

vector<r_camera> r_devices::get_assigned_cameras_added(const vector<r_camera>& cameras)
{
    vector<r_camera> added_cameras;
    try
    {
        r_devices_cmd cmd;
        cmd.type = GET_ASSIGNED_CAMERAS_ADDED;
        cmd.cameras = cameras;
        added_cameras = _db_work_q.post(cmd).get().cameras;
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }

    return added_cameras;
}

vector<r_camera> r_devices::get_assigned_cameras_removed(const vector<r_camera>& cameras)
{
    vector<r_camera> removed_cameras;
    try
    {
        r_devices_cmd cmd;
        cmd.type = GET_ASSIGNED_CAMERAS_REMOVED;
        cmd.cameras = cameras;
        removed_cameras = _db_work_q.post(cmd).get().cameras;
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }

    return removed_cameras;
}

void r_devices::_update_caches(unique_ptr<r_sqlite_conn>& conn_slot)
{
    try
    {
        auto& conn = _held_db(conn_slot);

        auto all_result = _get_all_cameras(conn);
        auto assigned_result = _get_assigned_cameras(conn);

        {
            lock_guard<mutex> g(_cache_mutex);
            _all_cameras_cache = std::move(all_result.cameras);
            _assigned_cameras_cache = std::move(assigned_result.cameras);
        }
        ++_cache_generation;
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
        conn_slot.reset();
    }
}

uint64_t r_devices::cache_generation() const
{
    return _cache_generation.load();
}

void r_devices::_entry_point()
{
    // A failure here is logged, not fatal: it's retried, and the UI shows its
    // loading state meanwhile. Retries back off from 2 seconds to 5 minutes, so
    // a failure that repeats doesn't fill the log.
    bool db_created = false;
    auto retry_delay = chrono::seconds(2);
    auto next_create = chrono::steady_clock::now();
    auto create_db = [&]() {
        try
        {
            _create_db(_top_dir);
            db_created = true;
        }
        catch(const std::exception& e)
        {
            R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
            next_create = chrono::steady_clock::now() + retry_delay;
            retry_delay = (std::min)(retry_delay * 2, chrono::seconds(chrono::minutes(5)));
        }
    };
    create_db();

    // One connection, used by this thread only, held open until it ends. In WAL mode the last connection to close
    // deletes the -wal and -shm files, so opening one per command wrote them anew (about 32 KB) every time.
    // Held open, nothing checkpoints on close, so each write is followed by a checkpoint: cameras.db alone stays
    // current for whoever copies or reads the file.
    // Dropped after any failure, and opened again for the next use.
    unique_ptr<r_sqlite_conn> held;

    // Initialize caches immediately on startup
    _update_caches(held);

    while(_running)
    {
        auto maybe_cmd = _db_work_q.poll(chrono::seconds(2));
        if(!maybe_cmd.is_null())
        {
            auto cmd = maybe_cmd.take();

            try
            {
                if(cmd.first.type == INSERT_OR_UPDATE_DEVICES)
                {
                    auto& conn = _held_db(held);
                    auto written = _insert_or_update_devices(conn, cmd.first.configs);
                    _checkpoint(conn, "PASSIVE");
                    // A dropped camera that is still out there is one its reporter must report again.
                    if(_discovered_dropped_cb)
                        for(const auto& id : written.dropped)
                            _discovered_dropped_cb(id);
                    cmd.second.set_value(written);
                }
                else if(cmd.first.type == GET_CAMERA_BY_ID)
                {
                    auto& conn = _held_db(held);
                    cmd.second.set_value(_get_camera_by_id(conn, cmd.first.id));
                }
                else if(cmd.first.type == GET_ALL_CAMERAS)
                {
                    auto& conn = _held_db(held);
                    cmd.second.set_value(_get_all_cameras(conn));
                }
                else if(cmd.first.type == GET_ASSIGNED_CAMERAS)
                {
                    auto& conn = _held_db(held);
                    cmd.second.set_value(_get_assigned_cameras(conn));
                }
                else if(cmd.first.type == SAVE_CAMERA)
                {
                    auto& conn = _held_db(held);
                    if(cmd.first.cameras.empty())
                        R_THROW(("No cameras passed to SAVE_CAMERA."));
                    auto written = _save_camera(conn, cmd.first.cameras.front());
                    _checkpoint(conn, "PASSIVE");
                    cmd.second.set_value(written);
                }
                else if(cmd.first.type == REMOVE_CAMERA)
                {
                    auto& conn = _held_db(held);
                    if(cmd.first.cameras.empty())
                        R_THROW(("No cameras passed to REMOVE_CAMERA."));
                    auto written = _remove_camera(conn, cmd.first.cameras.front());
                    _checkpoint(conn, "PASSIVE");
                    cmd.second.set_value(written);
                }
                else if(cmd.first.type == GET_MODIFIED_CAMERAS)
                {
                    auto& conn = _held_db(held);
                    cmd.second.set_value(_get_modified_cameras(conn, cmd.first.cameras));
                }
                else if(cmd.first.type == GET_ASSIGNED_CAMERAS_ADDED)
                {
                    auto& conn = _held_db(held);
                    cmd.second.set_value(_get_assigned_cameras_added(conn, cmd.first.cameras));
                }
                else if(cmd.first.type == GET_ASSIGNED_CAMERAS_REMOVED)
                {
                    auto& conn = _held_db(held);
                    cmd.second.set_value(_get_assigned_cameras_removed(conn, cmd.first.cameras));
                }
                else if(cmd.first.type == GET_CREDENTIALS_BY_ID)
                {
                    auto& conn = _held_db(held);
                    cmd.second.set_value(_get_credentials(conn, cmd.first.id));
                }
                else if(cmd.first.type == GET_TALK_CAPABILITIES)
                {
                    auto& conn = _held_db(held);
                    cmd.second.set_value(_get_talk_capabilities(conn));
                }
                else if(cmd.first.type == SET_CAMERA_STOPPED)
                {
                    auto& conn = _held_db(held);
                    auto written = _set_camera_stopped(conn, cmd.first.id, cmd.first.stopped, cmd.first.stopped_by);
                    _checkpoint(conn, "PASSIVE");
                    cmd.second.set_value(written);
                }
                else if(cmd.first.type == SET_CAMERA_FILES)
                {
                    auto& conn = _held_db(held);
                    if(cmd.first.cameras.size() != 2)
                        R_THROW(("SET_CAMERA_FILES takes a camera before and after."));
                    auto written = _set_camera_files(conn, cmd.first.cameras.front(), cmd.first.cameras.back());
                    _checkpoint(conn, "PASSIVE");
                    cmd.second.set_value(written);
                }
                else if(cmd.first.type == SET_TALK_CAPABILITY)
                {
                    auto& conn = _held_db(held);
                    auto written = _set_talk_capability(conn, cmd.first.id, cmd.first.talk);
                    _checkpoint(conn, "PASSIVE");
                    cmd.second.set_value(written);
                }
                else R_THROW(("Unknown work q command."));
            }
            catch(...)
            {
                held.reset();
                // Nobody waits on these: without a log line a failed save is silent.
                if(cmd.first.type == INSERT_OR_UPDATE_DEVICES)
                    _log_failed_write(current_exception());
                try
                {
                    cmd.second.set_exception(current_exception());
                }
                catch(...)
                {
                    printf("EXCEPTION in error handling code for work q.");
                    fflush(stdout);
                    R_LOG_ERROR("EXCEPTION in error handling code for work q.");
                }
            }
        }

        // Update caches periodically (every 2 seconds when poll times out, or after processing commands)
        if(!db_created && chrono::steady_clock::now() >= next_create)
            create_db();
        _update_caches(held);
    }

    // Everything into cameras.db and the -wal emptied, even if some other connection is open and keeps the files.
    if(held)
        _checkpoint(*held, "TRUNCATE");
}

void r_devices::_checkpoint(const r_sqlite_conn& conn, const char* mode) const
{
    // The write is already committed, so a checkpoint that fails doesn't fail the command.
    try
    {
        conn.exec(string("PRAGMA wal_checkpoint(") + mode + ");");
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }
}

void r_devices::_log_failed_write(exception_ptr e)
{
    // Only SQLite's own reason: the exception's message carries the whole query,
    // with the camera's address and credentials in it.
    string what = "the database refused the write";
    try
    {
        rethrow_exception(e);
    }
    catch(const std::exception& ex)
    {
        // r_sqlite_conn puts the reason after "Cause: " (a failed step) or
        // "failed with: " (a failed prepare).
        string msg = ex.what();
        for(string marker : {"Cause: ", "failed with: "})
        {
            auto at = msg.rfind(marker);
            if(at != string::npos && at + marker.size() < msg.size())
            {
                what = msg.substr(at + marker.size());
                break;
            }
        }
    }
    catch(...)
    {
    }

    // At most one line a minute, with a count of the failures in between, so a
    // failure that repeats on every discovery pass doesn't fill the log.
    auto now = chrono::steady_clock::now();
    if(_write_failures_logged && now - _last_write_failure_log < chrono::minutes(1))
    {
        ++_write_failures_unlogged;
        return;
    }
    R_LOG_ERROR("Saving discovered cameras failed: %s%s", what.c_str(),
                _write_failures_unlogged ? (" (and " + to_string(_write_failures_unlogged) + " more since the last report)").c_str() : "");
    _write_failures_logged = true;
    _write_failures_unlogged = 0;
    _last_write_failure_log = now;
}

void r_devices::_create_db(const std::string& top_dir) const
{
    auto db_dir = top_dir + PATH_SLASH + "db";
    if(!r_fs::file_exists(db_dir))
        r_fs::mkdir(db_dir);

    auto conn = r_sqlite_conn(db_dir + PATH_SLASH + "cameras.db");

    conn.exec(
        "CREATE TABLE IF NOT EXISTS cameras ("
            "id TEXT PRIMARY KEY NOT NULL UNIQUE, "
            "camera_name TEXT, "
            "friendly_name TEXT, "
            "ipv4 TEXT, "
            "xaddrs TEXT, "
            "address TEXT, "
            "rtsp_url TEXT, "
            "rtsp_username TEXT, "
            "rtsp_password TEXT, "
            "video_codec TEXT, "
            "video_codec_parameters TEXT, "
            "video_timebase INTEGER, "
            "audio_codec TEXT, "
            "audio_codec_parameters TEXT, "
            "audio_timebase INTEGER, "
            "state TEXT, "
            "record_file_path TEXT, "
            "n_record_file_blocks INTEGER, "
            "record_file_block_size INTEGER, "
            "do_motion_detection INTEGER, "
            "motion_detection_file_path TEXT, "

            "last_update_time INTEGER, "
            "stream_config_hash TEXT"
        ");"
    );

    auto found_version = _get_db_version(conn);
    _upgrade_db(conn);
    // Which file, and its schema: a gateway can have more than one data dir.
    R_LOG_INFO("Cameras database: %s (schema version %d, was %d)", (db_dir + PATH_SLASH + "cameras.db").c_str(), _get_db_version(conn), found_version);
}

const r_sqlite_conn& r_devices::_held_db(unique_ptr<r_sqlite_conn>& conn_slot) const
{
    if(!conn_slot)
        conn_slot = make_unique<r_sqlite_conn>(_top_dir + PATH_SLASH + "db" + PATH_SLASH + "cameras.db");
    return *conn_slot;
}

// The columns each schema version added to the cameras table, in order. To
// change the schema, add rows here with the next version.
namespace
{
struct camera_column
{
    int version;
    const char* name;
    const char* type;
};

const camera_column CAMERA_COLUMNS[] = {
    {2, "do_motion_pruning", "INTEGER DEFAULT 0"},
    {2, "min_continuous_recording_hours", "INTEGER DEFAULT 24"},
    {3, "onvif_profile_token", "TEXT"},
    {4, "onvif_port", "INTEGER"},
    {4, "onvif_protocol", "TEXT"},
    {5, "motion_tier", "TEXT"},
    {6, "motion_tier_verified", "INTEGER"},
    // Null on existing rows means TCP, the default.
    {7, "rtsp_transport", "TEXT"},
    // ONVIF GetDeviceInformation, shown in the UI. Null on existing rows until
    // the camera is next interrogated.
    {8, "manufacturer", "TEXT"},
    {8, "model", "TEXT"},
    {8, "firmware_version", "TEXT"},
    // The camera's MAC address, filled in when it's next seen at its address.
    {9, "mac", "TEXT"},
    // The substream (r_camera::sub_*). Existing cameras read as off, so an
    // upgrade opens no second stream.
    {10, "sub_mode", "TEXT DEFAULT 'off'"},
    {10, "sub_status", "TEXT"},
    {10, "sub_onvif_profile_token", "TEXT"},
    {10, "sub_rtsp_url", "TEXT"},
    {10, "sub_video_codec", "TEXT"},
    {10, "sub_video_codec_parameters", "TEXT"},
    {10, "sub_video_timebase", "INTEGER"},
    {10, "sub_width", "INTEGER"},
    {10, "sub_height", "INTEGER"},
    {10, "sub_key_interval_ms", "INTEGER"},
    // Motion detection on the substream (r_camera::sub_analysis); existing cameras read as off.
    {11, "sub_analysis", "INTEGER DEFAULT 0"},
    // Camera or doorbell (r_camera::kind); null on existing rows until someone chooses.
    {12, "kind", "TEXT"},
    // A doorbell's press source (r_camera::press_source); null on existing rows: onvif.
    {13, "press_source", "TEXT"},
    // Which stream the camera records from (r_camera::record_from); null on existing rows, which record from main.
    {14, "record_from", "TEXT"},
    // Stopped (r_camera::stopped), by whom and when; existing cameras read as running.
    {15, "stopped", "INTEGER DEFAULT 0"},
    {15, "stopped_by", "TEXT"},
    {15, "stopped_at_ms", "INTEGER"}
};

const int CAMERA_DB_VERSION = 15;

// Smaller streams are each camera's own choice. Before that, a switch for the whole computer (saved in
// config/substreams.json, off unless turned on) kept every camera's choice from taking effect while off. The step that
// carries that over is marked done in the database by name, not by the version number: a database can already be at the
// next version from another build.
const char* const SUBSTREAM_PER_CAMERA_STEP = "substream_per_camera";

bool _substream_switch_was_on(const string& top_dir)
{
    const auto path = top_dir + PATH_SLASH + "config" + PATH_SLASH + "substreams.json";
    try
    {
        if(!r_fs::file_exists(path))
            return false;
        auto buf = r_fs::read_file(path);
        auto j = nlohmann::json::parse(string((char*)buf.data(), buf.size()), nullptr, false);
        return j.is_object() && j.contains("enabled") && j["enabled"].is_boolean() && j["enabled"].get<bool>();
    }
    catch(const exception& ex)
    {
        R_LOG_WARNING("Couldn't read %s, taking smaller streams as off: %s", path.c_str(), ex.what());
        return false;
    }
}
}

void r_devices::_upgrade_db(const r_sqlite_conn& conn) const
{
    // Every start adds whichever of the columns are missing, whatever the stored
    // version says. A database can reach a version by another path: two builds
    // once both used version 8 for different columns, so a database at 8 may have
    // either set. Adding only what's missing makes each step safe to repeat, and
    // the version only ever moves forward.
    auto current_version = _get_db_version(conn);

    // Each camera's talk capability, found when it was paired (r_camera_talk). Its own table, not columns of cameras:
    // a camera is saved whole (REPLACE), by whoever holds a copy, and a copy read before the capability was found
    // would wipe it.
    conn.exec("CREATE TABLE IF NOT EXISTS camera_talk ("
                  "camera_id TEXT PRIMARY KEY NOT NULL, "
                  "can_talk INTEGER NOT NULL, "
                  "probe_key TEXT NOT NULL, "
                  "codec TEXT, "
                  "rate INTEGER, "
                  "found_time INTEGER"
              ");");

    r_sqlite_transaction(conn, true, [&](const r_sqlite_conn& conn){
        auto existing = _camera_columns(conn);
        for(auto& c : CAMERA_COLUMNS)
        {
            if(existing.count(c.name) == 0)
                conn.exec(string("ALTER TABLE cameras ADD COLUMN ") + c.name + " " + c.type + ";");
        }
        // Once, so that nothing changes on upgrade where the switch was off: no camera starts using a smaller
        // stream it was not using. What was found about the stream is kept, for choosing it again.
        conn.exec("CREATE TABLE IF NOT EXISTS applied_steps (name TEXT PRIMARY KEY NOT NULL);");
        if(conn.exec(string("SELECT name FROM applied_steps WHERE name='") + SUBSTREAM_PER_CAMERA_STEP + "';").empty())
        {
            if(!_substream_switch_was_on(_top_dir))
            {
                conn.exec("UPDATE cameras SET sub_mode='off', sub_analysis=0 WHERE sub_mode='on';");
                conn.exec("UPDATE cameras SET record_from='main' WHERE record_from='sub';");
            }
            conn.exec(string("INSERT INTO applied_steps (name) VALUES ('") + SUBSTREAM_PER_CAMERA_STEP + "');");
        }
        if(current_version < CAMERA_DB_VERSION)
            _set_db_version(conn, CAMERA_DB_VERSION);
    });

    _move_url_logins(conn);
}

// Cameras saved with a login in a URL, by a build before logins were kept apart (or after going back to one): each
// login moves to the camera's credentials as a save would move it. At every start, since it finds nothing once
// done. The credentials are read as every read does (r_devices::_create_camera), and written only when the URL's login
// replaces them: one that couldn't be decrypted (read back as its stored text) is never encrypted again.
void r_devices::_move_url_logins(const r_sqlite_conn& conn) const
{
    r_sqlite_transaction(conn, true, [&](const r_sqlite_conn& conn){
        auto rows = conn.exec("SELECT * FROM cameras WHERE rtsp_url LIKE '%@%' OR sub_rtsp_url LIKE '%@%';");
        for(auto& row : rows)
        {
            string id = row.at("id").value();
            try
            {
                auto c = _create_camera(row);
                auto before = c;
                if(!move_url_login(c))
                    continue;
                auto same = [](const r_nullable<string>& a, const r_nullable<string>& b){
                    return a.is_null() == b.is_null() && (a.is_null() || a.value() == b.value());
                };
                bool replaced = !same(c.rtsp_username, before.rtsp_username) || !same(c.rtsp_password, before.rtsp_password);

                auto stmt = conn.prepare(replaced ?
                    "UPDATE cameras SET rtsp_url = ?, sub_rtsp_url = ?, rtsp_username = ?, rtsp_password = ? WHERE id = ?;" :
                    "UPDATE cameras SET rtsp_url = ?, sub_rtsp_url = ? WHERE id = ?;");
                int i = 1;
                auto text = [&](const r_nullable<string>& v){
                    if(v.is_null()) stmt.bind_null(i++);
                    else stmt.bind(i++, v.value());
                };
                text(c.rtsp_url);
                text(c.sub_rtsp_url);
                if(replaced)
                {
                    text(c.rtsp_username.is_null() ? c.rtsp_username : r_nullable<string>(_encrypt_credential(c.rtsp_username.value())));
                    text(c.rtsp_password.is_null() ? c.rtsp_password : r_nullable<string>(_encrypt_credential(c.rtsp_password.value())));
                }
                stmt.bind(i++, c.id);
                stmt.exec_no_result();
                R_LOG_INFO("Camera %s: the login in its URL is now kept with its credentials.", id.c_str());
            }
            catch(const exception& ex)
            {
                R_LOG_WARNING("Camera %s: couldn't move the login out of its URL: %s", id.c_str(), ex.what());
            }
        }
    });
}

set<string> r_devices::_camera_columns(const r_db::r_sqlite_conn& conn) const
{
    set<string> names;
    for(auto& row : conn.exec("PRAGMA table_info(cameras);"))
    {
        auto it = row.find("name");
        if(it != row.end() && !it->second.is_null())
            names.insert(it->second.value());
    }
    return names;
}

int r_devices::_get_db_version(const r_db::r_sqlite_conn& conn) const
{
    auto result = conn.exec("PRAGMA user_version;");
    if(result.empty())
        R_THROW(("Unable to query database version."));

    auto row = result.front();
    if(row.empty())
        R_THROW(("Invalid result from database query while fetching db version."));

    return s_to_int(row.begin()->second.value());
}

void r_devices::_set_db_version(const r_db::r_sqlite_conn& conn, int version) const
{
    conn.exec("PRAGMA user_version=" + to_string(version) + ";");
}

namespace
{

// The columns of one INSERT, UPDATE or REPLACE and their values, bound rather
// than formatted into the SQL. The values come from cameras on the network (a
// WS-Discovery reply's name, ONVIF answers) and from the API, so any of them may
// hold a quote or SQL. A null value leaves its column out. Column names are
// always literals from this file.
class r_bound_columns
{
public:
    void add(const char* column, const r_nullable<string>& v) { if(!v.is_null()) add(column, v.value()); }
    void add(const char* column, const r_nullable<int>& v) { if(!v.is_null()) _add_int(column, v.value()); }
    void add(const char* column, const r_nullable<int64_t>& v) { if(!v.is_null()) _add_int(column, v.value()); }
    void add(const char* column, const r_nullable<bool>& v) { if(!v.is_null()) _add_int(column, v.value() ? 1 : 0); }
    void add(const char* column, const string& v)
    {
        _value val;
        val.column = column;
        val.text = v;
        _values.push_back(val);
    }

    // "a, b, c, "
    string names() const
    {
        string out;
        for(auto& v : _values)
            out += v.column + ", ";
        return out;
    }

    // "?, ?, ?, "
    string placeholders() const
    {
        string out;
        for(size_t i = 0; i < _values.size(); ++i)
            out += "?, ";
        return out;
    }

    // "a=?, b=?, c=?, "
    string assignments() const
    {
        string out;
        for(auto& v : _values)
            out += v.column + "=?, ";
        return out;
    }

    // Binds the values in order from parameter `first`, and returns the next free one.
    int bind(r_sqlite_stmt& stmt, int first) const
    {
        int i = first;
        for(auto& v : _values)
        {
            if(v.is_int)
                stmt.bind(i++, v.number);
            else stmt.bind(i++, v.text);
        }
        return i;
    }

private:
    struct _value
    {
        string column;
        bool is_int {false};
        int64_t number {0};
        string text;
    };

    void _add_int(const char* column, int64_t n)
    {
        _value val;
        val.column = column;
        val.is_int = true;
        val.number = n;
        _values.push_back(val);
    }

    vector<_value> _values;
};

// The rows for one camera id.
vector<map<string, r_nullable<string>>> _select_camera(const r_sqlite_conn& conn, const string& id)
{
    auto stmt = conn.prepare("SELECT * FROM cameras WHERE id=?;");
    stmt.bind(1, id);
    return stmt.exec();
}

}

void r_devices::_insert_or_update_device(const r_db::r_sqlite_conn& conn, const r_stream_config& stream_config, const std::string& hash, vector<string>& dropped) const
{
    // Why not replace into? Because replace into replaces the whole row, and for the update case here we need
    // to make sure we only update the columns we have values for.
    auto existing = _select_camera(conn, stream_config.id);

    // A camera that was added keeps the name it was added under: what discovery hears later is whatever the device
    // at that id says, and doesn't rename it.
    bool assigned = !existing.empty() && !existing.front().at("state").is_null() && existing.front().at("state").value() == "assigned";

    if(existing.empty())
    {
        // Each new id is a row, and ids are the device's to choose. Past this many found-but-not-added cameras, the
        // one heard from longest ago makes room: a real camera is heard again at every discovery, a made-up id isn't.
        auto found = conn.exec("SELECT COUNT(*) AS n FROM cameras WHERE state='discovered';");
        if(!found.empty() && !found.front().at("n").is_null() && r_string_utils::s_to_int(found.front().at("n").value()) >= MAX_DISCOVERED_CAMERAS)
        {
            auto oldest = conn.exec("SELECT id FROM cameras WHERE state='discovered' ORDER BY last_update_time ASC, rowid ASC LIMIT 1;");
            if(!oldest.empty() && !oldest.front().at("id").is_null())
            {
                auto stmt = conn.prepare("DELETE FROM cameras WHERE id=? AND state='discovered';");
                stmt.bind(1, oldest.front().at("id").value());
                stmt.exec();
                dropped.push_back(oldest.front().at("id").value());
            }
        }
    }

    r_bound_columns cols;
    if(!assigned)
        cols.add("camera_name", stream_config.camera_name);
    cols.add("ipv4", stream_config.ipv4);
    cols.add("xaddrs", stream_config.xaddrs);
    cols.add("manufacturer", stream_config.manufacturer);
    cols.add("model", stream_config.model);
    cols.add("firmware_version", stream_config.firmware_version);
    cols.add("onvif_port", stream_config.port);
    cols.add("onvif_protocol", stream_config.protocol);
    cols.add("address", stream_config.address);
    // A login in the URL the camera gave goes with the camera's credentials, unless it has its own already.
    r_nullable<string> rtsp_url = stream_config.rtsp_url;
    if(!rtsp_url.is_null())
    {
        auto split = split_url_login(rtsp_url.value());
        rtsp_url.set_value(split.url);
        bool has_own = !existing.empty() && !existing.front().at("rtsp_username").is_null() && !existing.front().at("rtsp_username").value().empty();
        if(split.had_login && !split.username.empty() && !has_own)
        {
            cols.add("rtsp_username", r_nullable<string>(_encrypt_credential(split.username)));
            cols.add("rtsp_password", r_nullable<string>(_encrypt_credential(split.password)));
        }
    }
    cols.add("rtsp_url", rtsp_url);
    cols.add("onvif_profile_token", stream_config.onvif_profile_token);
    cols.add("video_codec", stream_config.video_codec);
    cols.add("video_codec_parameters", stream_config.video_codec_parameters);
    cols.add("video_timebase", stream_config.video_timebase);
    cols.add("audio_codec", stream_config.audio_codec);
    cols.add("audio_codec_parameters", stream_config.audio_codec_parameters);
    cols.add("audio_timebase", stream_config.audio_timebase);
    cols.add("stream_config_hash", hash);

    if(existing.empty())
    {
        auto stmt = conn.prepare(
            "INSERT INTO cameras (id, " + cols.names() + "state, last_update_time) "
            "VALUES(?, " + cols.placeholders() + "'discovered', unixepoch());"
        );
        stmt.bind(1, stream_config.id);
        cols.bind(stmt, 2);
        stmt.exec_no_result();
    }
    else
    {
        auto stmt = conn.prepare("UPDATE cameras SET " + cols.assignments() + "last_update_time=unixepoch() WHERE id=?;");
        auto next = cols.bind(stmt, 1);
        stmt.bind(next, stream_config.id);
        stmt.exec_no_result();
    }
}

r_camera r_devices::_create_camera(const map<string, r_nullable<string>>& row) const
{
    r_camera camera;
    camera.id = row.at("id").value();
    if(!row.at("camera_name").is_null())
        camera.camera_name = row.at("camera_name").value();
    if(!row.at("friendly_name").is_null())
        camera.friendly_name = row.at("friendly_name").value();
    if(!row.at("ipv4").is_null())
        camera.ipv4 = row.at("ipv4").value();
    if(!row.at("xaddrs").is_null())
        camera.xaddrs = row.at("xaddrs").value();
    if(row.count("manufacturer") && !row.at("manufacturer").is_null())
        camera.manufacturer = row.at("manufacturer").value();
    if(row.count("model") && !row.at("model").is_null())
        camera.model = row.at("model").value();
    if(row.count("firmware_version") && !row.at("firmware_version").is_null())
        camera.firmware_version = row.at("firmware_version").value();
    if(!row.at("onvif_port").is_null())
        camera.onvif_port = s_to_int(row.at("onvif_port").value());
    if(!row.at("onvif_protocol").is_null())
        camera.onvif_protocol = row.at("onvif_protocol").value();
    if(!row.at("address").is_null())
        camera.address = row.at("address").value();
    if(!row.at("rtsp_url").is_null())
        camera.rtsp_url = row.at("rtsp_url").value();
    if(!row.at("onvif_profile_token").is_null())
        camera.onvif_profile_token = row.at("onvif_profile_token").value();
    if(!row.at("rtsp_username").is_null())
    {
        // Decrypt username
        try {
            camera.rtsp_username = _decrypt_credential(row.at("rtsp_username").value());
        } catch (const r_exception& e) {
            R_LOG_WARNING("Failed to decrypt username for camera %s: %s", camera.id.c_str(), e.what());
            camera.rtsp_username = row.at("rtsp_username").value(); // Return as-is if decryption fails
        }
    }
    if(!row.at("rtsp_password").is_null())
    {
        // Decrypt password
        try {
            camera.rtsp_password = _decrypt_credential(row.at("rtsp_password").value());
        } catch (const r_exception& e) {
            R_LOG_WARNING("Failed to decrypt password for camera %s: %s", camera.id.c_str(), e.what());
            camera.rtsp_password = row.at("rtsp_password").value(); // Return as-is if decryption fails
        }
    }
    if(!row.at("video_codec").is_null())
        camera.video_codec = row.at("video_codec").value();
    if(!row.at("video_codec_parameters").is_null())
        camera.video_codec_parameters = row.at("video_codec_parameters").value();
    if(!row.at("video_timebase").is_null())    
        camera.video_timebase = s_to_int(row.at("video_timebase").value());
    if(!row.at("audio_codec").is_null())
        camera.audio_codec = row.at("audio_codec").value();
    if(!row.at("audio_codec_parameters").is_null())
        camera.audio_codec_parameters = row.at("audio_codec_parameters").value();
    if(!row.at("audio_timebase").is_null())
        camera.audio_timebase = s_to_int(row.at("audio_timebase").value());
    camera.state = row.at("state").value();
    if(!row.at("record_file_path").is_null())
        camera.record_file_path = row.at("record_file_path").value();
    if(!row.at("n_record_file_blocks").is_null())
        camera.n_record_file_blocks = s_to_int(row.at("n_record_file_blocks").value());
    if(!row.at("record_file_block_size").is_null())
        camera.record_file_block_size = s_to_int(row.at("record_file_block_size").value());
    if(!row.at("do_motion_detection").is_null())
        camera.do_motion_detection = (s_to_int(row.at("do_motion_detection").value()) == 1)?true:false;
    else camera.do_motion_detection = false;
    if(!row.at("motion_detection_file_path").is_null())
        camera.motion_detection_file_path = row.at("motion_detection_file_path").value();
    if(!row.at("do_motion_pruning").is_null())
        camera.do_motion_pruning = (s_to_int(row.at("do_motion_pruning").value()) == 1)?true:false;
    else camera.do_motion_pruning = false;
    if(!row.at("min_continuous_recording_hours").is_null())
        camera.min_continuous_recording_hours = (s_to_int(row.at("min_continuous_recording_hours").value()));
    if(row.count("motion_tier") && !row.at("motion_tier").is_null())
        camera.motion_tier = row.at("motion_tier").value();
    if(row.count("motion_tier_verified") && !row.at("motion_tier_verified").is_null())
        camera.motion_tier_verified = s_to_int(row.at("motion_tier_verified").value());
    if(row.count("rtsp_transport") && !row.at("rtsp_transport").is_null())
        camera.rtsp_transport = row.at("rtsp_transport").value();
    if(row.count("mac") && !row.at("mac").is_null())
        camera.mac = row.at("mac").value();
    camera.stopped = row.count("stopped") && !row.at("stopped").is_null() && s_to_int(row.at("stopped").value()) != 0;
    if(camera.stopped)
    {
        if(row.count("stopped_by") && !row.at("stopped_by").is_null())
            camera.stopped_by = row.at("stopped_by").value();
        if(row.count("stopped_at_ms") && !row.at("stopped_at_ms").is_null())
            camera.stopped_at_ms = s_to_int64(row.at("stopped_at_ms").value());
    }

    auto text = [&](const char* col, r_nullable<string>& out){
        if(row.count(col) && !row.at(col).is_null())
            out = row.at(col).value();
    };
    auto number = [&](const char* col, r_nullable<int>& out){
        if(row.count(col) && !row.at(col).is_null())
            out = s_to_int(row.at(col).value());
    };
    text("sub_mode", camera.sub_mode);
    text("sub_status", camera.sub_status);
    text("sub_onvif_profile_token", camera.sub_onvif_profile_token);
    text("sub_rtsp_url", camera.sub_rtsp_url);
    text("sub_video_codec", camera.sub_video_codec);
    text("sub_video_codec_parameters", camera.sub_video_codec_parameters);
    number("sub_video_timebase", camera.sub_video_timebase);
    number("sub_width", camera.sub_width);
    number("sub_height", camera.sub_height);
    number("sub_key_interval_ms", camera.sub_key_interval_ms);
    number("sub_analysis", camera.sub_analysis);
    text("kind", camera.kind);
    text("press_source", camera.press_source);
    text("record_from", camera.record_from);

    camera.stream_config_hash = row.at("stream_config_hash").value();
    return camera;
}

r_devices_cmd_result r_devices::_insert_or_update_devices(const r_db::r_sqlite_conn& conn, const vector<pair<r_stream_config, string>>& stream_configs) const
{
    r_devices_cmd_result result;
    r_sqlite_transaction(conn, true, [&](const r_sqlite_conn& conn){
        for(auto& sc : stream_configs)
        {
            _insert_or_update_device(conn, sc.first, sc.second, result.dropped);
        }
    });

    return result;
}

r_devices_cmd_result r_devices::_get_camera_by_id(const r_sqlite_conn& conn, const string& id) const
{
    r_devices_cmd_result result;
    r_sqlite_transaction(conn, false, [&](const r_sqlite_conn& conn){
        auto qr = _select_camera(conn, id);
        if(!qr.empty())
            result.cameras.push_back(_create_camera(qr.front()));
    });
    return result;
}

r_devices_cmd_result r_devices::_get_all_cameras(const r_sqlite_conn& conn) const
{
    r_devices_cmd_result result;
    r_sqlite_transaction(conn, false, [&](const r_sqlite_conn& conn){
        auto cameras = conn.exec("SELECT * FROM cameras;");
        for(auto& c : cameras)
            result.cameras.push_back(_create_camera(c));
    });

    return result;
}

r_devices_cmd_result r_devices::_get_assigned_cameras(const r_sqlite_conn& conn) const
{
    r_devices_cmd_result result;

    r_sqlite_transaction(conn, false, [&](const r_sqlite_conn& conn){
        auto cameras = conn.exec("SELECT * FROM cameras WHERE state=\"assigned\";");
        for(auto& c : cameras)
            result.cameras.push_back(_create_camera(c));
    });

    return result;
}

r_devices_cmd_result r_devices::_save_camera(const r_sqlite_conn& conn, const r_camera& to_save) const
{
    // A login in a URL is kept with the camera's credentials, encrypted, not in the URL.
    r_camera camera = to_save;
    move_url_login(camera);

    r_stream_config sc;
    sc.id = camera.id;
    sc.camera_name = camera.camera_name;
    sc.ipv4 = camera.ipv4;
    sc.xaddrs = camera.xaddrs;
    sc.address = camera.address;
    sc.rtsp_url = camera.rtsp_url;
    sc.video_codec = camera.video_codec;
    sc.video_codec_parameters = camera.video_codec_parameters;
    sc.video_timebase = camera.video_timebase;
    sc.audio_codec = camera.audio_codec;
    sc.audio_codec_parameters = camera.audio_codec_parameters;
    sc.audio_timebase = camera.audio_timebase;

    auto hash = hash_stream_config(sc);

    r_devices_cmd_result result;

    // Encrypt credentials before saving
    // Only "TCP" or "UDP" is stored: anything else is stored as TCP, the default.
    r_nullable<string> rtsp_transport;
    if(!camera.rtsp_transport.is_null())
        rtsp_transport.set_value(camera.rtsp_transport.value() == "UDP" ? string("UDP") : string("TCP"));

    // Only a well-formed MAC is stored.
    r_nullable<string> mac;
    if(!camera.mac.is_null())
        mac = r_utils::r_networking::r_normalize_mac(camera.mac.value());

    r_camera encrypted_camera = camera;
    if(!encrypted_camera.rtsp_username.is_null())
    {
        try {
            encrypted_camera.rtsp_username = _encrypt_credential(encrypted_camera.rtsp_username.value());
        } catch (const r_exception& e) {
            R_LOG_ERROR("Failed to encrypt username for camera %s: %s", camera.id.c_str(), e.what());
            throw;
        }
    }
    if(!encrypted_camera.rtsp_password.is_null())
    {
        try {
            encrypted_camera.rtsp_password = _encrypt_credential(encrypted_camera.rtsp_password.value());
        } catch (const r_exception& e) {
            R_LOG_ERROR("Failed to encrypt password for camera %s: %s", camera.id.c_str(), e.what());
            throw;
        }
    }

    r_bound_columns cols;
    cols.add("id", camera.id);
    cols.add("camera_name", camera.camera_name);
    cols.add("friendly_name", camera.friendly_name);
    cols.add("ipv4", camera.ipv4);
    cols.add("xaddrs", camera.xaddrs);
    cols.add("manufacturer", camera.manufacturer);
    cols.add("model", camera.model);
    cols.add("firmware_version", camera.firmware_version);
    cols.add("onvif_port", camera.onvif_port);
    cols.add("onvif_protocol", camera.onvif_protocol);
    cols.add("address", camera.address);
    cols.add("rtsp_url", camera.rtsp_url);
    cols.add("onvif_profile_token", camera.onvif_profile_token);
    cols.add("rtsp_username", encrypted_camera.rtsp_username);
    cols.add("rtsp_password", encrypted_camera.rtsp_password);
    cols.add("video_codec", camera.video_codec);
    cols.add("video_codec_parameters", camera.video_codec_parameters);
    cols.add("video_timebase", camera.video_timebase);
    cols.add("audio_codec", camera.audio_codec);
    cols.add("audio_codec_parameters", camera.audio_codec_parameters);
    cols.add("audio_timebase", camera.audio_timebase);
    cols.add("state", camera.state);
    cols.add("record_file_path", camera.record_file_path);
    cols.add("n_record_file_blocks", camera.n_record_file_blocks);
    cols.add("record_file_block_size", camera.record_file_block_size);
    cols.add("do_motion_detection", camera.do_motion_detection);
    cols.add("motion_detection_file_path", camera.motion_detection_file_path);
    cols.add("do_motion_pruning", camera.do_motion_pruning);
    cols.add("min_continuous_recording_hours", camera.min_continuous_recording_hours);
    cols.add("motion_tier", camera.motion_tier);
    cols.add("motion_tier_verified", camera.motion_tier_verified);
    cols.add("rtsp_transport", rtsp_transport);
    cols.add("mac", mac);
    cols.add("kind", camera.kind);
    cols.add("press_source", camera.press_source);
    cols.add("record_from", camera.record_from);
    cols.add("stream_config_hash", hash);

    r_sqlite_transaction(conn, true, [&](const r_sqlite_conn& conn){
        // REPLACE writes the whole row: a stop is carried over from the stored row, never taken from the copy being
        // saved (r_camera::stopped), while the camera stays added. Removed (or added again), it is not stopped.
        auto kept = conn.prepare("SELECT state, stopped, stopped_by, stopped_at_ms FROM cameras WHERE id = ?;");
        kept.bind(1, camera.id);
        auto kept_rows = kept.exec();
        auto field = [&](const char* col) { return kept_rows.front().at(col); };
        const bool keep_stop = !kept_rows.empty() && camera.state == "assigned" &&
                               !field("state").is_null() && field("state").value() == "assigned" &&
                               !field("stopped").is_null() && s_to_int(field("stopped").value()) != 0;
        auto stmt = conn.prepare("REPLACE INTO cameras(" + cols.names() + "last_update_time) VALUES(" + cols.placeholders() + "unixepoch());");
        cols.bind(stmt, 1);
        stmt.exec_no_result();
        if(keep_stop)
        {
            auto keep = conn.prepare("UPDATE cameras SET stopped = 1, stopped_by = ?, stopped_at_ms = ? WHERE id = ?;");
            if(field("stopped_by").is_null()) keep.bind_null(1); else keep.bind(1, field("stopped_by").value());
            if(field("stopped_at_ms").is_null()) keep.bind_null(2); else keep.bind(2, s_to_int64(field("stopped_at_ms").value()));
            keep.bind(3, camera.id);
            keep.exec_no_result();
        }
        _save_substream(conn, camera);
    });

    return result;
}

// The substream fields, bound rather than formatted into the SQL: the URL and
// codec parameters come from the camera. Every field is written, so a null
// clears it; sub_mode is only ever "on" or "off".
void r_devices::_save_substream(const r_sqlite_conn& conn, const r_camera& camera) const
{
    auto stmt = conn.prepare(
        "UPDATE cameras SET sub_mode = ?, sub_status = ?, sub_onvif_profile_token = ?, sub_rtsp_url = ?, "
        "sub_video_codec = ?, sub_video_codec_parameters = ?, sub_video_timebase = ?, sub_width = ?, sub_height = ?, "
        "sub_key_interval_ms = ?, sub_analysis = ? WHERE id = ?;"
    );
    int i = 1;
    auto text = [&](const r_nullable<string>& v){
        if(v.is_null()) stmt.bind_null(i++);
        else stmt.bind(i++, v.value());
    };
    auto number = [&](const r_nullable<int>& v){
        if(v.is_null()) stmt.bind_null(i++);
        else stmt.bind(i++, v.value());
    };
    stmt.bind(i++, string(substream_on(camera) ? "on" : "off"));
    text(camera.sub_status);
    text(camera.sub_onvif_profile_token);
    text(camera.sub_rtsp_url);
    text(camera.sub_video_codec);
    text(camera.sub_video_codec_parameters);
    number(camera.sub_video_timebase);
    number(camera.sub_width);
    number(camera.sub_height);
    number(camera.sub_key_interval_ms);
    number(camera.sub_analysis);
    stmt.bind(i++, camera.id);
    stmt.exec_no_result();
}

r_devices_cmd_result r_devices::_remove_camera(const r_sqlite_conn& conn, const r_camera& camera) const
{
    r_sqlite_transaction(conn, true, [&](const r_sqlite_conn& conn){
        auto stmt = conn.prepare("DELETE FROM cameras WHERE id=?;");
        stmt.bind(1, camera.id);
        stmt.exec_no_result();
        auto talk = conn.prepare("DELETE FROM camera_talk WHERE camera_id=?;");
        talk.bind(1, camera.id);
        talk.exec_no_result();
    });

    return r_devices_cmd_result();
}

r_devices_cmd_result r_devices::_get_talk_capabilities(const r_sqlite_conn& conn) const
{
    r_devices_cmd_result result;
    for(auto& row : conn.exec("SELECT camera_id, can_talk, probe_key, codec, rate FROM camera_talk;"))
    {
        auto get = [&](const char* col) {
            auto it = row.find(col);
            return (it == row.end() || it->second.is_null()) ? string() : it->second.value();
        };
        r_camera_talk t;
        t.can = s_to_int(get("can_talk"));
        // Kept encrypted, as the cameras' credentials are: it's made of the camera's login. One that won't decrypt
        // (another machine's key) is left out, so the camera is asked again.
        try
        {
            t.probe_key = _decrypt_credential(get("probe_key"));
        }
        catch(const std::exception&)
        {
            continue;
        }
        t.codec = get("codec");
        auto rate = get("rate");
        t.rate = rate.empty() ? 0 : s_to_int(rate);
        result.talk[get("camera_id")] = t;
    }
    return result;
}

// The camera as it is now, in result.cameras, when it is an added one; nothing otherwise.
r_devices_cmd_result r_devices::_set_camera_stopped(const r_sqlite_conn& conn, const string& id, bool stopped, const string& by) const
{
    r_devices_cmd_result result;
    r_sqlite_transaction(conn, true, [&](const r_sqlite_conn& conn){
        auto stmt = conn.prepare("UPDATE cameras SET stopped = ?, stopped_by = ?, stopped_at_ms = ? WHERE id = ? AND state = 'assigned';");
        stmt.bind(1, stopped ? 1 : 0);
        if(stopped)
        {
            stmt.bind(2, by);
            stmt.bind(3, (int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count());
        }
        else
        {
            stmt.bind_null(2);
            stmt.bind_null(3);
        }
        stmt.bind(4, id);
        stmt.exec_no_result();
        auto select = conn.prepare("SELECT * FROM cameras WHERE id = ? AND state = 'assigned';");
        select.bind(1, id);
        auto rows = select.exec();
        if(!rows.empty())
            result.cameras.push_back(_create_camera(rows.front()));
    });
    return result;
}

r_devices_cmd_result r_devices::_set_camera_files(const r_sqlite_conn& conn, const r_camera& from, const r_camera& to) const
{
    r_devices_cmd_result result;
    r_sqlite_transaction(conn, true, [&](const r_sqlite_conn& conn){
        auto select = conn.prepare("SELECT state, record_file_path, motion_detection_file_path FROM cameras WHERE id = ?;");
        select.bind(1, from.id);
        const auto rows = select.exec();
        if(rows.empty())
            return;
        const auto& stored = rows.front();
        if(stored.at("state") != from.state || stored.at("record_file_path") != from.record_file_path)
            return;
        // Motion detection turned on since then has made its files beside the old recording, and keeps them.
        const auto& stored_motion = stored.at("motion_detection_file_path");
        const auto motion = stored_motion == from.motion_detection_file_path ? to.motion_detection_file_path : stored_motion;
        auto stmt = conn.prepare("UPDATE cameras SET record_file_path = ?, motion_detection_file_path = ? WHERE id = ?;");
        if(to.record_file_path.is_null()) stmt.bind_null(1); else stmt.bind(1, to.record_file_path.value());
        if(motion.is_null()) stmt.bind_null(2); else stmt.bind(2, motion.value());
        stmt.bind(3, from.id);
        stmt.exec_no_result();
        result.cameras.push_back(to);
    });
    return result;
}

r_devices_cmd_result r_devices::_set_talk_capability(const r_sqlite_conn& conn, const string& id, const r_camera_talk& talk) const
{
    r_sqlite_transaction(conn, true, [&](const r_sqlite_conn& conn){
        auto stmt = conn.prepare("REPLACE INTO camera_talk(camera_id, can_talk, probe_key, codec, rate, found_time) "
                                 "VALUES(?, ?, ?, ?, ?, unixepoch());");
        stmt.bind(1, id);
        stmt.bind(2, talk.can);
        stmt.bind(3, _encrypt_credential(talk.probe_key));
        stmt.bind(4, talk.codec);
        stmt.bind(5, talk.rate);
        stmt.exec_no_result();
    });
    return r_devices_cmd_result();
}

r_devices_cmd_result r_devices::_get_modified_cameras(const r_sqlite_conn& conn, const vector<r_camera>& cameras) const
{
    vector<r_camera> out_cameras;
    r_sqlite_transaction(conn, false, [&](const r_sqlite_conn& conn){
        for(auto& c : cameras)
        {
            auto stmt = conn.prepare("SELECT * FROM cameras WHERE id=? AND stream_config_hash != ?;");
            stmt.bind(1, c.id);
            stmt.bind(2, c.stream_config_hash);
            auto modified = stmt.exec();
            if(!modified.empty())
                out_cameras.push_back(_create_camera(modified.front()));
        }
    });

    r_devices_cmd_result result;
    result.cameras = out_cameras;

    return result;
}

r_devices_cmd_result r_devices::_get_assigned_cameras_added(const r_sqlite_conn& conn, const vector<r_camera>& cameras) const
{
    vector<string> input_ids;
    transform(begin(cameras), end(cameras), back_inserter(input_ids),[](const r_camera& c){return c.id;});

    auto qr = conn.exec("SELECT id FROM cameras WHERE state='assigned';");

    vector<string> db_ids;
    transform(begin(qr), end(qr), back_inserter(db_ids), [](const map<string, r_nullable<string>>& r){return r.at("id").value();});

    // set_diff(a, b) - Returns the items in a that are not in b
    auto added_ids = set_diff(db_ids, input_ids);

    r_devices_cmd_result result;

    for(auto added_id : added_ids)
    {
        qr = _select_camera(conn, added_id);
        if(!qr.empty())
            result.cameras.push_back(_create_camera(qr.front()));
    }

    return result;
}

r_devices_cmd_result r_devices::_get_assigned_cameras_removed(const r_sqlite_conn& conn, const vector<r_camera>& cameras) const
{
    map<string, r_camera> cmap;
    for(auto& c : cameras)
        cmap[c.id] = c;

    vector<string> input_ids;
    transform(begin(cameras), end(cameras), back_inserter(input_ids),[](const r_camera& c){return c.id;});

    auto qr = conn.exec("SELECT id FROM cameras WHERE state='assigned';");

    vector<string> db_ids;
    transform(begin(qr), end(qr), back_inserter(db_ids), [](const map<string, r_nullable<string>>& r){return r.at("id").value();});

    // set_diff(a, b) - Returns the items in a that are not in b
    auto removed_ids = set_diff(input_ids, db_ids);

    r_devices_cmd_result result;
    transform(begin(removed_ids), end(removed_ids), back_inserter(result.cameras),[&cmap](const string& id){return cmap[id];});

    return result;
}

r_devices_cmd_result r_devices::_get_credentials(const r_sqlite_conn& conn, const string& id)
{
    r_devices_cmd_result result;
    r_sqlite_transaction(conn, false, [&](const r_sqlite_conn& conn){
        auto stmt = conn.prepare("SELECT rtsp_username, rtsp_password FROM cameras WHERE id=?;");
        stmt.bind(1, id);
        auto qr = stmt.exec();
        if(!qr.empty())
        {
            auto row = qr.front();

            auto found = row.find("rtsp_username");
            if(found != row.end() && !found->second.is_null())
            {
                // Decrypt username
                try {
                    result.credentials.first = _decrypt_credential(found->second.value());
                } catch (const r_exception& e) {
                    R_LOG_WARNING("Failed to decrypt username for camera %s: %s", id.c_str(), e.what());
                    result.credentials.first = found->second.value(); // Return as-is if decryption fails
                }
            }

            found = row.find("rtsp_password");
            if(found != row.end() && !found->second.is_null())
            {
                // Decrypt password
                try {
                    result.credentials.second = _decrypt_credential(found->second.value());
                } catch (const r_exception& e) {
                    R_LOG_WARNING("Failed to decrypt password for camera %s: %s", id.c_str(), e.what());
                    result.credentials.second = found->second.value(); // Return as-is if decryption fails
                }
            }
        }
    });
    return result;
}

vector<uint8_t> r_devices::_get_master_key() const
{
    if(!_master_key_loaded)
    {
        r_secure_store store;
        _master_key = store.get_master_key();
        _master_key_loaded = true;
    }
    return _master_key;
}

string r_devices::_encrypt_credential(const string& plaintext) const
{
    if(plaintext.empty())
        return plaintext;

    try {
        auto master_key = _get_master_key();
        return r_credential_crypto::encrypt_credential(plaintext, master_key);
    } catch (const r_exception& e) {
        R_LOG_ERROR("Failed to encrypt credential: %s", e.what());
        throw;
    }
}

string r_devices::_decrypt_credential(const string& encrypted) const
{
    if(encrypted.empty())
        return encrypted;

    try {
        auto master_key = _get_master_key();
        return r_credential_crypto::decrypt_credential(encrypted, master_key);
    } catch (const r_exception& e) {
        R_LOG_ERROR("Failed to decrypt credential: %s", e.what());
        throw;
    }
}
