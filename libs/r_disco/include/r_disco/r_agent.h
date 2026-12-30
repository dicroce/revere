
#ifndef r_disco_r_agent_h
#define r_disco_r_agent_h

#include "r_disco/r_stream_config.h"
#include "r_disco/r_camera.h"
#include "r_disco/r_address_check.h"
#include "r_disco/r_camera_move.h"
#include "r_disco/r_substream.h"
#include "r_utils/r_timer.h"
#include "r_utils/r_nullable.h"
#include "r_utils/r_macro.h"
#include "r_disco/providers/r_onvif_provider.h"
#include <thread>
#include <vector>
#include <memory>
#include <map>
#include <mutex>
#include <set>
#include <condition_variable>
#include <atomic>
#include <chrono>

namespace r_disco
{

// - All cameras come from discovery. Manually added cameras still come from a discovery
//   provider (so that all the cameras work the same way), just a special one that is only
//   for manually entered cameras.
//
// - discover onvif cameras
//   for each camera
//     populate stream config structs from RTSP DESCRIBE + onvif info
//     generate stream config hash
//       - camera id is GUID, current IP address is just another stream config attribute
//       - onvif may have a GUID somewhere but if it doesn't, it looks like you can read /proc/net/arp to get HW addresses of recent connections
//

// How many cameras' configs the agent remembers having passed on. A device chooses its id, so without a limit one
// that changes its id at every reply would grow the list without end. Past it, only what the latest discovery heard
// is remembered: a camera that missed that one is passed on again when it's next heard.
constexpr size_t MAX_REMEMBERED_CONFIGS = 1024;

// How long a camera whose answer doesn't fit what's stored has to send video before it gets a notice, which stops it. One
// that starts slowly is tried again every two minutes at the longest (r_vss's r_restart_backoff).
constexpr int64_t MISFIT_WAIT_MS = 5 * 60 * 1000;

typedef std::function<void(const std::vector<std::pair<r_stream_config, std::string>>&)> changed_streams_cb;
typedef std::function<std::pair<r_utils::r_nullable<std::string>, r_utils::r_nullable<std::string>>(const std::string&)> credential_cb;
typedef std::function<bool(const std::string&)> is_recording_cb;
// Whether the camera's recording is receiving video from it right now (frames in the last few seconds).
typedef std::function<bool(const std::string&)> receiving_video_cb;

// Look up an assigned camera by id, returning the persisted record (with
// rtsp_url, codec params, profile token, etc.). Returns null if the camera
// is not assigned/known.
typedef std::function<r_utils::r_nullable<r_camera>(const std::string&)> camera_lookup_cb;

// Persist an updated camera record (used after a successful background
// re-interrogation that produced a safely-applicable change like a new URL).
typedef std::function<void(const r_camera&)> save_camera_cb;

// Set or clear a per-camera UI alert. The empty string clears the alert.
// Used when a background re-interrogation surfaces a change that the user
// must resolve (camera reconfigured incompatibly, re-interrogation kept
// failing, etc.).
typedef std::function<void(const std::string& camera_id, const std::string& message)> camera_alert_cb;

// Return the currently-assigned (recording-eligible) cameras. Used by the ONVIF
// provider to drive unicast self-heal: it probes these cameras' last-known IPs
// (and, if any are still unseen, sweeps the local subnet) so a camera that
// changed IP and doesn't answer multicast Probe still gets re-discovered.
typedef std::function<std::vector<r_camera>()> assigned_cameras_cb;

// Set (a move) or clear (null) an assigned camera's address change, held or
// followed (see r_camera_move.h). The host app keeps it for its UI and API.
typedef std::function<void(const std::string& camera_id, const r_utils::r_nullable<r_camera_move>& move)> camera_move_cb;

// A camera held because a different device answers at its stored address (see r_address_check.h), or released.
typedef std::function<void(const std::string& camera_id, const r_utils::r_nullable<r_address_check>& check)> address_check_cb;

// r_agent::answer_camera_move's outcome.
enum class move_answer { ok, no_move, moved_again };

// The MAC address of the host at ipv4 (port: one to talk to first, so the
// neighbour table has it), or null. Replaceable for tests.
typedef std::function<r_utils::r_nullable<std::string>(const std::string& ipv4, int port)> mac_lookup;

// Asks the camera at the config's address for its stream and details and fills them in; throws when it can't.
// Replaceable for tests.
typedef std::function<void(r_stream_config& config, const r_utils::r_nullable<std::string>& username, const r_utils::r_nullable<std::string>& password,
                           const std::string& preferred_profile)> interrogate_fn;

// Which of the camera's profiles it is recorded from (recorded_profile), for one whose profile isn't stored; null when
// none clearly is. Throws when the camera can't be asked.
typedef std::function<r_utils::r_nullable<std::string>(const r_camera& camera)> find_profile_fn;

// Now, in milliseconds since the epoch. Replaceable for tests.
typedef std::function<int64_t()> clock_ms;

class r_agent
{
    friend class r_onvif_provider;

public:
    R_API r_agent(const std::string& top_dir);
    R_API ~r_agent() noexcept;

