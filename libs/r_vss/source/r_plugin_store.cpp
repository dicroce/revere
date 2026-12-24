#include "r_vss/r_plugin_store.h"
#include "r_vss/r_cloud_install.h"
#include "r_vss/r_plugin_manifest.h"
#include "r_utils/r_file.h"
#include "r_utils/r_logger.h"
#include <algorithm>
#include <chrono>
#include <filesystem>

using namespace r_vss;
using namespace r_utils;
using namespace std;
namespace fs = std::filesystem;

const char* r_vss::store_load_name(r_store_load load)
{
    switch(load)
    {
        case r_store_load::not_opened: return "not_opened";
        case r_store_load::loading: return "loading";
        case r_store_load::ready: return "ready";
        case r_store_load::unavailable: return "unavailable";
    }
    return "unknown";
}

string r_vss::store_unavailable_text(const string& kind)
{
    if(kind == "download_failed")
        return "Couldn't reach the plugin list.";
    if(kind == "not_available")
        return "No plugins are offered for this system.";
    if(kind == "check_failed")
        return "The plugin list didn't pass verification, so it isn't shown.";
    return "Plugins aren't available right now.";
}

string r_vss::store_error_text(const string& kind)
{
    if(kind == "download_failed")
        return "Couldn't download";
    if(kind == "check_failed")
        return "Didn't pass verification, nothing was installed";
    if(kind == "not_available")
        return "Not available for this system";
    if(kind == "write_failed")
        return "Couldn't be saved on this computer";
    if(kind == "load_failed")
        return "Installed, but it wouldn't start";
    return "Couldn't be installed";
}

// A plugin is named by its file's name without the extension, as get_loaded_plugins() names it.
static string _plugin_name(const r_catalog_entry& e)
{
    auto stem = fs::u8path(e.file).stem().u8string();
    return string(stem.begin(), stem.end());
}

static string _entry_path(const string& dir, const r_catalog_entry& e)
{
    auto p = (fs::u8path(dir) / fs::u8path(e.file)).u8string();
    return string(p.begin(), p.end());
}

namespace
{

bool value_limits_same(const r_setup_value& a, const r_setup_value& b)
{
    if(a.type != b.type || a.type_name != b.type_name)
        return false;
    if(a.options_from_state != b.options_from_state || a.multiple != b.multiple || a.max_choices != b.max_choices)
        return false;
    if(a.options.size() != b.options.size())
        return false;
    // The same options in any order; a name is only for showing.
    for(const auto& o : b.options)
    {
        bool found = false;
        for(const auto& p : a.options)
            found = found || p.value == o.value;
        if(!found)
            return false;
    }
    if(a.max_length != b.max_length || a.pattern != b.pattern || a.format != b.format)
        return false;
    return a.has_min == b.has_min && a.has_max == b.has_max && a.has_step == b.has_step &&
           (!a.has_min || a.min == b.min) && (!a.has_max || a.max == b.max) && (!a.has_step || a.step == b.step);
}

bool setting_asks_more(const r_setup_setting& was, const r_setup_setting& now)
{
    if(was.scope != now.scope || !value_limits_same(was, now))
        return true;
    if(!was.remote && now.remote)
        return true;
    if(now.type == r_setup_type::group)
    {
        if(was.max_items != now.max_items)
            return true;
        for(const auto& f : now.fields)
        {
            const r_setup_setting* old = nullptr;
            for(const auto& g : was.fields)
                if(g.id == f.id)
                    old = &g;
            if(!old || setting_asks_more(*old, f))
                return true;
        }
    }
    return false;
}

// Whether the cloud can change any of it.
bool cloud_can_change(const r_setup_setting& s)
{
    return s.remote || any_of(s.fields.begin(), s.fields.end(), [](const r_setup_setting& f) { return f.remote; });
}

constexpr size_t MAX_MANIFEST_BYTES = 64 * 1024;
constexpr size_t MAX_SIGNATURE_BYTES = 1024;

}

