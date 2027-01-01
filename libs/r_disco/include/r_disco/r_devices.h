
#ifndef r_disco_r_devices_h
#define r_disco_r_devices_h

#include <functional>
#include "r_disco/r_camera.h"
#include "r_disco/r_stream_config.h"
#include "r_disco/r_address_check.h"
#include "r_disco/r_camera_move.h"
#include "r_db/r_sqlite_conn.h"
#include "r_utils/r_work_q.h"
#include "r_utils/r_macro.h"
#include <atomic>
#include <cstdint>
#include <vector>
#include <set>
#include <exception>
#include <chrono>
#include <thread>
#include <string>
#include <map>
#include <memory>

namespace r_disco
{

enum r_devices_cmd_type
{
    INSERT_OR_UPDATE_DEVICES = 0,
    GET_CAMERA_BY_ID = 1,
    GET_ALL_CAMERAS = 2,
    GET_ASSIGNED_CAMERAS = 3,
    SAVE_CAMERA = 4,
    REMOVE_CAMERA = 5,
    GET_MODIFIED_CAMERAS = 6,
    GET_ASSIGNED_CAMERAS_ADDED = 7,
    GET_ASSIGNED_CAMERAS_REMOVED = 8,
    GET_CREDENTIALS_BY_ID = 9,
    GET_TALK_CAPABILITIES = 10,
    SET_TALK_CAPABILITY = 11,
    SET_CAMERA_STOPPED = 12,
    SET_CAMERA_FILES = 13
};

struct r_devices_cmd
{
    r_devices_cmd_type type;
    std::vector<std::pair<r_stream_config, std::string>> configs;
    std::vector<r_camera> cameras;
    std::string id;
    r_camera_talk talk;
    bool stopped {false};
    std::string stopped_by;
};

struct r_devices_cmd_result
{
    std::vector<r_camera> cameras;
    std::pair<r_utils::r_nullable<std::string>, r_utils::r_nullable<std::string>> credentials;
    std::map<std::string, r_camera_talk> talk;
    std::vector<std::string> dropped;   // found cameras dropped to make room (MAX_DISCOVERED_CAMERAS)
};

// Told the id of each found camera dropped to make room for a new one.
typedef std::function<void(const std::string&)> discovered_dropped_cb;

// How many cameras can be found and waiting to be added at once. A device chooses the id it's found under, so
// without a limit one that keeps changing its id would fill the table. At the limit, a new one replaces the one
// heard from longest ago.
constexpr int MAX_DISCOVERED_CAMERAS = 256;

class r_devices
{
public:
    R_API r_devices(const std::string& top_dir);
    R_API ~r_devices() noexcept;

    R_API void start();
    R_API void stop();

    R_API void insert_or_update_devices(const std::vector<std::pair<r_stream_config, std::string>>& stream_configs);
    // Called for each found camera dropped to make room (MAX_DISCOVERED_CAMERAS), so whoever remembers having
    // reported it can report it again. Runs on the database thread: it must not call back into this object. Set it
    // before start().
    R_API void set_discovered_dropped_cb(discovered_dropped_cb cb) {_discovered_dropped_cb = cb;}
    R_API r_utils::r_nullable<r_camera> get_camera_by_id(const std::string& id);
    R_API std::vector<r_camera> get_all_cameras();
    R_API std::vector<r_camera> get_assigned_cameras();

    // Non-blocking cached versions for UI thread (updated asynchronously)
    R_API std::vector<r_camera> get_all_cameras_cached() const;
    R_API std::vector<r_camera> get_assigned_cameras_cached() const;
    // Counts successful refreshes of the cached lists above; 0 until the first
    // one after start(). Lets the UI redraw as soon as the cameras are known,
    // without waiting for its next periodic refresh.
    R_API uint64_t cache_generation() const;
    R_API void save_camera(const r_camera& camera);
    R_API void remove_camera(const r_camera& camera);
    R_API void assign_camera(r_camera& camera);
    R_API void unassign_camera(r_camera& camera);

    R_API std::vector<r_camera> get_modified_cameras(const std::vector<r_camera>& cameras);
    R_API std::vector<r_camera> get_assigned_cameras_added(const std::vector<r_camera>& cameras);
    R_API std::vector<r_camera> get_assigned_cameras_removed(const std::vector<r_camera>& cameras);