    R_API void set_stream_change_cb(changed_streams_cb cb) {_changed_streams_cb = cb;}
    R_API void set_credential_cb(credential_cb cb) {_credential_cb = cb;}
    R_API void set_is_recording_cb(is_recording_cb cb) {_is_recording_cb = cb;}
    R_API void set_receiving_video_cb(receiving_video_cb cb) {_receiving_video_cb = cb;}
    R_API void set_camera_lookup_cb(camera_lookup_cb cb) {_camera_lookup_cb = cb;}
    R_API void set_save_camera_cb(save_camera_cb cb) {_save_camera_cb = cb;}
    R_API void set_camera_alert_cb(camera_alert_cb cb) {_camera_alert_cb = cb;}
    R_API void set_assigned_cameras_cb(assigned_cameras_cb cb) {_assigned_cameras_cb = cb;}
    R_API void set_camera_move_cb(camera_move_cb cb) {_camera_move_cb = cb;}
    R_API void set_address_check_cb(address_check_cb cb) {_address_check_cb = cb;}
    R_API void set_mac_lookup(mac_lookup l) {_mac_lookup = l;}
    R_API void set_interrogate(interrogate_fn f) {_interrogate = f;}
    R_API void set_find_profile(find_profile_fn f) {_find_profile = f;}
    // Whether to follow, with no pause, a move to an address that can't be checked (no MAC stored, none readable
    // there) rather than hold it until a person confirms (r_camera_move.h's load_camera_move_policy). Off by default.
    // A different MAC at the new address is held whatever this says.
    R_API void set_follow_unverified_moves(bool follow) {_follow_unverified_moves = follow;}
    R_API bool follow_unverified_moves() const {return _follow_unverified_moves.load();}
    R_API void set_clock_ms(clock_ms c) {_clock_ms = c;}

    // Notes the MAC of each assigned camera that has none, at its stored address, as discovery does for a camera it
    // reports: one added and never changed would otherwise keep none. Only with evidence the camera itself is there
    // now: discovery saw its identity at that address in this pass (`seen_at`: id -> ipv4), or, for one added by its
    // RTSP URL, its recording is receiving video from that address (set_receiving_video_cb). Otherwise the device
    // that took over the address (a lapsed lease) would have its MAC saved as the camera's. Not where a move is held,
    // nor at an address followed without a MAC (load_unconfirmed_addresses); a camera whose MAC couldn't be read is
    // tried again after MAC_NOTE_RETRY_MS. Each discovery pass calls it.
    R_API void note_missing_macs(const std::map<std::string, std::string>& seen_at);
    static constexpr int64_t MAC_NOTE_RETRY_MS = 10 * 60 * 1000;