bool r_vss::setup_asks_for_more(const r_plugin_setup& was, const r_plugin_setup& now, bool local_settings_may_be_new)
{
    // The same declaration, word for word: nothing changed, whatever its version.
    if(!was.json.empty() && was.json == now.json && was.api == now.api)
        return false;
    // A declaration this revere doesn't understand, or for another setup_api major, can't be compared: whatever it
    // holds (an unknown major is kept with no settings or actions), it asks for more. Before the emptiness check below.
    if(!was.understood || !now.understood || (was.api >> 16) != (now.api >> 16))
        return true;
    // Nothing to set and nothing to do: nothing asked.
    if(now.settings.empty() && now.actions.empty())
        return false;
    for(const auto& s : now.settings)
    {
        const auto* old = was.find_setting(s.id);
        if(!old && local_settings_may_be_new && !cloud_can_change(s))
            continue;
        if(!old || setting_asks_more(*old, s))
            return true;
    }
    for(const auto& a : now.actions)
    {
        const auto* old = was.find_action(a.id);
        if(!old || old->scope != a.scope || (!old->remote && a.remote) || (!old->confirm.empty() && a.confirm.empty()) ||
           (a.takes_value && (!old->takes_value || !value_limits_same(old->value, a.value))))
            return true;
    }
    return false;
}

bool r_vss::manifest_asks_for_more(const string& installed_manifest_json, const string& new_manifest_json)
{
    try
    {
        auto now = parse_plugin_manifest(new_manifest_json);
        auto was = parse_plugin_manifest(installed_manifest_json);
        if(now.plugin_api > was.plugin_api)
            return true;
        if(!now.has_setup)
            return false;   // no declaration: nothing asked
        // A declaration where there was none asks for all it declares.
        if(!was.has_setup)
            return !now.setup.understood || !now.setup.settings.empty() || !now.setup.actions.empty();
        return setup_asks_for_more(was.setup, now.setup);
    }
    catch(const exception&)
    {
        return true;
    }
}

bool r_vss::cloud_manifest_asks_for_more(const string* installed_manifest_json, const string& new_manifest_json)
{
    try
    {
        auto now = parse_plugin_manifest(new_manifest_json);
        // What a copy without a declaration declared: nothing, in the new one's terms.
        r_plugin_setup was;
        was.api = now.setup.api;
        was.understood = true;
        if(installed_manifest_json)
        {
            auto installed = parse_plugin_manifest(*installed_manifest_json);
            if(installed.has_setup)
                was = installed.setup;
        }
        return now.has_setup && setup_asks_for_more(was, now.setup, true);
    }
    catch(const exception&)
    {
        return true;
    }
}

bool r_vss::catalog_update_asks_for_more(const r_catalog_entry& entry,
                                         const string& release_version,
                                         const vector<r_skipped_system_plugin>& skipped,
                                         const string& user_dir,
                                         const r_plugin_fetch& fetch,
                                         const vector<string>& trusted_keys,
                                         const string& platform,
                                         const string& arch)
{
    auto assets = catalog_entry_assets(release_version, entry);
    auto manifest_bytes = fetch(assets.manifest_url, MAX_MANIFEST_BYTES);
    auto signature_bytes = fetch(assets.signature_url, MAX_SIGNATURE_BYTES);
    string fresh(manifest_bytes.begin(), manifest_bytes.end());
    r_plugin_manifest manifest;
    auto check = check_plugin_manifest(fresh, string(signature_bytes.begin(), signature_bytes.end()), entry.file, release_version,
                                       trusted_keys, platform, arch, manifest);
    if(!check.ok())
    {
        R_LOG_WARNING("Plugin %s: its new manifest failed its check (%s): %s", entry.id.c_str(), plugin_check_name(check.status), check.detail.c_str());
        return true;
    }

    auto path = _entry_path(user_dir, entry);
    for(const auto& sk : skipped)
    {
        if(sk.name == _plugin_name(entry) && !sk.path.empty())
            path = sk.path;
    }
    const bool is_revere_cloud = entry.id == REVERE_CLOUD_CATALOG_ID;
    auto installed_path = plugin_manifest_path(path);
    if(!r_fs::file_exists(installed_path))
        return !is_revere_cloud || cloud_manifest_asks_for_more(nullptr, fresh);
    auto bytes = r_fs::read_file(installed_path);
    string installed(bytes.begin(), bytes.end());
    return is_revere_cloud ? cloud_manifest_asks_for_more(&installed, fresh) : manifest_asks_for_more(installed, fresh);
}

r_plugin_store::r_plugin_store(const deps& d) :
    _deps(d),
    _terms(d.terms_path)
{
    _recover_previous();
}