    R_API std::pair<r_utils::r_nullable<std::string>, r_utils::r_nullable<std::string>> get_credentials(const std::string& id);

    // Each camera's stored talk capability (r_camera_talk), by camera id; and storing one. A removed camera's goes.
    R_API std::map<std::string, r_camera_talk> get_talk_capabilities();
    R_API void set_talk_capability(const std::string& camera_id, const r_camera_talk& talk);

    // Stops or starts an added camera (r_camera::stopped), saying who asked (r_camera::stopped_by): false when there
    // is no added camera with that id. The stream keeper ends a stopped camera's recording within a second or two,
    // and doesn't start it again until it is started.
    R_API bool set_camera_stopped(const std::string& camera_id, bool stopped, const std::string& by);

    // Points a camera at the files its recording and motion files were moved to, and leaves everything else in its entry
    // as it is stored: a move can take hours, and the camera may be changed meanwhile. `from` is the camera as it was when
    // the move began, `to` the same with the new paths. False, with nothing stored, when the camera has been added or
    // removed since, or records to another file. Throws when it couldn't be stored.
    R_API bool set_camera_files(const r_camera& from, const r_camera& to);

    // In-memory per-camera alerts. Used by r_agent to flag a camera that needs
    // user attention (e.g. the camera was reconfigured in a way that the
    // background re-interrogation can't safely auto-apply). Not persisted —
    // the alert clears on restart, and when the camera is added, taken out of
    // the added cameras, or removed: a camera added again has the same id.
    // r_stream_keeper reads these, doesn't record the camera while it has one,
    // and surfaces them in the per-camera UI card.
    R_API void set_camera_alert(const std::string& camera_id, const std::string& message);
    R_API void clear_camera_alert(const std::string& camera_id);
    R_API r_utils::r_nullable<std::string> get_camera_alert(const std::string& camera_id) const;

    // In-memory per-camera moves waiting for the user (see r_camera_move.h),
    // set and cleared by r_agent. Unlike an alert, a move doesn't stop the
    // camera's recording: it keeps its stored address until the move is
    // confirmed. Not persisted: discovery raises it again after a restart.
    R_API void set_camera_move(const std::string& camera_id, const r_camera_move& move);
    R_API void clear_camera_move(const std::string& camera_id);
    R_API r_utils::r_nullable<r_camera_move> get_camera_move(const std::string& camera_id) const;

    // In-memory per-camera hold for a different device at the camera's address (see r_address_check.h), set and
    // cleared by r_agent. Unlike a move, it stops the camera: the stream keeper stops its recording and does not start
    // it again while this is set. Not persisted: discovery finds the device again after a restart.
    R_API void set_address_check(const std::string& camera_id, const r_address_check& check);
    R_API void clear_address_check(const std::string& camera_id);
    R_API r_utils::r_nullable<r_address_check> get_address_check(const std::string& camera_id) const;
    // The same as get_camera_by_id and get_assigned_cameras, without the held cameras: for anything that contacts a
    // camera.
    R_API r_utils::r_nullable<r_camera> get_camera_to_contact(const std::string& id);
    R_API std::vector<r_camera> get_assigned_cameras_to_contact();
    // Whether the camera may still be contacted at an address it had: not while it's held, nor once its address is
    // another one. A camera that was removed may.
    R_API bool may_contact_at(const std::string& id, const std::string& ipv4);

private:
    void _entry_point();

    void _create_db(const std::string& top_dir) const;
    // The worker thread's connection to cameras.db, opened if conn_slot is empty.
    const r_db::r_sqlite_conn& _held_db(std::unique_ptr<r_db::r_sqlite_conn>& conn_slot) const;
    void _upgrade_db(const r_db::r_sqlite_conn& conn) const;
    void _move_url_logins(const r_db::r_sqlite_conn& conn) const;
    std::set<std::string> _camera_columns(const r_db::r_sqlite_conn& conn) const;
    void _log_failed_write(std::exception_ptr e);