    // Reads the MAC at the stored address of every assigned camera that has one on file, whether or not discovery saw
    // it there (a device that simply took the address of a camera that went away answers no discovery as the camera),
    // and holds the camera when it is another device's (r_address_check.h); a held camera whose own MAC is seen again
    // is released. Each camera is read every ADDRESS_CHECK_INTERVAL_MS (every ADDRESS_CHECK_HELD_INTERVAL_MS while
    // held), one with a held move too: it stays at its stored address meanwhile. A MAC that cannot be read changes
    // nothing: with nothing at the address there is no neighbour entry, so a camera that is off is not held. A hold for
    // a camera that is no longer assigned is dropped. Each discovery pass calls it, after note_missing_macs.
    R_API void check_stored_addresses();
    // Whether the camera is held for a different device at its address: nothing may send it the camera's login
    // (the stream keeper, PTZ and imaging, re-interrogation, a measurement).
    R_API bool is_address_held(const std::string& camera_id) const;
    // Brings back the holds saved before a restart (and tells the host of each), so that nothing connects to a held
    // camera's address before the first check can find the device again. Call after set_address_check_cb and before
    // the stream keeper starts.
    R_API void restore_address_holds();
    // A person's answer to a held camera: that it is their camera. Learns the MAC seen as the camera's (saved) and
    // releases it. `since_ms` is the one the hold was shown with (r_address_check::since_ms); no_hold when the camera
    // is not held, changed when it is held for a different device now.
    R_API address_answer confirm_address_check(const std::string& camera_id, int64_t since_ms);
    // The cameras held now, by camera id.
    R_API std::map<std::string, r_address_check> address_checks() const;

    // Discovery's new or changed cameras (and each config's hash), after a
    // poll. Each is written through the changed-streams callback, except an
    // assigned camera now found at another address: that is held as a move
    // (see r_camera_move.h) and not written. A camera found at its stored
    // address without a stored MAC gets its MAC filled in.
    R_API void apply_discovered_changes(const std::vector<std::pair<r_stream_config, std::string>>& changed);

    // Called after each poll (right after apply_discovered_changes): reads the
    // MAC at each held move's new address and follows the move when
    // decide_camera_move says so, else notes why it's held (hold_reason_for);
    // drops followed entries after a day. Returns the cameras it followed, as they were heard.
    R_API std::vector<r_stream_config> recheck_held_moves();

    // Called after each poll, with the devices it heard: asks an assigned camera for its stream address when the one
    // stored doesn't name the camera's address, or when the camera moved and hasn't answered since. One that doesn't
    // answer is asked again at later passes (after 1 s, 2 s, 4 s ... up to 5 minutes). Only a camera heard at its
    // stored address, and never one held for a different device there.
    R_API void ask_for_stream_addresses(const std::vector<r_stream_config>& heard);

    // The user's answer to a held move: confirm writes the new address and
    // re-checks the camera there; dismiss keeps the current address, and the
    // same new address isn't raised again (a different one is). False if the
    // camera has no held move.
    R_API bool confirm_camera_move(const std::string& camera_id);
    R_API bool dismiss_camera_move(const std::string& camera_id);
    // Clears a followed move's notice (the user has seen it).
    R_API void clear_followed_move(const std::string& camera_id);

    // An answer from elsewhere (the local API, for the cloud) to the move the
    // person was shown, its new address `new_ipv4`. confirm follows a held move
    // (writes the new address, then re-checks the camera there in the
    // background); dismiss keeps the current address of a held move, or marks a
    // followed one seen. no_move: the camera has no such move (or confirm of a
    // followed one); moved_again: its move now has another new address.
    R_API move_answer answer_camera_move(const std::string& camera_id, const std::string& new_ipv4, bool confirm);

    // The moves now held or followed, by camera id.
    R_API std::map<std::string, r_camera_move> camera_moves() const;

    // Empty, or a warning that discovery replies may be blocked (r_discovery_health), for the UI's discovered list.
    R_API std::string discovery_warning() const { return _onvif_provider ? _onvif_provider->discovery_warning() : std::string(); }

    R_API void start();
    R_API void stop();

    // onvif_port/onvif_protocol: where the camera's device service was last
    // found (r_camera::onvif_port); null when unknown. Checked, and found again
    // if stale (r_onvif::find_device_service).
    R_API std::vector<r_onvif::onvif_profile_info> get_camera_profiles(
        const std::string& ipv4,
        const std::string& xaddrs,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        r_utils::r_nullable<int> onvif_port = r_utils::r_nullable<int>(),
        r_utils::r_nullable<std::string> onvif_protocol = r_utils::r_nullable<std::string>()
    );