// An update that was cut short (a crash, a power cut) can leave <file>.previous copies of the plugin's files beside
// them. One whose original is there is stale and goes; one whose original is missing is the plugin as it was, and is
// put back.
void r_plugin_store::_recover_previous()
{
    error_code ec;
    if(_deps.user_dir.empty() || !fs::is_directory(fs::u8path(_deps.user_dir), ec))
        return;
    vector<fs::path> found;
    for(const auto& item : fs::directory_iterator(fs::u8path(_deps.user_dir), ec))
    {
        if(item.is_regular_file(ec) && item.path().extension() == ".previous")
            found.push_back(item.path());
    }
    for(const auto& prev : found)
    {
        auto original = prev;
        original.replace_extension();   // drops ".previous"
        if(fs::exists(original, ec))
            fs::remove(prev, ec);
        else
        {
            fs::rename(prev, original, ec);
            R_LOG_WARNING("Plugin file %s was missing; restored it from the copy an interrupted update left", original.string().c_str());
        }
    }
}

r_plugin_store::~r_plugin_store()
{
    {
        lock_guard<mutex> g(_lock);
        _stop = true;
    }
    _wake.notify_all();
    if(_fetch_thread.joinable())
        _fetch_thread.join();
    if(_install_thread.joinable())
        _install_thread.join();
    if(_auto_thread.joinable())
        _auto_thread.join();
}

// Whether installing entry waits for its terms: it has a terms version, and neither r_plugin_terms nor an earlier
// record of the same acceptance (legacy_terms: Revere Cloud's own terms file) has accepted that version.
bool r_plugin_store::_needs_terms(const r_catalog_entry& e) const
{
    if(e.terms_version == 0)
        return false;
    uint32_t legacy = _deps.legacy_terms ? _deps.legacy_terms(e.id) : 0;
    return max(_terms.accepted_version(e.id), legacy) < e.terms_version;
}

// A dev build (a base version and not a release) may install too, for testing.
bool r_plugin_store::_can_install_build() const
{
    return _deps.release_build || !_deps.dev_base_version.empty();
}

r_plugin_state r_plugin_store::_state_of_locked(const r_catalog_entry& e, string& detail) const
{
    return plugin_entry_state(e,
                              _deps.loaded ? _deps.loaded() : vector<string>(),
                              _deps.skipped ? _deps.skipped() : vector<r_skipped_system_plugin>(),
                              _deps.user_dir, detail);
}

void r_plugin_store::open()
{
    lock_guard<mutex> g(_lock);
    if(_load == r_store_load::loading)
        return;
    if(!_deps.fetch_catalog)
        return;
    if(_fetch_thread.joinable())
        _fetch_thread.join();   // the last fetch's thread, already done
    _load = r_store_load::loading;
    _fetch_thread = std::thread(&r_plugin_store::_run_fetch, this);
}

void r_plugin_store::_run_fetch()
{
    r_catalog_fetch_result r;
    try
    {
        r = _deps.fetch_catalog();
    }
    catch(const exception& e)
    {
        r.status = r_plugin_install::download_failed;
        r.detail = e.what();
    }

    // A release build takes only its own release's catalog, even one that is validly signed: an old catalog
    // served again must not install an older plugin.
    if(r.ok() && _deps.release_build && r.catalog.revere_version != _deps.revere_version)
    {
        r.status = r_plugin_install::check_failed;
        r.check = r_plugin_check::wrong_version;
        r.detail = "the catalog is for release v" + r.catalog.revere_version + ", not this build's";
    }

    // Which plugins that need an update would ask for more: worked out here, where the network may be used, not under the lock.
    vector<string> asks_more;
    if(r.ok() && _deps.asks_for_more)
    {
        for(const auto& e : r.catalog.plugins)
        {
            if(e.type != r_catalog_entry_type::plugin)
                continue;
            string detail;
            r_plugin_state state;
            {
                lock_guard<mutex> g(_lock);
                state = _state_of_locked(e, detail);
            }
            if(state != r_plugin_state::needs_update)
                continue;
            try
            {
                if(_deps.asks_for_more(e, r.release_version))
                    asks_more.push_back(e.id);
            }
            catch(const exception& ex)
            {
                // Not known now: the page doesn't say that it asks for more.
                R_LOG_INFO("What the new version of plugin %s asks for isn't known: %s", e.id.c_str(), ex.what());
            }
        }
    }

    lock_guard<mutex> g(_lock);
    if(r.ok())
    {
        _asks_more = std::move(asks_more);
        _fetched = std::move(r);
        _load = r_store_load::ready;
        _unavailable_kind.clear();
        _unavailable_detail.clear();
    }
    else
    {
        _unavailable_kind = plugin_install_name(r.status);
        _unavailable_detail = r.detail;
        _load = r_store_load::unavailable;
    }
}