    int _get_db_version(const r_db::r_sqlite_conn& conn) const;
    void _set_db_version(const r_db::r_sqlite_conn& conn, int version) const;

    void _insert_or_update_device(const r_db::r_sqlite_conn& conn, const r_stream_config& stream_config, const std::string& hash, std::vector<std::string>& dropped) const;
    r_camera _create_camera(const std::map<std::string, r_utils::r_nullable<std::string>>& row) const;

    r_devices_cmd_result _insert_or_update_devices(const r_db::r_sqlite_conn& conn, const std::vector<std::pair<r_stream_config, std::string>>& stream_configs) const;
    r_devices_cmd_result _get_camera_by_id(const r_db::r_sqlite_conn& conn, const std::string& id) const;
    r_devices_cmd_result _get_all_cameras(const r_db::r_sqlite_conn& conn) const;
    r_devices_cmd_result _get_assigned_cameras(const r_db::r_sqlite_conn& conn) const;
    r_devices_cmd_result _save_camera(const r_db::r_sqlite_conn& conn, const r_camera& camera) const;
    void _save_substream(const r_db::r_sqlite_conn& conn, const r_camera& camera) const;
    r_devices_cmd_result _remove_camera(const r_db::r_sqlite_conn& conn, const r_camera& camera) const;
    r_devices_cmd_result _get_modified_cameras(const r_db::r_sqlite_conn& conn, const std::vector<r_camera>& cameras) const;
    r_devices_cmd_result _get_assigned_cameras_added(const r_db::r_sqlite_conn& conn, const std::vector<r_camera>& cameras) const;
    r_devices_cmd_result _get_assigned_cameras_removed(const r_db::r_sqlite_conn& conn, const std::vector<r_camera>& cameras) const;
    r_devices_cmd_result _get_credentials(const r_db::r_sqlite_conn& conn, const std::string& id);
    r_devices_cmd_result _get_talk_capabilities(const r_db::r_sqlite_conn& conn) const;
    r_devices_cmd_result _set_camera_stopped(const r_db::r_sqlite_conn& conn, const std::string& id, bool stopped, const std::string& by) const;
    r_devices_cmd_result _set_camera_files(const r_db::r_sqlite_conn& conn, const r_camera& from, const r_camera& to) const;
    r_devices_cmd_result _set_talk_capability(const r_db::r_sqlite_conn& conn, const std::string& id, const r_camera_talk& talk) const;

    // Credential encryption helpers
    std::string _encrypt_credential(const std::string& plaintext) const;
    std::string _decrypt_credential(const std::string& encrypted) const;
    std::vector<uint8_t> _get_master_key() const;

    std::thread _th;
    bool _running;
    std::string _top_dir;
    r_utils::r_work_q<r_devices_cmd, r_devices_cmd_result> _db_work_q;
    discovered_dropped_cb _discovered_dropped_cb;

    // Cached master key for encryption/decryption
    mutable std::vector<uint8_t> _master_key;
    mutable bool _master_key_loaded;

    // Cached camera lists for non-blocking UI reads
    mutable std::mutex _cache_mutex;
    std::vector<r_camera> _all_cameras_cache;
    std::vector<r_camera> _assigned_cameras_cache;
    std::atomic<uint64_t> _cache_generation {0};

    // Failed insert_or_update_devices writes, logged at most once a minute (_log_failed_write).
    bool _write_failures_logged {false};
    int _write_failures_unlogged {0};
    std::chrono::steady_clock::time_point _last_write_failure_log;
    void _checkpoint(const r_db::r_sqlite_conn& conn, const char* mode) const;
    void _update_caches(std::unique_ptr<r_db::r_sqlite_conn>& conn_slot);

    // In-memory per-camera alert messages — see set_camera_alert() above.
    mutable std::mutex _camera_alerts_mutex;
    std::map<std::string, std::string> _camera_alerts;

    // Moves waiting for the user — see set_camera_move() above.
    mutable std::mutex _camera_moves_mutex;
    std::map<std::string, r_camera_move> _camera_moves;

    // Cameras held for a different device at their address — see set_address_check() above.
    mutable std::mutex _address_checks_mutex;
    std::map<std::string, r_address_check> _address_checks;
};

}

#endif