    // Perform a PTZ action against a camera's ONVIF PTZ service. For
    // cmd.op == list_presets the result carries presets and PTZ-axis
    // capabilities; the other ops return an empty result. Throws r_ptz_error.
    // One camera's commands run one at a time; they don't wait on interrogation
    // (r_onvif_provider::ptz_control).
    R_API r_ptz_result ptz_control(
        const std::string& ipv4,
        const std::string& xaddrs,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        const r_ptz_command& cmd,
        r_utils::r_nullable<int> onvif_port = r_utils::r_nullable<int>(),
        r_utils::r_nullable<std::string> onvif_protocol = r_utils::r_nullable<std::string>()
    );

    // Read or set a camera's picture flip (r_onvif_provider::imaging_control). Throws r_ptz_error.
    R_API r_onvif::onvif_video_flip imaging_control(
        const std::string& ipv4,
        const std::string& xaddrs,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        const r_imaging_command& cmd,
        r_utils::r_nullable<int> onvif_port = r_utils::r_nullable<int>(),
        r_utils::r_nullable<std::string> onvif_protocol = r_utils::r_nullable<std::string>()
    );

    // Whether a camera's stored login may reboot it, and rebooting it (r_onvif_provider::check_reboot_support and
    // reboot_camera). Neither throws.
    R_API r_onvif::reboot_check check_reboot_support(
        const std::string& ipv4,
        const std::string& xaddrs,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        r_utils::r_nullable<int> onvif_port = r_utils::r_nullable<int>(),
        r_utils::r_nullable<std::string> onvif_protocol = r_utils::r_nullable<std::string>()
    );
    R_API r_onvif::reboot_result reboot_camera(
        const std::string& ipv4,
        const std::string& xaddrs,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        r_utils::r_nullable<int> onvif_port = r_utils::r_nullable<int>(),
        r_utils::r_nullable<std::string> onvif_protocol = r_utils::r_nullable<std::string>()
    );

    // Set a camera's clock to this computer's (r_onvif_provider::sync_camera_time). Throws r_ptz_error.
    R_API r_onvif::onvif_time_sync sync_camera_time(
        const std::string& ipv4,
        const std::string& xaddrs,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        r_utils::r_nullable<int> onvif_port = r_utils::r_nullable<int>(),
        r_utils::r_nullable<std::string> onvif_protocol = r_utils::r_nullable<std::string>()
    );

    R_API void interrogate_camera(
        const std::string& camera_name,
        const std::string& ipv4,
        const std::string& xaddrs,
        const std::string& address,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        const std::string& preferred_profile_token = "",
        r_utils::r_nullable<int> onvif_port = r_utils::r_nullable<int>(),
        r_utils::r_nullable<std::string> onvif_protocol = r_utils::r_nullable<std::string>()
    );

    // The camera's main profile (its onvif_profile_token, else its largest) and the profiles that could be its
    // substream, best first (r_onvif::substream_candidates), for the settings to offer. Throws when the camera can't
    // be asked.
    R_API r_substream_candidate_list list_substream_candidates(
        const r_camera& camera,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password
    );

    // Looks for the camera's substream among its ONVIF profiles (r_disco::find_substream) and records the outcome on
    // `camera`: substream_set when found, substream_clear with the reason when not, including when the camera can't
    // be asked. Nothing is saved; the caller does that. main_width/main_height are main's picture size (see
    // main_picture_size), 0 when unknown (the profile's own size is used). With only_profile_token, that profile is
    // the only candidate. Blocks while it probes (up to SUBSTREAM_MAX_PROBES streams), so call it off the UI thread.
    // A camera held for a different device at its address isn't asked: `camera` stays as it is, and the reason says so.
    R_API r_substream_choice find_camera_substream(
        r_camera& camera,
        r_utils::r_nullable<std::string> username,
        r_utils::r_nullable<std::string> password,
        uint16_t main_width,
        uint16_t main_height,
        const std::string& only_profile_token = ""
    );