r_store_status r_plugin_store::status() const
{
    lock_guard<mutex> g(_lock);
    r_store_status s;
    s.load = _load;
    s.unavailable_kind = _unavailable_kind;
    s.unavailable_detail = _unavailable_detail;
    s.can_install_build = _can_install_build();
    if(!_deps.release_build && !_deps.dev_base_version.empty())
    {
        s.dev_warning = _installed_release.empty()
            ? "Dev build (" + _deps.revere_version + "): plugins install from the newest release at or below v" +
              _deps.dev_base_version + ", for testing. They may not match this build."
            : "Dev build (" + _deps.revere_version + "): a plugin was installed from release v" + _installed_release +
              ", for testing. It may not match this build.";
    }
    if(_load != r_store_load::ready)
        return s;

    s.release_version = _fetched.release_version;
    s.auto_updated = _auto_updated;
    auto skipped = _deps.skipped ? _deps.skipped() : vector<r_skipped_system_plugin>();
    auto loaded = _deps.loaded ? _deps.loaded() : vector<string>();
    for(const auto& e : _fetched.catalog.plugins)
    {
        r_store_entry out;
        out.entry = e;
        if(e.type == r_catalog_entry_type::plugin)
        {
            out.state = plugin_entry_state(e, loaded, skipped, _deps.user_dir, out.state_detail);
            if(out.state == r_plugin_state::installed && _deps.plugin_version)
                out.installed_version = _deps.plugin_version(_plugin_name(e));
            out.installing = (_installing_id == e.id);
            out.needs_terms = _needs_terms(e);
            for(const auto& f : _failures)
                if(f.id == e.id) { out.error_kind = f.kind; out.error_detail = f.detail; }
            bool idle = _installing_id.empty() && _can_install_build();
            out.can_install = idle && (out.state == r_plugin_state::not_installed || out.state == r_plugin_state::failed_check);
            out.can_update = idle && out.state == r_plugin_state::needs_update;
            bool removable = out.state == r_plugin_state::installed || out.state == r_plugin_state::needs_update ||
                             out.state == r_plugin_state::failed_check;
            out.can_remove = removable && _installing_id.empty() && _deps.can_remove && _deps.can_remove(_plugin_name(e));
            out.can_undo = out.state == r_plugin_state::removal_pending;
            if(out.state == r_plugin_state::needs_update)
            {
                if(out.needs_terms)
                    out.update_blocked = "terms";
                else if(find(_asks_more.begin(), _asks_more.end(), e.id) != _asks_more.end())
                    out.update_blocked = "more";
            }
            if(out.state == r_plugin_state::removal_pending)
                s.restart_needed = true;
        }
        s.entries.push_back(std::move(out));
    }
    return s;
}

// The plugin's files as the installer writes them: the plugin, its manifest and its signature.
static vector<string> _plugin_files(const string& dir, const r_catalog_entry& e)
{
    auto path = _entry_path(dir, e);
    return {path, plugin_manifest_path(path), plugin_signature_path(path)};
}

// Copies the plugin's files beside themselves as <file>.previous, before an update touches them. Returns whether
// there was anything to keep.
static bool _keep_previous(const vector<string>& files)
{
    bool any = false;
    error_code ec;
    for(const auto& f : files)
    {
        auto from = fs::u8path(f);
        if(!fs::exists(from, ec))
            continue;
        fs::copy_file(from, fs::u8path(f + ".previous"), fs::copy_options::overwrite_existing, ec);
        if(ec)
            return false;
        any = true;
    }
    return any;
}

static void _restore_previous(const vector<string>& files)
{
    error_code ec;
    for(const auto& f : files)
    {
        auto prev = fs::u8path(f + ".previous");
        if(fs::exists(prev, ec))
            fs::rename(prev, fs::u8path(f), ec);
    }
}

static void _drop_previous(const vector<string>& files)
{
    error_code ec;
    for(const auto& f : files)
        fs::remove(fs::u8path(f + ".previous"), ec);
}

