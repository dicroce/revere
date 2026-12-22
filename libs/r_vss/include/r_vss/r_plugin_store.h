#ifndef _r_vss_r_plugin_store_h
#define _r_vss_r_plugin_store_h

#include "r_vss/r_plugin_catalog.h"
#include "r_vss/r_plugin_installer.h"
#include "r_vss/r_plugin_setup.h"
#include "r_utils/r_macro.h"
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace r_vss
{

// The Store page's engine, for the desktop and web UIs: the plugins a release's catalog
// offers (r_plugin_catalog.h), what state each is in, and installing, removing and undoing a
// removal. Like r_cloud_install, work runs in the background and the UIs poll status().
//
// Nothing is requested until open() is called (the page being opened). Entries come only from
// the catalog: nothing is built in, so a plugin the release leaves out is never listed.

enum class r_store_load
{
    not_opened,   // open() hasn't been called: no request has gone out
    loading,      // the catalog is being fetched
    ready,        // entries is the catalog's
    unavailable   // no catalog: unavailable_kind and unavailable_detail say why
};

// "not_opened", "loading", ... for status JSON.
R_API const char* store_load_name(r_store_load load);

// What the page says, in plain words, for a failed catalog fetch (plugin_install_name()'s kind) and for a failed
// install (also "load_failed"); the same in both UIs. An unknown kind gets a general line.
R_API std::string store_unavailable_text(const std::string& kind);
R_API std::string store_error_text(const std::string& kind);

struct r_store_entry
{
    r_catalog_entry entry;
    r_plugin_state state {r_plugin_state::not_installed};   // a link entry is always not_installed
    std::string state_detail;       // why a plugin that needs updating or failed its check isn't loaded
    std::string installed_version;  // the loaded plugin's own version; empty if it isn't loaded or reports none
    bool installing {false};        // this entry's install is running
    bool needs_terms {false};       // installing it must wait for its terms (a new or higher terms_version)
    // The last install of this entry's failure, until another starts or it succeeds; empty kind if none.
    std::string error_kind;         // plugin_install_name(), or "load_failed"
    std::string error_detail;
    // What may be done now. A link entry has none: the UI opens its url.
    bool can_install {false};       // not installed, or failed its check (a reinstall)
    bool can_update {false};        // needs updating
    bool can_remove {false};        // installed, or found but not loaded, and removable from here
    bool can_undo {false};          // removal_pending
    // A plugin that needs updating but waits for the person: "terms" (its terms version changed) or "more" (the new
    // version asks for more than the installed one had). Empty otherwise.
    std::string update_blocked;
};

struct r_store_status
{
    r_store_load load {r_store_load::not_opened};
    std::string unavailable_kind;     // plugin_install_name() of the failed fetch
    std::string unavailable_detail;
    std::string release_version;      // the release the catalog came from, when ready
    std::string dev_warning;          // a dev build installs from a release, for testing; empty for a release build
    bool can_install_build {false};   // a release build, or a dev build with a release version
    bool restart_needed {false};      // a removal is pending: it takes effect at the next start
    // Updated by itself at start (auto_update()), for the page to say once: "Revere Cloud, from release v0.0.44".
    std::vector<std::string> auto_updated;
    std::vector<r_store_entry> entries;
};

// Whether a plugin's new manifest asks for more than the one installed: what a manifest declares of what the plugin
// needs from revere or may be told to do. Two things are compared. The plugin interface it was built for (plugin_api):
// a later one asks for more. And its setup declaration (r_plugin_setup.h): the new one asks for more when it has a
// setting, a group field or an action the installed one hadn't; when something the cloud couldn't change now can
// ("remote" went from false to true) or an action that asked first no longer does; when a limit of a setting or an
// action's value changed at all (a changed limit waits for the person, narrower or not); or when the setup_api is
// another one. A name, a help line or a status flag never counts, and neither does a setting or action that is gone.
// A manifest that can't be read, or no installed one to compare with, asks for more too: nothing shows it doesn't.
R_API bool manifest_asks_for_more(const std::string& installed_manifest_json, const std::string& new_manifest_json);

// The same for Revere Cloud, which the person already uses, except for three things. A new setting counts only if the
// cloud can change it ("remote", or a group with such a field): one that is only for the person at the recorder gives
// nobody else a say. The plugin interface doesn't count: this revere has to support it anyway
// (check_plugin_manifest()). And no installed manifest (null: a copy from an installer older than manifests) counts as
// one that declared nothing. Actions, and everything the cloud can change, still ask.
R_API bool cloud_manifest_asks_for_more(const std::string* installed_manifest_json, const std::string& new_manifest_json);

// Whether entry's plugin in release_version asks for more than the installed copy, for deps::asks_for_more. The new
// manifest is downloaded and must pass check_plugin_manifest() first: one that doesn't asks for more, whatever it says.
// Which plugin is Revere Cloud goes by the entry's id, in the catalog the release key signed, never by a file's name.
// The installed manifest is the one beside the copy that was skipped (which can sit beside revere itself), else in
// user_dir. Throws if a download fails: nothing is known then.
R_API bool catalog_update_asks_for_more(const r_catalog_entry& entry,
                                        const std::string& release_version,
                                        const std::vector<r_skipped_system_plugin>& skipped,
                                        const std::string& user_dir,
                                        const r_plugin_fetch& fetch,
                                        const std::vector<std::string>& trusted_keys,
                                        const std::string& platform,
                                        const std::string& arch);

// The setup half of that, on declarations already read: whether `now` asks for more than `was` (see above). With
// local_settings_may_be_new, a new setting the cloud can't change doesn't count (cloud_manifest_asks_for_more()).
R_API bool setup_asks_for_more(const r_plugin_setup& was, const r_plugin_setup& now, bool local_settings_may_be_new = false);

class r_plugin_store
{
public:
    // What it works with, as functions so tests can give fakes.
    struct deps
    {
        std::string user_dir;      // the user plugin folder (r_system_plugin_host::user_plugin_dir())
        std::string terms_path;    // where accepted terms are kept (r_plugin_terms)
        bool release_build {false};
        std::string revere_version;
        std::string dev_base_version;   // a dev build's release_base_version(); empty for a release build
        std::function<r_catalog_fetch_result()> fetch_catalog;   // fetch_plugin_catalog
        std::function<r_plugin_install_result(const r_catalog_entry&, const std::string& release_version, const std::string& dir)> install;   // install_catalog_plugin
        std::function<bool(const std::string& path, std::string& why)> load;      // r_system_plugin_host::load_and_start
        std::function<std::vector<std::string>()> loaded;                         // get_loaded_plugins
        std::function<std::vector<r_skipped_system_plugin>()> skipped;            // get_skipped_plugins
        std::function<bool(const std::string& name)> can_remove;                        // can_uninstall
        std::function<bool(const std::string& name, std::string& why, const r_uninstall_mark& mark)> mark_remove;   // mark_for_uninstall
        std::function<bool(const std::string& name)> is_enabled;                        // is_plugin_enabled
        std::function<void(const std::string& name, bool enabled)> set_enabled;         // set_plugin_enabled
        // Revere Cloud's own install (the older route) is running: an install here waits. Optional.
        std::function<bool()> other_install_running;
        // A terms version accepted before the store kept them (Revere Cloud's own terms file), by plugin id; 0 if none.
        std::function<uint32_t(const std::string& id)> legacy_terms;
        // Whether the plugin version in release_version would ask for more than the installed copy had (see
        // manifest_asks_for_more()). It may use the network, so it is asked from the background threads only, never under
        // the store's lock; a plugin that does waits for the person. It throws if it couldn't find out: auto_update()
        // then tries again later. Optional: none given, none asks for more.
        std::function<bool(const r_catalog_entry& entry, const std::string& release_version)> asks_for_more;
        // A loaded plugin's own version (get_plugin_version); optional.
        std::function<std::string(const std::string& name)> plugin_version;
        // The first wait before auto_update() tries again after a failure, doubled up to max_backoff_ms.
        int64_t first_backoff_ms {60 * 1000};
        int64_t max_backoff_ms {6 * 60 * 60 * 1000};
    };

    R_API explicit r_plugin_store(const deps& d);
    R_API ~r_plugin_store();   // waits for what runs

    r_plugin_store(const r_plugin_store&) = delete;
    r_plugin_store& operator=(const r_plugin_store&) = delete;

    // The page was opened: fetches the catalog in the background (again, if it was fetched
    // before: the page shows what the release offers now). Does nothing while a fetch runs.
    R_API void open();

    R_API r_store_status status() const;

    // Installs, updates or reinstalls a plugin entry in the background, and loads it with no
    // restart. accepted_terms_version is the entry's terms_version the person accepted (0 if
    // none was shown); it's recorded. False, with why, if it can't start: the catalog isn't
    // ready, the id isn't in it, it's a link entry, this build can't install, it's installed,
    // removal is pending, another install is running, or its terms are not accepted.
    R_API bool install(const std::string& id, uint32_t accepted_terms_version, std::string& why);

    // Marks an installed (or found but not loaded) plugin to be removed at the next start; nothing
    // is unloaded now. False, with why, if it can't: not in the catalog, not removable from here, or the mark failed.
    R_API bool remove(const std::string& id, std::string& why);

    // Takes the mark back, before the restart. False, with why, if none is there.
    R_API bool undo_remove(const std::string& id, std::string& why);

    // At start, after the plugins are loaded: a plugin that is found but needs updating (built for another
    // revere) is updated by itself from its catalog entry, in the background, when its terms are
    // accepted at their current version. Never installs a plugin that isn't there, and a changed terms
    // version waits for the person. Does nothing unless some plugin needs updating, so no request goes out then.
    R_API void auto_update();

    // Whether an install (a person's, or an automatic update) is running now.
    R_API bool installing() const;

    // Whether auto_update() may still update the catalog entry `id` by itself: it is fetching the catalog, working
    // through it, or installing. A UI that would ask the person to update that plugin waits while this is true, so
    // they aren't asked about an update that then happens anyway. False once this try has left the plugin for the
    // person (its terms changed, or the new version asks for more), failed to install it, or ended; and false between
    // tries, while a failure waits out its backoff.
    R_API bool auto_updating(const std::string& id) const;

    // The plugins that are found but not loaded because they need updating (built for another revere): what the
    // UIs badge and what a plugin's status line says ("Not running: needs an update"). Needs no catalog, so no request.
    R_API std::vector<std::string> not_running() const;

private:
    bool _can_install_build() const;
    bool _needs_terms(const r_catalog_entry& e) const;
    r_plugin_state _state_of_locked(const r_catalog_entry& e, std::string& detail) const;
    void _run_fetch();
    void _recover_previous();
    void _run_install(r_catalog_entry entry, std::string release_version);
    void _run_auto_update();
    bool _undo_locked(const r_catalog_entry& entry, std::string& why);
    // Installs and loads one entry, returning the failure kind and detail (empty kind if it worked).
    void _do_install(const r_catalog_entry& entry, const std::string& release_version, std::string& kind, std::string& detail);

    deps _deps;
    mutable std::mutex _lock;
    r_plugin_terms _terms;
    r_store_load _load {r_store_load::not_opened};
    std::string _unavailable_kind;
    std::string _unavailable_detail;
    r_catalog_fetch_result _fetched;
    std::string _installing_id;   // empty when no install runs
    struct failure { std::string id; std::string kind; std::string detail; };
    std::vector<failure> _failures;
    std::string _installed_release;
    std::vector<std::string> _asks_more;   // ids whose update asks for more, worked out where the catalog is fetched
    std::vector<std::string> _auto_updated;
    bool _auto_working {false};            // auto_update() is in a try, not waiting to retry and not done
    std::vector<std::string> _auto_left;   // ids this try won't update by itself: left for the person, or failed
    bool _stop {false};
    std::condition_variable _wake;
    std::thread _fetch_thread;
    std::thread _install_thread;
    std::thread _auto_thread;
};

}

#endif