    // Drops what the agent remembers of a camera that was removed, its unconfirmed address included.
    R_API void forget(const std::string& id);

    // One discovery pass: of the devices it heard, passes on (apply_discovered_changes) each that is new, or whose
    // config isn't the one last passed on for its id. What the 60 s discovery calls with what answered.
    R_API void process_discovered(const std::vector<r_stream_config>& devices);

    // A whole pass over the devices it heard: process_discovered, recheck_held_moves, note_missing_macs,
    // check_stored_addresses and ask_for_stream_addresses.
    R_API void take_pass(const std::vector<r_stream_config>& heard);

    // Returns once no camera is being asked in the background. For tests.
    R_API void wait_for_questions();

    // A found camera's row was dropped to make room for another (r_devices, MAX_DISCOVERED_CAMERAS). Its config is
    // forgotten at the next pass, so if the camera is still out there that pass reports it again; without this it
    // would stay unlisted until its config changed or a restart. Only notes the id, so it is safe on any thread,
    // r_devices' own included.
    R_API void discovered_camera_dropped(const std::string& id);

    // How many cameras' configs are remembered as passed on.
    R_API size_t remembered_configs();

private:
    std::pair<r_utils::r_nullable<std::string>, r_utils::r_nullable<std::string>> _get_credentials(const std::string& id);
    bool _is_recording(const std::string& id);
    void _entry_point();
    void _process_new_or_changed_streams_configs();
    void _process_discovered_locked(const std::vector<r_stream_config>& devices);

    // What a pass does with the devices it heard, in order. Under _device_config_hashes_mutex.
    void _take_pass_locked(const std::vector<r_stream_config>& heard);

    // Spawns (if eligible and not already in flight) a worker that
    // re-interrogates the given assigned camera in the background and either
    // saves the refreshed config or sets a camera alert when the change is
    // not safe to auto-apply.
    void _maybe_schedule_reinterrogation(const r_stream_config& new_sc);
    void _do_reinterrogation(const r_stream_config& discovered_sc, r_camera stored,
                             const std::shared_ptr<r_onvif::r_onvif_interrupt>& interrupt);

    // Assigned cameras as reported by the host (empty if no callback wired).
    // Called by r_onvif_provider (friend) to drive unicast self-heal.
    std::vector<r_camera> _get_assigned_cameras();

    std::thread _th;
    // Atomic so the discovery sweep's should_continue predicate reliably observes
    // stop() flipping this to false from another thread (and so the read isn't a
    // data race with that write).
    std::atomic<bool> _running;
    std::unique_ptr<r_onvif_provider> _onvif_provider;
    changed_streams_cb _changed_streams_cb;
    std::string _top_dir;
    r_utils::r_timer _timer;
    std::mutex _device_config_hashes_mutex;
    std::map<std::string, std::string> _device_config_hashes;
    std::mutex _dropped_mutex;
    std::vector<std::string> _dropped;
    // Serializes the on-demand ONVIF operations (get_camera_profiles /
    // interrogate_camera) which can now be driven concurrently by the desktop
    // "Record" wizard thread and the web server's measure-camera worker. The
    // 60s discovery poll() and the background re-interrogation don't take it,
    // so neither is ever stalled by this.
    std::mutex _interrogation_mutex;
    credential_cb _credential_cb;
    is_recording_cb _is_recording_cb;
    receiving_video_cb _receiving_video_cb;
    camera_lookup_cb _camera_lookup_cb;
    save_camera_cb _save_camera_cb;
    camera_alert_cb _camera_alert_cb;
    assigned_cameras_cb _assigned_cameras_cb;