bool r_plugin_store::_undo_locked(const r_catalog_entry& entry, string& why)
{
    auto path = _entry_path(_deps.user_dir, entry);
    auto marker = fs::u8path(plugin_uninstall_marker_path(path));
    error_code ec;
    if(!fs::exists(marker, ec))
    {
        why = entry.name + " isn't set to be removed";
        return false;
    }
    // What the removal remembered, before the mark goes: the plugin runs again as it was.
    auto mark = read_uninstall_mark(path);
    if(!fs::remove(marker, ec) || ec)
    {
        why = "could not take the removal mark back: " + ec.message();
        return false;
    }
    auto name = _plugin_name(entry);
    auto loaded = _deps.loaded ? _deps.loaded() : vector<string>();
    if(_deps.set_enabled && find(loaded.begin(), loaded.end(), name) != loaded.end())
        _deps.set_enabled(name, mark.was_enabled);
    R_LOG_INFO("Removal of plugin %s undone", entry.id.c_str());
    return true;
}

bool r_plugin_store::installing() const
{
    lock_guard<mutex> g(_lock);
    return !_installing_id.empty();
}

bool r_plugin_store::install(const string& id, uint32_t accepted_terms_version, string& why)
{
    // Asked before the lock: Revere Cloud's install asks this store the same under its own lock.
    bool other_running = _deps.other_install_running && _deps.other_install_running();
    lock_guard<mutex> g(_lock);
    if(_load != r_store_load::ready)
    {
        why = "the plugin list isn't loaded";
        return false;
    }
    const r_catalog_entry* entry = _fetched.catalog.find(id);
    if(!entry)
    {
        why = "no plugin '" + id + "' is offered";
        return false;
    }
    if(entry->type != r_catalog_entry_type::plugin)
    {
        why = entry->name + " isn't installed from here";
        return false;
    }
    if(!_can_install_build())
    {
        why = "only a release build of revere, or a dev build with a release version, installs plugins";
        return false;
    }
    if(!_installing_id.empty() || other_running)
    {
        why = "another plugin is being installed";
        return false;
    }
    string detail;
    auto state = _state_of_locked(*entry, detail);
    // Installing over a pending removal is undoing it, then updating if the plugin still needs it: never new files
    // beside a mark that would delete them at the next start.
    if(state == r_plugin_state::removal_pending)
    {
        if(!_undo_locked(*entry, why))
            return false;
        state = _state_of_locked(*entry, detail);
        if(state == r_plugin_state::installed)
            return true;   // it was only removal-pending: undone, running again
    }
    if(state == r_plugin_state::installed)
    {
        why = entry->name + " is already installed";
        return false;
    }
    if(_needs_terms(*entry))
    {
        // The version in front of the person must be this entry's current terms.
        if(accepted_terms_version != entry->terms_version)
        {
            why = "the terms for " + entry->name + " (version " + to_string(entry->terms_version) + ") must be accepted first";
            return false;
        }
        // Recorded before the install starts: an install that fails half-way still has its terms on record.
        string terms_why;
        if(!_terms.accept(entry->id, entry->terms_version, terms_why))
        {
            why = "could not record the terms acceptance: " + terms_why;
            return false;
        }
        R_LOG_INFO("Terms version %u for plugin %s accepted", (unsigned)entry->terms_version, entry->id.c_str());
    }

    if(_install_thread.joinable())
        _install_thread.join();   // the last install's thread, already done
    _installing_id = entry->id;
    _failures.erase(remove_if(_failures.begin(), _failures.end(), [&](const failure& f) { return f.id == entry->id; }), _failures.end());
    _install_thread = std::thread(&r_plugin_store::_run_install, this, *entry, _fetched.release_version);
    return true;
}

void r_plugin_store::_do_install(const r_catalog_entry& entry, const string& release_version, string& kind, string& detail)
{
    auto files = _plugin_files(_deps.user_dir, entry);
    // A plugin that's found but not loaded keeps its old files until the new ones have installed and loaded: a bad
    // update leaves it exactly as it was, skipped with its reason.
    bool kept = _keep_previous(files);
    try
    {
        R_LOG_INFO("Installing plugin %s into %s", entry.id.c_str(), _deps.user_dir.c_str());
        auto r = _deps.install(entry, release_version, _deps.user_dir);
        if(!r.ok())
        {
            kind = plugin_install_name(r.status);
            detail = r.detail;
        }
        else
        {
            {
                lock_guard<mutex> g(_lock);
                _installed_release = r.release_version;
            }
            string why;
            if(!_deps.load(r.path, why))
            {
                kind = "load_failed";
                detail = why;
            }
        }
    }
    catch(const exception& e)
    {
        kind = "download_failed";
        detail = e.what();
    }
    if(kept)
    {
        if(kind.empty())
            _drop_previous(files);
        else
            _restore_previous(files);
    }
}