    // Per-camera state for the background re-interrogation worker.
    // `in_flight` blocks a second worker from spawning while one is running.
    // `next_attempt` honors exponential backoff on persistent failures.
    // `moved_to`: the new address the camera was followed to, until it has answered there: it's asked although its
    // stream address names that address. `answered_at`: the address it last answered at; a stream address that
    // names another host all the same is the camera's own doing, and it isn't asked again while it stays there.
    struct _reinterrogation_state
    {
        bool in_flight {false};
        std::string moved_to;
        std::string answered_at;
        int64_t misfit_since_ms {-1};  // since when its answers don't fit what's stored; -1 when they do (_misfit_ms)
        int attempt_count {0};
        int64_t next_attempt_ms {0};   // _steady_ms()
    };
    int64_t _steady_ms() const;
    // Notes that a camera's answer doesn't fit what's stored for it. For how long that's been so since it moved or last
    // fitted: 0 the first time.
    int64_t _misfit_ms(const std::string& id);
    std::mutex _reinterrogation_mutex;
    std::map<std::string, _reinterrogation_state> _reinterrogation_state_by_id;
    // The workers that ask cameras, each by what cuts it short. They use the agent and the host's callbacks: stop() lets
    // none start, cuts them short, and waits until all are done. Under _reinterrogation_mutex.
    std::set<std::shared_ptr<r_onvif::r_onvif_interrupt>> _workers;
    bool _workers_stop {false};
    std::condition_variable _workers_cv;

    // Address changes for assigned cameras (see r_camera_move.h).
    struct _held_move
    {
        r_stream_config discovered;
        std::string hash;
        r_camera_move move;
    };
    camera_move_cb _camera_move_cb;
    address_check_cb _address_check_cb;
    // Cameras held for a different device at their address, with the MAC seen; and when each was last read. Under
    // _moves_mutex.
    struct _address_hold
    {
        r_address_check check;
        std::string seen_mac;
    };
    std::map<std::string, _address_hold> _address_holds;
    std::map<std::string, int64_t> _address_check_tries;
    // The holds are kept in config/address_holds.json: written after each change, in the order they were made.
    std::mutex _address_hold_save_mutex;
    void _save_address_holds();
    mac_lookup _mac_lookup;
    interrogate_fn _interrogate;
    find_profile_fn _find_profile;
    clock_ms _clock_ms;
    int64_t _now() const;
    mutable std::mutex _moves_mutex;
    std::map<std::string, _held_move> _held_moves;
    std::map<std::string, r_camera_move> _followed_moves;
    std::atomic<bool> _follow_unverified_moves {false};
    // Cameras followed without pausing while no MAC was on file: id -> that address (load_unconfirmed_addresses).
    // Kept across restarts; under _moves_mutex.
    std::map<std::string, std::string> _unconfirmed_addresses;
    // When note_missing_macs last failed to read a camera's MAC (the agent's clock, ms); under _moves_mutex.
    std::map<std::string, int64_t> _mac_note_tries;
    // Notes a MAC-less camera's MAC at its stored address, unless that address is unconfirmed; true when it did.
    bool _note_mac(const std::string& id);
    // Records (ipv4) or ends (empty) a camera's unconfirmed address, and saves the list when it changed.
    void _set_unconfirmed_address(const std::string& id, const std::string& ipv4);
    // Held from a change to the list through its write, so two changes at once are written in the order they were
    // made and the file never ends with the older list. Taken before _moves_mutex, which the write doesn't hold.
    std::mutex _unconfirmed_save_mutex;
    // A dismissed move's new address, per camera: not raised again.
    std::map<std::string, std::string> _dismissed_moves;
    void _notify_move(const std::string& id, const r_utils::r_nullable<r_camera_move>& move);
    // A person confirmed the move: the camera's MAC becomes the one seen at the new address (none when it
    // can't be read there, so it's noted again at the confirmed address), then the move is followed.
    void _confirm(const std::string& id, _held_move held);
    void _follow(const std::string& id, _held_move held, const std::string& why);
    // The camera's stream addresses that name its stored address name `ipv4` instead, so its recording can go on there
    // before the camera has been asked.
    void _move_stream_addresses(const std::string& id, const std::string& ipv4);
    // Ends the camera's address hold, if it has one: the camera isn't at that address any more.
    void _drop_address_hold(const std::string& id);
};

}

#endif