void r_plugin_store::_run_install(r_catalog_entry entry, string release_version)
{
    string kind, detail;
    _do_install(entry, release_version, kind, detail);
    if(kind.empty())
        R_LOG_INFO("Plugin %s installed and started", entry.id.c_str());
    else
        R_LOG_ERROR("Install of plugin %s failed (%s): %s", entry.id.c_str(), kind.c_str(), detail.c_str());

    lock_guard<mutex> g(_lock);
    if(!kind.empty())
        _failures.push_back({entry.id, kind, detail});
    _installing_id.clear();
}

bool r_plugin_store::remove(const string& id, string& why)
{
    lock_guard<mutex> g(_lock);
    if(_load != r_store_load::ready)
    {
        why = "the plugin list isn't loaded";
        return false;
    }
    const r_catalog_entry* entry = _fetched.catalog.find(id);
    if(!entry || entry->type != r_catalog_entry_type::plugin)
    {
        why = "no plugin '" + id + "' is offered";
        return false;
    }
    if(!_installing_id.empty())
    {
        why = "a plugin is being installed";
        return false;
    }
    string detail;
    auto state = _state_of_locked(*entry, detail);
    if(state == r_plugin_state::removal_pending)
        return true;   // already marked
    if(state == r_plugin_state::not_installed)
    {
        why = entry->name + " isn't installed";
        return false;
    }
    auto name = _plugin_name(*entry);
    if(!_deps.can_remove || !_deps.can_remove(name))
    {
        why = entry->name + " can't be removed from here";
        return false;
    }
    // The mark remembers whether it was enabled (undo puts that back) and where its data is (it goes at the next start).
    r_uninstall_mark mark;
    mark.id = entry->id;
    mark.was_enabled = _deps.is_enabled ? _deps.is_enabled(name) : true;
    mark.data = entry->data;
    if(!_deps.mark_remove(name, why, mark))
        return false;
    // Stopped now, not at the restart: a plugin that looks removed isn't left running for days.
    if(state == r_plugin_state::installed && _deps.set_enabled)
        _deps.set_enabled(name, false);
    return true;
}

bool r_plugin_store::undo_remove(const string& id, string& why)
{
    lock_guard<mutex> g(_lock);
    if(_load != r_store_load::ready)
    {
        why = "the plugin list isn't loaded";
        return false;
    }
    const r_catalog_entry* entry = _fetched.catalog.find(id);
    if(!entry || entry->type != r_catalog_entry_type::plugin)
    {
        why = "no plugin '" + id + "' is offered";
        return false;
    }
    return _undo_locked(*entry, why);
}

vector<string> r_plugin_store::not_running() const
{
    vector<string> names;
    for(const auto& sk : (_deps.skipped ? _deps.skipped() : vector<r_skipped_system_plugin>()))
    {
        if(sk.needs_update())
            names.push_back(sk.name);
    }
    return names;
}

void r_plugin_store::auto_update()
{
    if(!_can_install_build() || !_deps.fetch_catalog)
        return;
    if(not_running().empty())
        return;   // nothing needs updating: no request
    lock_guard<mutex> g(_lock);
    if(_auto_thread.joinable())
        return;   // already running (it ends itself when there's nothing left to try)
    // Set here, not in the thread: auto_updating() is true from the moment this returns.
    _auto_working = true;
    _auto_left.clear();
    _auto_thread = std::thread(&r_plugin_store::_run_auto_update, this);
}

bool r_plugin_store::auto_updating(const string& id) const
{
    lock_guard<mutex> g(_lock);
    return _auto_working && find(_auto_left.begin(), _auto_left.end(), id) == _auto_left.end();
}

void r_plugin_store::_run_auto_update()
{
    int64_t backoff = _deps.first_backoff_ms;
    for(;;)
    {
        bool retry = false;   // a fetch or an install failed: another go after the backoff
        r_catalog_fetch_result c;
        try
        {
            R_LOG_INFO("A plugin needs updating; checking the plugin catalog");
            c = _deps.fetch_catalog();
        }
        catch(const exception& e)
        {
            c.status = r_plugin_install::download_failed;
            c.detail = e.what();
        }
        if(c.ok() && _deps.release_build && c.catalog.revere_version != _deps.revere_version)
        {
            c.status = r_plugin_install::check_failed;
            c.detail = "the catalog is for release v" + c.catalog.revere_version + ", not this build's";
        }
        if(!c.ok())
        {
            R_LOG_INFO("No automatic plugin update yet (%s): %s", plugin_install_name(c.status), c.detail.c_str());
            // Unavailable and not found are not worth retrying soon; only a failed fetch is.
            retry = c.status == r_plugin_install::download_failed;
        }
        else
        {
            for(const auto& e : c.catalog.plugins)
            {
                if(e.type != r_catalog_entry_type::plugin)
                    continue;
                {
                    lock_guard<mutex> g(_lock);
                    if(_stop)
                        return;
                    string detail;
                    // Only a plugin that's found but not loaded; never a new one, and never one marked for removal.
                    if(_state_of_locked(e, detail) != r_plugin_state::needs_update)
                        continue;
                    // A changed terms version waits for the person.
                    if(_needs_terms(e))
                    {
                        R_LOG_INFO("Plugin %s needs updating, but its terms changed: waiting for the Plugins page", e.id.c_str());
                        _auto_left.push_back(e.id);
                        continue;
                    }
                }
                // A new version that asks for more than the installed one had waits too. It may use the network, so it is
                // asked outside the lock. Not known (a download failed) is neither yes nor no: tried again after the backoff.
                bool more = false;
                string unknown;
                try { more = _deps.asks_for_more && _deps.asks_for_more(e, c.release_version); }
                catch(const exception& ex) { unknown = ex.what(); }
                catch(...) { unknown = "unknown error"; }
                {
                    lock_guard<mutex> g(_lock);
                    if(_stop)
                        return;
                    if(!unknown.empty())
                    {
                        R_LOG_INFO("Plugin %s needs updating, but what the new version asks for isn't known yet: %s", e.id.c_str(), unknown.c_str());
                        _auto_left.push_back(e.id);
                        retry = true;
                        continue;
                    }
                    if(more)
                    {
                        if(find(_asks_more.begin(), _asks_more.end(), e.id) == _asks_more.end())
                            _asks_more.push_back(e.id);
                        R_LOG_INFO("Plugin %s needs updating, but the new version asks for more: waiting for the Plugins page", e.id.c_str());
                        _auto_left.push_back(e.id);
                        continue;
                    }
                    if(!_installing_id.empty())
                        continue;   // the person started one
                    _installing_id = e.id;
                    _failures.erase(remove_if(_failures.begin(), _failures.end(), [&](const failure& f) { return f.id == e.id; }), _failures.end());
                }
                // Loaded with the plugin's own enabled flag: one the person disabled stays disabled.
                string kind, detail;
                _do_install(e, c.release_version, kind, detail);
                if(kind.empty())
                    R_LOG_INFO("Plugin %s updated automatically to release v%s", e.id.c_str(), c.release_version.c_str());
                else
                    R_LOG_ERROR("Automatic update of plugin %s failed (%s): %s", e.id.c_str(), kind.c_str(), detail.c_str());
                lock_guard<mutex> g(_lock);
                if(kind.empty())
                    _auto_updated.push_back(e.name + ", from release v" + c.release_version);
                else
                {
                    _failures.push_back({e.id, kind, detail});
                    _auto_left.push_back(e.id);
                    retry = true;
                }
                _installing_id.clear();
            }
        }
        unique_lock<mutex> g(_lock);
        // This try is over: what it didn't update, a person may be asked about (auto_updating()).
        _auto_working = false;
        if(!retry)
            return;
        // Waits, and wakes early only to stop: a failed fetch is retried with a backoff, never in a tight loop.
        if(_wake.wait_for(g, chrono::milliseconds(backoff), [this]() { return _stop; }))
            return;
        backoff = min(backoff * 2, _deps.max_backoff_ms);
        _auto_working = true;
        _auto_left.clear();
    }
}
