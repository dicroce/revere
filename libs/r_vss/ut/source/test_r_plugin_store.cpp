#include "test_r_plugin_store.h"
#include "cloud_update_fixture.h"
#include "plugin_manifest_fixture.h"
#include "r_vss/r_plugin_store.h"
#include "r_vss/r_cloud_install.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_file.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace r_vss;
using namespace r_utils;
using namespace std;
namespace fs = std::filesystem;

REGISTER_TEST_FIXTURE(test_r_plugin_store);

namespace
{

fs::path s_top;

string _read(const fs::path& p)
{
    ifstream f(p, ios::binary);
    stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}

void _write(const fs::path& p, const string& text)
{
    fs::create_directories(p.parent_path());
    ofstream f(p, ios::binary);
    f << text;
}

r_catalog_entry _plugin(const string& id, const string& file, uint32_t terms = 0, vector<string> data = {})
{
    r_catalog_entry e;
    e.id = id;
    e.name = id;
    e.file = file;
    e.plugin = file;
    e.manifest = file + ".json";
    e.signature = file + ".json.sig";
    e.terms_version = terms;
    if(terms)
        e.terms_url = "https://example.com/terms";
    e.data = data;
    return e;
}

r_catalog_entry _link(const string& id)
{
    r_catalog_entry e;
    e.id = id;
    e.name = id;
    e.type = r_catalog_entry_type::link;
    e.url = "https://example.com/" + id;
    return e;
}

// A recorder, as far as the store can tell: what is loaded, skipped and enabled, and the plugin folder.
struct world
{
    mutex lock;
    set<string> loaded;
    vector<r_skipped_system_plugin> skipped;
    map<string, bool> enabled;
    vector<pair<string, bool>> enabled_calls;
    atomic<int> fetches {0};
    atomic<int> installs {0};
    int fetch_failures {0};          // the first this many fetches fail
    bool load_fails {false};
    bool install_fails {false};
    bool ask_more {false};
    string revere_version {"0.0.41"};
    string catalog_version {"0.0.41"};
    vector<r_catalog_entry> entries;
    // An install waits here, when set, until released.
    bool hold_install {false};
    bool release {false};
    condition_variable cv;

    r_plugin_store::deps make(bool release_build = true)
    {
        r_plugin_store::deps d;
        d.user_dir = (s_top / "system_plugins").string();
        d.terms_path = (s_top / "plugin_terms.json").string();
        d.release_build = release_build;
        d.revere_version = revere_version;
        if(!release_build)
            d.dev_base_version = "0.0.41";
        d.first_backoff_ms = 5;
        d.max_backoff_ms = 20;
        d.fetch_catalog = [this]() {
            ++fetches;
            r_catalog_fetch_result r;
            if(fetches <= fetch_failures)
            {
                r.status = r_plugin_install::download_failed;
                r.detail = "no network";
                return r;
            }
            r.status = r_plugin_install::ok;
            r.release_version = catalog_version;
            r.catalog.format = 1;
            r.catalog.platform = "windows";
            r.catalog.arch = "x86_64";
            r.catalog.revere_version = catalog_version;
            r.catalog.plugins = entries;
            return r;
        };
        d.install = [this](const r_catalog_entry& e, const string& rel, const string& dir) {
            ++installs;
            {
                unique_lock<mutex> g(lock);
                if(hold_install)
                    cv.wait(g, [this]() { return release; });
            }
            r_plugin_install_result r;
            if(install_fails)
            {
                r.status = r_plugin_install::check_failed;
                r.detail = "bad";
                return r;
            }
            auto path = (fs::path(dir) / e.file).string();
            _write(path, "new plugin " + e.id);
            _write(path + ".json", "new manifest");
            _write(path + ".json.sig", "new sig");
            r.status = r_plugin_install::ok;
            r.path = path;
            r.release_version = rel;
            return r;
        };
        d.load = [this](const string& path, string& why) {
            if(load_fails)
            {
                why = "won't load";
                return false;
            }
            lock_guard<mutex> g(lock);
            auto stem = fs::path(path).stem().string();
            loaded.insert(stem);
            skipped.erase(remove_if(skipped.begin(), skipped.end(), [&](const r_skipped_system_plugin& s) { return s.name == stem; }), skipped.end());
            return true;
        };
        d.loaded = [this]() { lock_guard<mutex> g(lock); return vector<string>(loaded.begin(), loaded.end()); };
        d.skipped = [this]() { lock_guard<mutex> g(lock); return skipped; };
        d.can_remove = [this](const string& name) { lock_guard<mutex> g(lock); return loaded.count(name) > 0 || any_of(skipped.begin(), skipped.end(), [&](const r_skipped_system_plugin& s) { return s.name == name; }); };
        d.mark_remove = [this](const string& name, string&, const r_uninstall_mark& mark) {
            auto path = (s_top / "system_plugins" / (name + ".dll")).string();
            _write(plugin_uninstall_marker_path(path), uninstall_mark_text(mark));
            return true;
        };
        d.is_enabled = [this](const string& name) { lock_guard<mutex> g(lock); auto it = enabled.find(name); return it == enabled.end() ? true : it->second; };
        d.set_enabled = [this](const string& name, bool on) { lock_guard<mutex> g(lock); enabled[name] = on; enabled_calls.push_back({name, on}); };
        d.asks_for_more = [this](const r_catalog_entry&, const string&) { return ask_more; };
        return d;
    }

    void release_install()
    {
        { lock_guard<mutex> g(lock); release = true; }
        cv.notify_all();
    }
};

r_skipped_system_plugin _skip(const string& name, r_plugin_check status)
{
    r_skipped_system_plugin s;
    s.name = name;
    s.check.status = status;
    return s;
}

template<class F>
bool _until(F done, int ms = 5000)
{
    auto end = chrono::steady_clock::now() + chrono::milliseconds(ms);
    while(chrono::steady_clock::now() < end)
    {
        if(done())
            return true;
        this_thread::sleep_for(chrono::milliseconds(5));
    }
    return done();
}

r_store_status _open(r_plugin_store& store)
{
    store.open();
    RTF_ASSERT(_until([&]() { auto s = store.status(); return s.load == r_store_load::ready || s.load == r_store_load::unavailable; }));
    return store.status();
}

r_store_status _idle(r_plugin_store& store)
{
    RTF_ASSERT(_until([&]() { for(const auto& e : store.status().entries) if(e.installing) return false; return true; }));
    return store.status();
}

const r_store_entry* _find(const r_store_status& s, const string& id)
{
    for(const auto& e : s.entries)
        if(e.entry.id == id)
            return &e;
    return nullptr;
}

// The entries most tests use: cloud (terms 2, data), second, and a link. A plugin's name is its file's name
// without the extension.
void _standard(world& w)
{
    w.entries = {_plugin("cloud", "cloud.dll", 2, {"config/cloud_cfg.json", "cloud/data"}), _plugin("second", "second.dll"), _link("site")};
}

}

void test_r_plugin_store::setup()
{
    s_top = fs::temp_directory_path() / ("test_r_plugin_store_" + to_string(chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(s_top / "system_plugins");
}

void test_r_plugin_store::teardown()
{
    error_code ec;
    fs::remove_all(s_top, ec);
}

void test_r_plugin_store::test_nothing_before_open()
{
    world w;
    _standard(w);
    r_plugin_store store(w.make());
    auto s = store.status();
    RTF_ASSERT(s.load == r_store_load::not_opened);
    RTF_ASSERT(s.entries.empty());
    RTF_ASSERT(w.fetches == 0);
    string why;
    RTF_ASSERT(!store.install("cloud", 2, why));   // the list isn't loaded
    RTF_ASSERT(!why.empty());
    // Nothing needs updating, so a start asks for nothing either.
    store.auto_update();
    RTF_ASSERT(w.fetches == 0);
    RTF_ASSERT(string(store_load_name(r_store_load::loading)) == "loading");
}

void test_r_plugin_store::test_states()
{
    world w;
    w.entries = {_plugin("a", "a.dll"), _plugin("b", "b.dll"), _plugin("c", "c.dll"), _plugin("d", "d.dll"), _plugin("e", "e.dll"), _link("site")};
    w.loaded = {"b", "e"};
    w.skipped = {_skip("c", r_plugin_check::wrong_version), _skip("d", r_plugin_check::bad_signature)};
    _write(s_top / "system_plugins" / "e.dll.uninstall", "uninstall\n");
    r_plugin_store store(w.make());
    auto s = _open(store);
    RTF_ASSERT(s.load == r_store_load::ready);
    RTF_ASSERT(s.release_version == "0.0.41");
    RTF_ASSERT(s.entries.size() == 6);
    RTF_ASSERT(_find(s, "a")->state == r_plugin_state::not_installed && _find(s, "a")->can_install && !_find(s, "a")->can_remove);
    RTF_ASSERT(_find(s, "b")->state == r_plugin_state::installed && _find(s, "b")->can_remove && !_find(s, "b")->can_install);
    RTF_ASSERT(_find(s, "c")->state == r_plugin_state::needs_update && _find(s, "c")->can_update && !_find(s, "c")->can_install);
    RTF_ASSERT(_find(s, "d")->state == r_plugin_state::failed_check && _find(s, "d")->can_install);   // a reinstall
    RTF_ASSERT(_find(s, "e")->state == r_plugin_state::removal_pending && _find(s, "e")->can_undo && !_find(s, "e")->can_remove);
    RTF_ASSERT(s.restart_needed);
    auto site = _find(s, "site");
    RTF_ASSERT(site->entry.type == r_catalog_entry_type::link && !site->can_install && !site->can_remove && !site->can_undo);
    // A plugin that needs updating shows without a plugin from the catalog: names only what the catalog lists.
    RTF_ASSERT(_find(s, "zzz") == nullptr);
    RTF_ASSERT(store.not_running() == vector<string>({"c"}));
}

void test_r_plugin_store::test_unavailable_and_retry()
{
    world w;
    _standard(w);
    w.fetch_failures = 1;
    r_plugin_store store(w.make());
    auto s = _open(store);
    RTF_ASSERT(s.load == r_store_load::unavailable);
    RTF_ASSERT(s.unavailable_kind == "download_failed");
    RTF_ASSERT(s.unavailable_detail == "no network");
    RTF_ASSERT(s.entries.empty());
    // Try again: the page opens it again.
    s = _open(store);
    RTF_ASSERT(s.load == r_store_load::ready);
    RTF_ASSERT(w.fetches == 2);
}

void test_r_plugin_store::test_other_release_refused()
{
    world w;
    _standard(w);
    w.catalog_version = "0.0.30";   // a validly signed catalog, from an older release
    r_plugin_store store(w.make(true));
    auto s = _open(store);
    RTF_ASSERT(s.load == r_store_load::unavailable);
    RTF_ASSERT(s.unavailable_kind == "check_failed");
    RTF_ASSERT(s.entries.empty());
    string why;
    RTF_ASSERT(!store.install("second", 0, why));

    // A dev build installs from the release at or below its base, for testing.
    world dev;
    _standard(dev);
    dev.revere_version = "0.0.41-dirty";
    dev.catalog_version = "0.0.40";
    r_plugin_store dev_store(dev.make(false));
    RTF_ASSERT(_open(dev_store).load == r_store_load::ready);
    RTF_ASSERT(!dev_store.status().dev_warning.empty());
}

void test_r_plugin_store::test_install_terms()
{
    world w;
    _standard(w);
    r_plugin_store store(w.make());
    _open(store);
    string why;
    auto s = store.status();
    RTF_ASSERT(_find(s, "cloud")->needs_terms);
    RTF_ASSERT(!_find(s, "second")->needs_terms);

    // None, or any version but the entry's current one, doesn't start it.
    RTF_ASSERT(!store.install("cloud", 0, why));
    RTF_ASSERT(!store.install("cloud", 1, why));
    RTF_ASSERT(!store.install("cloud", 3, why));
    RTF_ASSERT(w.installs == 0);
    RTF_ASSERT(r_plugin_terms((s_top / "plugin_terms.json").string()).accepted_version("cloud") == 0);

    // The exact version: recorded before it installs, so a failing install still has it on record.
    w.install_fails = true;
    RTF_ASSERT(store.install("cloud", 2, why));
    s = _idle(store);
    RTF_ASSERT(r_plugin_terms((s_top / "plugin_terms.json").string()).accepted_version("cloud") == 2);
    RTF_ASSERT(_find(s, "cloud")->error_kind == "check_failed");
    RTF_ASSERT(_find(s, "cloud")->error_detail == "bad");
    RTF_ASSERT(!_find(s, "cloud")->needs_terms);

    // Try again works, and asks nothing more.
    w.install_fails = false;
    RTF_ASSERT(store.install("cloud", 0, why));
    s = _idle(store);
    RTF_ASSERT(_find(s, "cloud")->state == r_plugin_state::installed);
    RTF_ASSERT(_find(s, "cloud")->error_kind.empty());
    RTF_ASSERT(_read(s_top / "system_plugins" / "cloud.dll") == "new plugin cloud");

    // No terms: nothing to accept.
    RTF_ASSERT(store.install("second", 0, why));
    RTF_ASSERT(_find(_idle(store), "second")->state == r_plugin_state::installed);
}

void test_r_plugin_store::test_install_refusals()
{
    world w;
    _standard(w);
    w.loaded = {"second"};
    r_plugin_store store(w.make());
    _open(store);
    string why;
    RTF_ASSERT(!store.install("nope", 0, why));
    RTF_ASSERT(why.find("nope") != string::npos);
    RTF_ASSERT(!store.install("site", 0, why));     // a link entry has nothing to install
    RTF_ASSERT(!store.install("second", 0, why));   // already installed
    RTF_ASSERT(why.find("already") != string::npos);
    RTF_ASSERT(!store.remove("site", why));
    RTF_ASSERT(!store.remove("cloud", why));        // not installed
    RTF_ASSERT(!store.undo_remove("second", why));  // no removal pending
    RTF_ASSERT(w.installs == 0);

    // A build that can't install (neither a release nor a dev build with a base version).
    world odd;
    _standard(odd);
    auto d = odd.make(false);
    d.dev_base_version.clear();
    r_plugin_store odd_store(d);
    _open(odd_store);
    RTF_ASSERT(!odd_store.install("second", 0, why));
    RTF_ASSERT(!odd_store.status().can_install_build);
}

void test_r_plugin_store::test_one_install_at_a_time()
{
    world w;
    _standard(w);
    w.hold_install = true;
    r_plugin_store store(w.make());
    _open(store);
    string why;
    RTF_ASSERT(store.install("second", 0, why));
    RTF_ASSERT(_until([&]() { return w.installs == 1; }));
    auto s = store.status();
    RTF_ASSERT(_find(s, "second")->installing);
    RTF_ASSERT(!_find(s, "cloud")->can_install);   // waiting for the other to finish
    RTF_ASSERT(!store.install("cloud", 2, why));
    RTF_ASSERT(why.find("another") != string::npos);
    RTF_ASSERT(r_plugin_terms((s_top / "plugin_terms.json").string()).accepted_version("cloud") == 0);   // refused before it recorded anything
    w.release_install();
    s = _idle(store);
    RTF_ASSERT(_find(s, "second")->state == r_plugin_state::installed);
    RTF_ASSERT(store.install("cloud", 2, why));
    _idle(store);
}

void test_r_plugin_store::test_failed_update_keeps_old_files()
{
    world w;
    _standard(w);
    w.skipped = {_skip("second", r_plugin_check::wrong_version)};
    auto plugin = s_top / "system_plugins" / "second.dll";
    _write(plugin, "old plugin");
    _write(plugin.string() + ".json", "old manifest");
    _write(plugin.string() + ".json.sig", "old sig");
    w.load_fails = true;   // the new one installs but won't load
    r_plugin_store store(w.make());
    _open(store);
    string why;
    RTF_ASSERT(store.install("second", 0, why));
    auto s = _idle(store);
    RTF_ASSERT(_find(s, "second")->error_kind == "load_failed");
    RTF_ASSERT(_find(s, "second")->state == r_plugin_state::needs_update);   // as it was, with its reason
    RTF_ASSERT(_read(plugin) == "old plugin");
    RTF_ASSERT(_read(plugin.string() + ".json") == "old manifest");
    RTF_ASSERT(_read(plugin.string() + ".json.sig") == "old sig");
    RTF_ASSERT(!fs::exists(plugin.string() + ".previous"));

    // And when it does load, the old files are gone for good and no copies are left behind.
    w.load_fails = false;
    RTF_ASSERT(store.install("second", 0, why));
    s = _idle(store);
    RTF_ASSERT(_find(s, "second")->state == r_plugin_state::installed);
    RTF_ASSERT(_read(plugin) == "new plugin second");
    RTF_ASSERT(!fs::exists(plugin.string() + ".previous"));
    RTF_ASSERT(!fs::exists(plugin.string() + ".json.previous"));
}

void test_r_plugin_store::test_remove_and_undo()
{
    world w;
    _standard(w);
    w.loaded = {"cloud"};
    w.enabled["cloud"] = true;
    r_plugin_store store(w.make());
    _open(store);
    string why;
    RTF_ASSERT(store.remove("cloud", why));
    // Stopped now, and marked, with what undo needs and where its data is.
    RTF_ASSERT(w.enabled["cloud"] == false);
    auto marker = s_top / "system_plugins" / "cloud.dll.uninstall";
    RTF_ASSERT(fs::exists(marker));
    auto mark = read_uninstall_mark((s_top / "system_plugins" / "cloud.dll").string());
    RTF_ASSERT(mark.was_enabled);
    RTF_ASSERT(mark.id == "cloud");
    RTF_ASSERT(mark.data == vector<string>({"config/cloud_cfg.json", "cloud/data"}));
    auto s = store.status();
    RTF_ASSERT(_find(s, "cloud")->state == r_plugin_state::removal_pending);
    RTF_ASSERT(s.restart_needed);
    RTF_ASSERT(store.remove("cloud", why));   // again: still marked, no error

    // Its data is still there: nothing is deleted until the next start.
    _write(s_top / "cloud" / "data" / "secret", "sealed");
    RTF_ASSERT(store.undo_remove("cloud", why));
    RTF_ASSERT(w.enabled["cloud"] == true);
    RTF_ASSERT(!fs::exists(marker));
    RTF_ASSERT(_read(s_top / "cloud" / "data" / "secret") == "sealed");
    s = store.status();
    RTF_ASSERT(_find(s, "cloud")->state == r_plugin_state::installed);
    RTF_ASSERT(!s.restart_needed);
    RTF_ASSERT(!store.undo_remove("cloud", why));   // nothing to undo now
}

void test_r_plugin_store::test_undo_keeps_disabled()
{
    world w;
    _standard(w);
    w.loaded = {"second"};
    w.enabled["second"] = false;   // the person had turned it off
    r_plugin_store store(w.make());
    _open(store);
    string why;
    RTF_ASSERT(store.remove("second", why));
    RTF_ASSERT(!read_uninstall_mark((s_top / "system_plugins" / "second.dll").string()).was_enabled);
    RTF_ASSERT(store.undo_remove("second", why));
    RTF_ASSERT(w.enabled["second"] == false);   // not turned on by the undo
}

void test_r_plugin_store::test_install_over_pending_removal()
{
    world w;
    _standard(w);
    w.loaded = {"second"};
    r_plugin_store store(w.make());
    _open(store);
    string why;
    RTF_ASSERT(store.remove("second", why));
    RTF_ASSERT(w.enabled["second"] == false);
    // Install on a pending removal is undo: no new files beside a mark that would delete them.
    RTF_ASSERT(store.install("second", 0, why));
    RTF_ASSERT(w.installs == 0);
    RTF_ASSERT(w.enabled["second"] == true);
    RTF_ASSERT(!fs::exists(s_top / "system_plugins" / "second.dll.uninstall"));
    RTF_ASSERT(_find(store.status(), "second")->state == r_plugin_state::installed);

    // A pending removal of a plugin that needs updating: undone, then updated.
    world w2;
    _standard(w2);
    w2.skipped = {_skip("second", r_plugin_check::wrong_version)};
    r_plugin_store store2(w2.make());
    _open(store2);
    RTF_ASSERT(store2.remove("second", why));
    RTF_ASSERT(store2.install("second", 0, why));
    auto s = _idle(store2);
    RTF_ASSERT(w2.installs == 1);
    RTF_ASSERT(!fs::exists(s_top / "system_plugins" / "second.dll.uninstall"));
    RTF_ASSERT(_find(s, "second")->state == r_plugin_state::installed);
}

void test_r_plugin_store::test_removal_at_start()
{
    auto dir = s_top / "system_plugins";
    auto plugin = dir / "cloud.dll";
    _write(plugin, "p");
    _write(plugin.string() + ".json", "m");
    _write(plugin.string() + ".json.sig", "s");
    _write(s_top / "cloud" / "secret", "sealed");
    _write(s_top / "config" / "cloud_cfg.json", "{}");
    _write(s_top / "config" / "other.json", "keep");
    _write(s_top / "homekit" / "pairing", "someone else's");
    _write(s_top / "outside.txt", "keep");
    r_uninstall_mark mark;
    mark.id = "cloud";
    // Its own folder and its own config file go. Another plugin's folder, revere's own, the shared config folder
    // itself, and anything that leaves the data folder never do.
    mark.data = {"config/cloud_cfg.json", "cloud", "homekit", "video", "config", "../escape", "/abs", "a/../../b"};
    _write(plugin_uninstall_marker_path(plugin.string()), uninstall_mark_text(mark));

    string why;
    RTF_ASSERT(remove_uninstalled_system_plugin(plugin.string(), why, s_top.string()));
    RTF_ASSERT(!fs::exists(plugin) && !fs::exists(plugin.string() + ".json") && !fs::exists(plugin.string() + ".json.sig"));
    RTF_ASSERT(!fs::exists(plugin_uninstall_marker_path(plugin.string())));
    RTF_ASSERT(!fs::exists(s_top / "cloud"));
    RTF_ASSERT(!fs::exists(s_top / "config" / "cloud_cfg.json"));
    RTF_ASSERT(_read(s_top / "config" / "other.json") == "keep");
    RTF_ASSERT(_read(s_top / "homekit" / "pairing") == "someone else's");
    RTF_ASSERT(_read(s_top / "outside.txt") == "keep");

    // An old mark ("uninstall", or no id) deletes the plugin and no data, as before.
    _write(plugin, "p");
    _write(s_top / "cloud" / "secret", "sealed");
    _write(plugin_uninstall_marker_path(plugin.string()), "uninstall\n");
    RTF_ASSERT(remove_uninstalled_system_plugin(plugin.string(), why, s_top.string()));
    RTF_ASSERT(!fs::exists(plugin));
    RTF_ASSERT(fs::exists(s_top / "cloud" / "secret"));
    _write(plugin, "p");
    _write(plugin_uninstall_marker_path(plugin.string()), "{\"was_enabled\":true,\"data\":[\"cloud\"]}\n");   // data, but no id to check it against
    RTF_ASSERT(remove_uninstalled_system_plugin(plugin.string(), why, s_top.string()));
    RTF_ASSERT(fs::exists(s_top / "cloud" / "secret"));
}

void test_r_plugin_store::test_removal_through_a_symlink()
{
    // A folder of the plugin's own that is a link to somewhere else: what is under the link is not deleted (the link is).
    auto dir = s_top / "system_plugins";
    auto plugin = dir / "cloud.dll";
    _write(plugin, "p");
    auto elsewhere = s_top.parent_path() / (s_top.filename().string() + "_elsewhere");
    _write(elsewhere / "precious", "keep");
    error_code ec;
    fs::create_directory_symlink(elsewhere, s_top / "cloud", ec);
    if(ec)
    {
        fs::remove_all(elsewhere);
        return;   // no symlinks here (an unprivileged Windows): nothing to check
    }
    r_uninstall_mark mark;
    mark.id = "cloud";
    mark.data = {"cloud/sub/file", "cloud"};
    _write(plugin_uninstall_marker_path(plugin.string()), uninstall_mark_text(mark));
    string why;
    RTF_ASSERT(remove_uninstalled_system_plugin(plugin.string(), why, s_top.string()));
    RTF_ASSERT(_read(elsewhere / "precious") == "keep");   // not followed
    RTF_ASSERT(!fs::exists(plugin));
    fs::remove_all(elsewhere, ec);
}

void test_r_plugin_store::test_removal_stays_in_the_plugins_folder()
{
    // The path as resolved must stay inside the plugin's own folder: a folder of the data folder that the plugin's own is
    // a link to is not followed, and neither is a link inside it that leaves it.
    auto dir = s_top / "system_plugins";
    auto plugin = dir / "cloud.dll";
    _write(plugin, "p");
    auto elsewhere = s_top.parent_path() / (s_top.filename().string() + "_other");
    _write(elsewhere / "precious", "keep");
    _write(s_top / "cloud" / "mine", "mine");
    error_code ec;
    fs::create_directory_symlink(elsewhere, s_top / "cloud" / "out", ec);
    if(ec)
    {
        fs::remove_all(elsewhere);
        return;   // no symlinks here
    }
    r_uninstall_mark mark;
    mark.id = "cloud";
    mark.data = {"cloud/out/precious", "cloud/mine"};
    _write(plugin_uninstall_marker_path(plugin.string()), uninstall_mark_text(mark));
    string why;
    RTF_ASSERT(remove_uninstalled_system_plugin(plugin.string(), why, s_top.string()));
    RTF_ASSERT(_read(elsewhere / "precious") == "keep");   // through the link: not deleted
    RTF_ASSERT(!fs::exists(s_top / "cloud" / "mine"));
    fs::remove_all(elsewhere, ec);
}

void test_r_plugin_store::test_manifest_asks_for_more()
{
    auto manifest = [](const string& api) {
        return string("{\"format\":1,\"platform\":\"linux\",\"arch\":\"x86_64\",\"revere_version\":\"0.0.41\",\"file\":\"p.so\",\"size\":1,") +
               "\"sha256\":\"" + string(64, 'a') + "\"" + (api.empty() ? string() : ",\"plugin_api\":\"" + api + "\"") + "}";
    };
    RTF_ASSERT(!manifest_asks_for_more(manifest("1.0"), manifest("1.0")));
    RTF_ASSERT(!manifest_asks_for_more(manifest("1.2"), manifest("1.0")));   // fewer is not more
    RTF_ASSERT(manifest_asks_for_more(manifest("1.0"), manifest("1.1")));    // a later interface asks for more
    RTF_ASSERT(manifest_asks_for_more(manifest(""), manifest("1.0")));       // none declared before, one now
    // What can't be read, or isn't there, can't be shown not to ask for more.
    RTF_ASSERT(manifest_asks_for_more("", manifest("1.0")));
    RTF_ASSERT(manifest_asks_for_more("not json", manifest("1.0")));
    RTF_ASSERT(manifest_asks_for_more(manifest("1.0"), "not json"));
}

void test_r_plugin_store::test_manifest_setup_asks_for_more()
{
    auto manifest = [](const string& setup) {
        return string("{\"format\":1,\"platform\":\"linux\",\"arch\":\"x86_64\",\"revere_version\":\"0.0.41\",\"file\":\"p.so\",\"size\":1,") +
               "\"sha256\":\"" + string(64, 'a') + "\",\"plugin_api\":\"1.0\"" + (setup.empty() ? string() : ",\"setup_api\":\"1.0\",\"setup\":" + setup) + "}";
    };
    auto sw = [](const string& extra) {
        return "{\"settings\":[{\"id\":\"mode\",\"scope\":\"plugin\",\"type\":\"switch\",\"name\":\"Mode\"" + extra + "}]}";
    };
    auto text = [](const string& extra) {
        return "{\"settings\":[{\"id\":\"url\",\"scope\":\"plugin\",\"type\":\"text\",\"name\":\"Url\"" + extra + "}]}";
    };
    auto act = [](const string& extra) {
        return "{\"actions\":[{\"id\":\"reset\",\"scope\":\"plugin\",\"name\":\"Reset\"" + extra + "}]}";
    };
    // The same, or with only a name or help changed: nothing more.
    RTF_ASSERT(!manifest_asks_for_more(manifest(sw("")), manifest(sw(""))));
    RTF_ASSERT(!manifest_asks_for_more(manifest(sw("")), manifest(sw(",\"help\":\"New words\""))));
    // No declaration, or an empty one, asks for nothing; a declaration where there was none asks for what it has.
    RTF_ASSERT(!manifest_asks_for_more(manifest(sw("")), manifest("")));
    RTF_ASSERT(!manifest_asks_for_more(manifest(""), manifest("{\"settings\":[]}")));
    RTF_ASSERT(manifest_asks_for_more(manifest(""), manifest(sw(""))));
    // A setting or action the installed one hadn't.
    RTF_ASSERT(manifest_asks_for_more(manifest(sw("")), manifest(text(""))));
    RTF_ASSERT(manifest_asks_for_more(manifest(sw("")), manifest(act(""))));
    // One that is gone is less.
    RTF_ASSERT(!manifest_asks_for_more(manifest(text("")), manifest("{\"settings\":[]}")));
    // The cloud may now change what it couldn't; the other way is less.
    RTF_ASSERT(manifest_asks_for_more(manifest(sw(",\"remote\":false")), manifest(sw(""))));
    RTF_ASSERT(!manifest_asks_for_more(manifest(sw("")), manifest(sw(",\"remote\":false"))));
    RTF_ASSERT(manifest_asks_for_more(manifest(act(",\"remote\":false")), manifest(act(""))));
    // An action that asked first no longer does.
    RTF_ASSERT(manifest_asks_for_more(manifest(act(",\"confirm\":\"Sure?\"")), manifest(act(""))));
    RTF_ASSERT(!manifest_asks_for_more(manifest(act("")), manifest(act(",\"confirm\":\"Sure?\""))));
    // A changed limit waits, wider or narrower.
    RTF_ASSERT(manifest_asks_for_more(manifest(text(",\"max\":100")), manifest(text(",\"max\":200"))));
    RTF_ASSERT(manifest_asks_for_more(manifest(text(",\"max\":200")), manifest(text(",\"max\":100"))));
    RTF_ASSERT(manifest_asks_for_more(manifest(text(",\"format\":\"host\"")), manifest(text(",\"format\":\"url\""))));
    RTF_ASSERT(manifest_asks_for_more(manifest(sw("")), manifest(R"({"settings":[{"id":"mode","scope":"camera","type":"switch","name":"Mode"}]})")));
    // A group's new field asks; one more item allowed asks.
    auto group = [](const string& fields, const string& extra) {
        return "{\"settings\":[{\"id\":\"cams\",\"scope\":\"plugin\",\"type\":\"group\",\"name\":\"Cams\"" + extra +
               ",\"fields\":[" + fields + "]}]}";
    };
    string host = R"({"id":"host","type":"text","name":"Host"})";
    string port = R"({"id":"port","type":"number","name":"Port"})";
    RTF_ASSERT(!manifest_asks_for_more(manifest(group(host, "")), manifest(group(host, ""))));
    RTF_ASSERT(manifest_asks_for_more(manifest(group(host, "")), manifest(group(host + "," + port, ""))));
    RTF_ASSERT(manifest_asks_for_more(manifest(group(host, "")), manifest(group(host, ",\"max\":32"))));
    // A later minor's unknown type is not shown to be the same as what was there.
    RTF_ASSERT(manifest_asks_for_more(manifest(sw("")), manifest(R"({"settings":[{"id":"mode","scope":"plugin","type":"switch","name":"Mode"},{"id":"x","scope":"plugin","type":"switch","name":"X"}]})")));
}

void test_r_plugin_store::test_manifest_setup_asks_for_more_limits()
{
    auto manifest = [](const string& setup_api, const string& setup) {
        return string("{\"format\":1,\"platform\":\"linux\",\"arch\":\"x86_64\",\"revere_version\":\"0.0.41\",\"file\":\"p.so\",\"size\":1,") +
               "\"sha256\":\"" + string(64, 'a') + "\",\"plugin_api\":\"1.0\",\"setup_api\":\"" + setup_api + "\",\"setup\":" + setup + "}";
    };
    auto asks = [&](const string& was, const string& now) { return manifest_asks_for_more(manifest("1.0", was), manifest("1.0", now)); };
    auto setting = [](const string& type_and_limits) {
        return "{\"settings\":[{\"id\":\"s\",\"scope\":\"plugin\",\"name\":\"S\"," + type_and_limits + "}]}";
    };
    auto action = [](const string& extra) {
        return "{\"actions\":[{\"id\":\"a\",\"scope\":\"plugin\",\"name\":\"A\"" + extra + "}]}";
    };
    auto group_field = [](const string& field) {
        return "{\"settings\":[{\"id\":\"g\",\"scope\":\"plugin\",\"type\":\"group\",\"name\":\"G\",\"fields\":[{\"id\":\"f\",\"name\":\"F\"," + field + "}]}]}";
    };
    // Each limit, changed either way, waits; the same one doesn't.
    for(const string& pair : vector<string>{
            R"("type":"text","pattern":"^a+$"|"type":"text","pattern":"^b+$")",
            R"("type":"text","pattern":"^a+$"|"type":"text")",
            R"("type":"number","min":0,"max":10,"step":1|"type":"number","min":0,"max":20,"step":1)",
            R"("type":"number","min":0,"max":10,"step":1|"type":"number","min":1,"max":10,"step":1)",
            R"("type":"number","min":0,"max":10,"step":1|"type":"number","min":0,"max":10,"step":2)",
            R"("type":"number","min":0,"max":10|"type":"number","min":0,"max":10,"step":1)",
            R"("type":"choice","options":[{"value":"a","name":"A"}]|"type":"choice","options":[{"value":"a","name":"A"},{"value":"b","name":"B"}])",
            R"("type":"choice","options":[{"value":"a","name":"A"},{"value":"b","name":"B"}]|"type":"choice","options":[{"value":"a","name":"A"}])",
            R"("type":"choice","options":[{"value":"a","name":"A"}]|"type":"choice","options":[{"value":"z","name":"A"}])",
            R"("type":"choice","options":[{"value":"a","name":"A"}]|"type":"choice","options":"state")",
            R"("type":"choice","options":"state"|"type":"choice","options":"state","multiple":true)",
        })
    {
        auto bar = pair.find('|');
        string was = pair.substr(0, bar), now = pair.substr(bar + 1);
        RTF_ASSERT(asks(setting(was), setting(now)));
        RTF_ASSERT(!asks(setting(was), setting(was)));
    }
    // An option's name is only for showing.
    RTF_ASSERT(!asks(setting(R"("type":"choice","options":[{"value":"a","name":"A"}])"), setting(R"("type":"choice","options":[{"value":"a","name":"Another name"}])")));
    // An action: its scope, whether it takes a value, and that value's limits.
    RTF_ASSERT(asks(action(""), R"({"actions":[{"id":"a","scope":"camera","name":"A"}]})"));
    RTF_ASSERT(asks(action(""), action(R"(,"value":{"type":"text","max":10})")));
    RTF_ASSERT(asks(action(R"(,"value":{"type":"text","max":10})"), action(R"(,"value":{"type":"text","max":50})")));
    RTF_ASSERT(!asks(action(R"(,"value":{"type":"text","max":10})"), action(R"(,"value":{"type":"text","max":10})")));
    RTF_ASSERT(!asks(action(R"(,"value":{"type":"text","max":10})"), action("")));   // asking for nothing now is less
    RTF_ASSERT(!asks(action(R"(,"danger":true)"), action("")));
    // A group field's limits, and the field's remote, like a setting's.
    RTF_ASSERT(asks(group_field(R"("type":"text","max":10)"), group_field(R"("type":"text","max":20)")));
    RTF_ASSERT(asks(group_field(R"("type":"number","min":0,"max":10)"), group_field(R"("type":"number","min":0,"max":11)")));
    RTF_ASSERT(asks(group_field(R"("type":"choice","options":[{"value":"a","name":"A"}])"), group_field(R"("type":"choice","options":[{"value":"a","name":"A"},{"value":"b","name":"B"}])")));
    RTF_ASSERT(asks(group_field(R"("type":"text","remote":false)"), group_field(R"("type":"text")")));
    RTF_ASSERT(!asks(group_field(R"("type":"text","max":10)"), group_field(R"("type":"text","max":10)")));
    // The setup_api: another major can't be compared, whichever way it goes, and whatever it holds. A major this
    // revere doesn't know is kept with no settings or actions, which must not read as "asks nothing".
    string with_setting = setting(R"("type":"switch")");
    string later = R"({"settings":[{"id":"x","scope":"plugin","type":"switch","name":"X"}]})";
    RTF_ASSERT(manifest_asks_for_more(manifest("1.0", with_setting), manifest("2.0", later)));
    RTF_ASSERT(manifest_asks_for_more(manifest("2.0", later), manifest("1.0", with_setting)));
    RTF_ASSERT(manifest_asks_for_more(manifest("1.0", with_setting), manifest("2.0", "{}")));
    RTF_ASSERT(manifest_asks_for_more(manifest("2.0", "{}"), manifest("1.0", with_setting)));
    // The same words under another major are not the same declaration: they can't be compared either.
    RTF_ASSERT(manifest_asks_for_more(manifest("1.0", with_setting), manifest("2.0", with_setting)));
    // The same declaration of a major this revere doesn't know is not a change.
    RTF_ASSERT(!manifest_asks_for_more(manifest("2.0", later), manifest("2.0", later)));
    // A later minor of this major, with the same settings, asks for nothing more.
    RTF_ASSERT(!manifest_asks_for_more(manifest("1.0", with_setting), manifest("1.0", with_setting)));
}

void test_r_plugin_store::test_stale_previous_files()
{
    // A cut-short update leaves .previous copies. One whose original is there is stale and goes; one whose original
    // is missing is the plugin as it was, and is put back. Found when the store starts.
    auto dir = s_top / "system_plugins";
    _write(dir / "a.dll", "now");
    _write(dir / "a.dll.previous", "old");
    _write(dir / "a.dll.json.previous", "old manifest");   // its manifest is missing: restored
    _write(dir / "b.dll.json", "now");
    _write(dir / "b.dll.json.previous", "old");
    world w;
    r_plugin_store store(w.make());
    RTF_ASSERT(_read(dir / "a.dll") == "now");
    RTF_ASSERT(!fs::exists(dir / "a.dll.previous"));
    RTF_ASSERT(_read(dir / "a.dll.json") == "old manifest");
    RTF_ASSERT(!fs::exists(dir / "a.dll.json.previous"));
    RTF_ASSERT(_read(dir / "b.dll.json") == "now");
    RTF_ASSERT(!fs::exists(dir / "b.dll.json.previous"));
}

void test_r_plugin_store::test_data_paths()
{
    // A plugin's own: its folder (its id, or the id without "revere_"), or one config file named for it. In any case.
    for(const char* ok : {"revere_homekit", "homekit", "HomeKit/db/x", "revere_homekit/a", "config/revere_homekit_cfg.json", "Config/REVERE_HOMEKIT_x"})
        RTF_ASSERT(plugin_data_path_ok(ok, "revere_homekit"));
    // Not its own: another's folder, revere's, the shared folder, a file of another's, or the data folder's own names.
    for(const char* other : {"revere_cloud", "cloud", "video", "config", "config/revere_cloud_cfg.json", "config/other.json", "config/homekit_cfg.json/x", "system_plugins"})
        RTF_ASSERT(!plugin_data_path_ok(other, "revere_homekit"));
    // Malformed.
    for(const char* bad : {"", "/", "/homekit", "homekit/", "homekit//x", ".", "..", "homekit/..", "../homekit", "homekit/./x", "c:/x", "homekit\\x", "homekit:x",
                           "homekit./x", "homekit /x", "homekit/x.", "homekit/x ", "homekit/a\x01b"})
        RTF_ASSERT(!plugin_data_path_ok(bad, "revere_homekit"));
    RTF_ASSERT(!plugin_data_path_ok(string("homekit/") + string(200, 'a'), "revere_homekit"));
    RTF_ASSERT(!plugin_data_path_ok("homekit", ""));   // no id to check against
    // An id that strips to one of revere's own names doesn't make them its folder.
    for(const char* reserved : {"config", "system_plugins", "video", "logs", "secret"})
    {
        RTF_ASSERT(!plugin_data_path_ok(reserved, string("revere_") + reserved));
        RTF_ASSERT(!plugin_data_path_ok(reserved, reserved));
        RTF_ASSERT(!plugin_data_path_ok(string(reserved) + "/x", string("revere_") + reserved));
    }
    RTF_ASSERT(plugin_data_path_ok("config/revere_config_cfg.json", "revere_config"));   // still its own file in the shared folder

    // The catalog takes them for a plugin, and only good ones.
    string base = R"({"format":1,"platform":"windows","arch":"x86_64","revere_version":"0.0.41","plugins":[%s]})";
    auto catalog = [&](const string& entry) { auto s = base; s.replace(s.find("%s"), 2, entry); return s; };
    string plugin = R"({"id":"p","type":"plugin","name":"P","description":"d","file":"p.dll","plugin":"p.dll","manifest":"p.dll.json","signature":"p.dll.json.sig","data":%s})";
    auto with = [&](const string& data) { auto s = plugin; s.replace(s.find("%s"), 2, data); return s; };
    auto c = parse_plugin_catalog(catalog(with(R"(["p","config/p_cfg.json"])")));
    RTF_ASSERT(c.plugins[0].data == vector<string>({"p", "config/p_cfg.json"}));
    for(const char* bad : {R"(["../x"])", R"(["/x"])", R"(["a\\b"])", R"([1])", R"("p")", R"(["other"])", R"(["config"])", R"(["config/other.json"])", R"(["p","p","p","p","p","p","p","p","p"])"})
    {
        bool threw = false;
        try { parse_plugin_catalog(catalog(with(bad))); } catch(const exception&) { threw = true; }
        RTF_ASSERT(threw);
    }
    bool link_threw = false;
    try { parse_plugin_catalog(catalog(R"({"id":"l","type":"link","name":"L","description":"d","url":"https://example.com","data":["x"]})")); } catch(const exception&) { link_threw = true; }
    RTF_ASSERT(link_threw);
}

void test_r_plugin_store::test_auto_update()
{
    world w;
    w.entries = {_plugin("a", "a.dll"), _plugin("b", "b.dll"), _plugin("c", "c.dll"), _plugin("d", "d.dll"), _plugin("e", "e.dll")};
    // a needs updating; b needs it but is disabled; c is marked for removal; d is not installed at all; e loaded.
    w.skipped = {_skip("a", r_plugin_check::wrong_version), _skip("b", r_plugin_check::no_manifest), _skip("c", r_plugin_check::wrong_version)};
    w.loaded = {"e"};
    w.enabled["b"] = false;
    _write(s_top / "system_plugins" / "c.dll.uninstall", "uninstall\n");
    r_plugin_store store(w.make());
    RTF_ASSERT(store.not_running() == vector<string>({"a", "b", "c"}));
    store.auto_update();
    RTF_ASSERT(_until([&]() { lock_guard<mutex> g(w.lock); return w.loaded.count("a") && w.loaded.count("b"); }));
    RTF_ASSERT(w.installs == 2);   // a and b; never c (removal pending) or d (not installed)
    {
        lock_guard<mutex> g(w.lock);
        RTF_ASSERT(!w.loaded.count("c") && !w.loaded.count("d"));
        // The plugin's own enabled flag is left alone: b stays disabled (nothing sets it).
        RTF_ASSERT(w.enabled_calls.empty());
        RTF_ASSERT(w.enabled["b"] == false);
    }
    _open(store);
    auto s = store.status();
    RTF_ASSERT(s.auto_updated.size() == 2);
    RTF_ASSERT(s.auto_updated[0] == "a, from release v0.0.41");
    RTF_ASSERT(_find(s, "c")->state == r_plugin_state::removal_pending);
}

void test_r_plugin_store::test_auto_update_waits()
{
    world w;
    // cloud's terms are at version 2 and nothing was accepted; second would ask for more; third is plain.
    w.entries = {_plugin("cloud", "cloud.dll", 2), _plugin("second", "second.dll"), _plugin("third", "third.dll")};
    w.skipped = {_skip("cloud", r_plugin_check::wrong_version), _skip("second", r_plugin_check::wrong_version), _skip("third", r_plugin_check::wrong_version)};
    string accept_why;
    r_plugin_terms((s_top / "plugin_terms.json").string()).accept("cloud", 1, accept_why);   // an older terms version accepted
    w.ask_more = true;
    auto d = w.make();
    d.asks_for_more = [](const r_catalog_entry& e, const string&) { return e.id == "second"; };
    r_plugin_store store(d);
    store.auto_update();
    RTF_ASSERT(_until([&]() { lock_guard<mutex> g(w.lock); return w.loaded.count("third") > 0; }));
    this_thread::sleep_for(chrono::milliseconds(50));
    {
        lock_guard<mutex> g(w.lock);
        RTF_ASSERT(w.installs == 1);   // only the plain one
        RTF_ASSERT(!w.loaded.count("cloud") && !w.loaded.count("second"));
    }
    // They wait for the person, and the page says why. They still show as not running.
    auto s = _open(store);
    RTF_ASSERT(_find(s, "cloud")->update_blocked == "terms");
    RTF_ASSERT(_find(s, "second")->update_blocked == "more");
    RTF_ASSERT(_find(s, "third")->update_blocked.empty());
    RTF_ASSERT(store.not_running() == vector<string>({"cloud", "second"}));

    // The person accepts: it installs.
    string why;
    RTF_ASSERT(store.install("cloud", 2, why));
    RTF_ASSERT(_find(_idle(store), "cloud")->state == r_plugin_state::installed);
}

void test_r_plugin_store::test_auto_update_backoff()
{
    world w;
    w.entries = {_plugin("a", "a.dll")};
    w.skipped = {_skip("a", r_plugin_check::wrong_version)};
    w.fetch_failures = 3;   // offline at start
    r_plugin_store store(w.make());
    auto begin = chrono::steady_clock::now();
    store.auto_update();
    // It returns at once: start isn't delayed.
    RTF_ASSERT(chrono::steady_clock::now() - begin < chrono::milliseconds(100));
    RTF_ASSERT(_until([&]() { lock_guard<mutex> g(w.lock); return w.loaded.count("a") > 0; }));
    RTF_ASSERT(w.fetches == 4);   // three failures and the one that worked, spaced by the backoff (5, 10, 20 ms), not a tight loop
    RTF_ASSERT(chrono::steady_clock::now() - begin >= chrono::milliseconds(30));

    // A store that is destroyed while waiting to retry stops promptly.
    world off;
    off.entries = {_plugin("a", "a.dll")};
    off.skipped = {_skip("a", r_plugin_check::wrong_version)};
    off.fetch_failures = 1000;
    auto d = off.make();
    d.first_backoff_ms = 60 * 1000;
    d.max_backoff_ms = 60 * 1000;
    begin = chrono::steady_clock::now();
    {
        r_plugin_store waiting(d);
        waiting.auto_update();
        RTF_ASSERT(_until([&]() { return off.fetches >= 1; }));
    }
    RTF_ASSERT(chrono::steady_clock::now() - begin < chrono::seconds(5));
}

// auto_updating(id) is what keeps a UI from asking the person about an update that revere then does anyway: true
// while auto_update() may still update that plugin by itself, false once it won't.
void test_r_plugin_store::test_auto_updating()
{
    {
        // Nothing needs updating, or auto_update() was never called: false.
        world w;
        w.entries = {_plugin("a", "a.dll")};
        w.loaded = {"a"};
        r_plugin_store store(w.make());
        RTF_ASSERT(!store.auto_updating("a"));
        store.auto_update();
        RTF_ASSERT(!store.auto_updating("a"));
        RTF_ASSERT(w.fetches == 0);
    }
    {
        // True from the moment auto_update() returns, through the install, and false once it's done.
        world w;
        w.entries = {_plugin("a", "a.dll")};
        w.skipped = {_skip("a", r_plugin_check::wrong_version)};
        w.hold_install = true;
        r_plugin_store store(w.make());
        store.auto_update();
        RTF_ASSERT(store.auto_updating("a"));
        RTF_ASSERT(_until([&]() { return w.installs == 1; }));
        RTF_ASSERT(store.auto_updating("a"));   // installing now
        w.release_install();
        RTF_ASSERT(_until([&]() { return !store.auto_updating("a"); }));
        lock_guard<mutex> g(w.lock);
        RTF_ASSERT(w.loaded.count("a") > 0);
    }
    {
        // A plugin left for the person (changed terms, or asking for more) is false while the rest of the same try
        // still runs: the UI may ask about it straight away.
        world w;
        w.entries = {_plugin("cloud", "cloud.dll", 2), _plugin("second", "second.dll"), _plugin("third", "third.dll")};
        w.skipped = {_skip("cloud", r_plugin_check::wrong_version), _skip("second", r_plugin_check::wrong_version), _skip("third", r_plugin_check::wrong_version)};
        w.hold_install = true;
        auto d = w.make();
        d.asks_for_more = [](const r_catalog_entry& e, const string&) { return e.id == "second"; };
        r_plugin_store store(d);
        store.auto_update();
        RTF_ASSERT(_until([&]() { return w.installs == 1; }));   // third's, held
        RTF_ASSERT(!store.auto_updating("cloud"));
        RTF_ASSERT(!store.auto_updating("second"));
        RTF_ASSERT(store.auto_updating("third"));
        w.release_install();
        RTF_ASSERT(_until([&]() { return !store.auto_updating("third"); }));
        RTF_ASSERT(!store.auto_updating("cloud"));
    }
    {
        // An install that failed is false while it waits to try again: the person may be asked meanwhile.
        world w;
        w.entries = {_plugin("a", "a.dll")};
        w.skipped = {_skip("a", r_plugin_check::wrong_version)};
        w.install_fails = true;
        auto d = w.make();
        d.first_backoff_ms = 60 * 1000;
        d.max_backoff_ms = 60 * 1000;
        r_plugin_store store(d);
        store.auto_update();
        RTF_ASSERT(_until([&]() { return !store.auto_updating("a"); }));
        RTF_ASSERT(w.installs == 1);
    }
    {
        // So is a catalog that couldn't be fetched.
        world w;
        w.entries = {_plugin("a", "a.dll")};
        w.skipped = {_skip("a", r_plugin_check::wrong_version)};
        w.fetch_failures = 1000;
        auto d = w.make();
        d.first_backoff_ms = 60 * 1000;
        d.max_backoff_ms = 60 * 1000;
        r_plugin_store store(d);
        store.auto_update();
        RTF_ASSERT(_until([&]() { return !store.auto_updating("a"); }));
        RTF_ASSERT(w.installs == 0);
    }
    {
        // And the next try, after the backoff, is true again until it ends.
        world w;
        w.entries = {_plugin("a", "a.dll")};
        w.skipped = {_skip("a", r_plugin_check::wrong_version)};
        w.fetch_failures = 1;
        w.hold_install = true;
        r_plugin_store store(w.make());   // backoff 5 ms
        store.auto_update();
        RTF_ASSERT(_until([&]() { return w.installs == 1; }));   // the second try got as far as installing
        RTF_ASSERT(store.auto_updating("a"));
        w.release_install();
        RTF_ASSERT(_until([&]() { return !store.auto_updating("a"); }));
    }
}

void test_r_plugin_store::test_legacy_terms()
{
    // Terms accepted before the store kept them (Revere Cloud's own file) count, so the first update after the
    // store arrives isn't held for terms the person already accepted.
    world w;
    _standard(w);
    w.skipped = {_skip("cloud", r_plugin_check::wrong_version)};
    auto d = w.make();
    d.legacy_terms = [](const string& id) -> uint32_t { return id == "cloud" ? 2 : 0; };
    r_plugin_store store(d);
    auto s = _open(store);
    RTF_ASSERT(!_find(s, "cloud")->needs_terms);
    RTF_ASSERT(_find(s, "cloud")->update_blocked.empty());
    store.auto_update();
    RTF_ASSERT(_until([&]() { lock_guard<mutex> g(w.lock); return w.loaded.count("cloud") > 0; }));

    // A higher terms version than the old record still asks.
    world w2;
    w2.entries = {_plugin("cloud", "cloud.dll", 3)};
    auto d2 = w2.make();
    d2.legacy_terms = [](const string&) -> uint32_t { return 2; };
    r_plugin_store store2(d2);
    RTF_ASSERT(_find(_open(store2), "cloud")->needs_terms);
}

namespace
{

const string CLOUD_FILE = "revere_cloud_system_plugin.so";

r_catalog_entry _cloud_entry(const string& id = REVERE_CLOUD_CATALOG_ID)
{
    auto e = _plugin(id, CLOUD_FILE, 1);
    e.plugin = "cloud-plugin.so";
    e.manifest = "cloud-plugin.so.json";
    e.signature = "cloud-plugin.so.json.sig";
    return e;
}

// Release v0.0.59's files for Revere Cloud, by the last part of their URL.
struct cloud_release
{
    map<string, string> files;
    atomic<int> failures {0};   // this many downloads fail first

    cloud_release()
    {
        files["cloud-plugin.so"] = cloud_update_fixture::PLUGIN_BYTES;
        files["cloud-plugin.so.json"] = cloud_update_fixture::MANIFEST_V59;
        files["cloud-plugin.so.json.sig"] = plugin_fixture::unhex(cloud_update_fixture::MANIFEST_V59_SIG_HEX);
    }

    r_plugin_fetch fetch()
    {
        return [this](const string& url, size_t) {
            if(failures > 0)
            {
                --failures;
                R_STHROW(r_exception, ("no network"));
            }
            auto it = files.find(url.substr(url.rfind('/') + 1));
            if(it == files.end())
                R_STHROW(r_not_found_exception, ("Not found: %s", url.c_str()));
            return vector<uint8_t>(it->second.begin(), it->second.end());
        };
    }

    bool asks(const r_catalog_entry& e, const vector<r_skipped_system_plugin>& skipped = {})
    {
        return catalog_update_asks_for_more(e, "0.0.59", skipped, (s_top / "system_plugins").string(), fetch(),
                                            {cloud_update_fixture::CLOUD_KEY}, "linux", "x86_64");
    }
};

// A revere v0.0.59 that found the last release's Revere Cloud, with the real comparison, install and terms record.
r_plugin_store::deps _cloud_deps(world& w, cloud_release& release)
{
    w.revere_version = w.catalog_version = "0.0.59";
    w.entries = {_cloud_entry()};
    w.skipped = {_skip("revere_cloud_system_plugin", r_plugin_check::wrong_version)};
    auto d = w.make();
    d.asks_for_more = [&w, &release](const r_catalog_entry& e, const string&) {
        vector<r_skipped_system_plugin> skipped;
        {
            lock_guard<mutex> g(w.lock);
            skipped = w.skipped;
        }
        return release.asks(e, skipped);
    };
    d.install = [&w, &release](const r_catalog_entry& e, const string& rel, const string& dir) {
        ++w.installs;
        return install_catalog_plugin(e, rel, dir, release.fetch(), {cloud_update_fixture::CLOUD_KEY}, "linux", "x86_64");
    };
    d.legacy_terms = [](const string&) -> uint32_t { return 1; };
    return d;
}

bool _cloud_runs(world& w)
{
    lock_guard<mutex> g(w.lock);
    return w.loaded.count("revere_cloud_system_plugin") > 0;
}

}

// From each of v0.0.58's published manifests to the next one, whose first setting is only for the person at the
// recorder: Revere Cloud asks for nothing more, and any other plugin still does.
void test_r_plugin_store::test_cloud_manifest_asks_for_more()
{
    using namespace cloud_update_fixture;
    RTF_ASSERT(MANIFESTS_V58.size() == 5);
    for(const auto& installed : MANIFESTS_V58)
    {
        RTF_ASSERT(!cloud_manifest_asks_for_more(&installed, MANIFEST_V59));
        RTF_ASSERT(manifest_asks_for_more(installed, MANIFEST_V59));
        // A setting the cloud can change asks, for Revere Cloud too.
        RTF_ASSERT(cloud_manifest_asks_for_more(&installed, MANIFEST_V59_REMOTE));
    }
    // From v0.0.47's too, which are for an earlier plugin interface: that alone asks only for any other plugin.
    RTF_ASSERT(MANIFESTS_V47.size() == 5);
    for(const auto& installed : MANIFESTS_V47)
    {
        RTF_ASSERT(!cloud_manifest_asks_for_more(&installed, MANIFEST_V59));
        RTF_ASSERT(manifest_asks_for_more(installed, MANIFEST_V58_LINUX));
        RTF_ASSERT(cloud_manifest_asks_for_more(&installed, MANIFEST_V59_REMOTE));
    }
    // No manifest: the same as one that declared nothing.
    RTF_ASSERT(!cloud_manifest_asks_for_more(nullptr, MANIFEST_V59));
    RTF_ASSERT(cloud_manifest_asks_for_more(nullptr, MANIFEST_V59_REMOTE));
    RTF_ASSERT(cloud_manifest_asks_for_more(nullptr, "not a manifest"));
    // The person's own setting that the cloud can change from now on asks.
    RTF_ASSERT(cloud_manifest_asks_for_more(&MANIFEST_V59, MANIFEST_V59_REMOTE));
    RTF_ASSERT(!cloud_manifest_asks_for_more(&MANIFEST_V59, MANIFEST_V59));
    // One that can't be read asks, on either side.
    const string broken = "not a manifest";
    RTF_ASSERT(cloud_manifest_asks_for_more(&broken, MANIFEST_V59));
    RTF_ASSERT(cloud_manifest_asks_for_more(&MANIFEST_V58_LINUX, broken));

    auto with = [](const string& setup, const string& api = "1.2") {
        return string("{\"format\":1,\"platform\":\"linux\",\"arch\":\"x86_64\",\"revere_version\":\"0.0.59\",\"file\":\"p.so\",\"size\":1,") +
               "\"sha256\":\"" + string(64, 'a') + "\",\"plugin_api\":\"" + api + "\"" + (setup.empty() ? string() : ",\"setup_api\":\"1.0\",\"setup\":" + setup) + "}";
    };
    // A setting that doesn't say it is only for the person at the recorder is one the cloud can change.
    RTF_ASSERT(cloud_manifest_asks_for_more(&MANIFEST_V58_LINUX, with("{\"settings\":[{\"id\":\"a\",\"scope\":\"plugin\",\"type\":\"switch\",\"name\":\"A\"}]}")));
    // An action asks, whoever can start it.
    RTF_ASSERT(cloud_manifest_asks_for_more(&MANIFEST_V58_LINUX, with("{\"actions\":[{\"id\":\"a\",\"scope\":\"plugin\",\"name\":\"A\",\"remote\":false}]}")));
    // A group counts as the person's own only if it and every field in it are.
    auto group = [&](const string& group_remote, const string& field_remote) {
        return with("{\"settings\":[{\"id\":\"g\",\"scope\":\"plugin\",\"type\":\"group\",\"name\":\"G\"" + group_remote +
                    ",\"fields\":[{\"id\":\"f\",\"type\":\"switch\",\"name\":\"F\"" + field_remote + "}]}]}");
    };
    const string local = ",\"remote\":false";
    RTF_ASSERT(!cloud_manifest_asks_for_more(&MANIFEST_V58_LINUX, group(local, local)));
    RTF_ASSERT(cloud_manifest_asks_for_more(&MANIFEST_V58_LINUX, group("", local)));
    RTF_ASSERT(cloud_manifest_asks_for_more(&MANIFEST_V58_LINUX, group(local, "")));
    RTF_ASSERT(!cloud_manifest_asks_for_more(&MANIFEST_V58_LINUX, with("", "1.3")));
    RTF_ASSERT(!cloud_manifest_asks_for_more(&MANIFEST_V58_LINUX, with("")));
}

// The comparison as revere makes it: with the release's signed manifest and the copy that was skipped.
void test_r_plugin_store::test_catalog_update_asks_for_more()
{
    auto folder = s_top / "system_plugins";
    cloud_release release;

    // No manifest beside the plugin: fine for Revere Cloud only. What makes it that is its id, not its file's name.
    RTF_ASSERT(!release.asks(_cloud_entry()));
    RTF_ASSERT(release.asks(_cloud_entry("another")));
    _write(folder / (CLOUD_FILE + ".json"), cloud_update_fixture::MANIFEST_V58_LINUX);
    RTF_ASSERT(!release.asks(_cloud_entry()));
    RTF_ASSERT(release.asks(_cloud_entry("another")));

    // The copy that was skipped is the one compared with, wherever it is: here one whose manifest can't be read.
    auto beside_revere = s_top / "beside_revere" / CLOUD_FILE;
    _write(plugin_manifest_path(beside_revere.string()), "not a manifest");
    auto skipped = _skip("revere_cloud_system_plugin", r_plugin_check::wrong_version);
    skipped.path = beside_revere.string();
    RTF_ASSERT(release.asks(_cloud_entry(), {skipped}));
    _write(plugin_manifest_path(beside_revere.string()), cloud_update_fixture::MANIFEST_V58_LINUX);
    RTF_ASSERT(!release.asks(_cloud_entry(), {skipped}));
    // Another plugin that was skipped too, as after every update of revere, has no say.
    auto other = _skip("revere_homekit_system_plugin", r_plugin_check::wrong_version);
    other.path = (s_top / "beside_revere" / "other.so").string();
    _write(plugin_manifest_path(other.path), "not a manifest");
    RTF_ASSERT(!release.asks(_cloud_entry(), {skipped, other}));

    // A new manifest that isn't signed as it should be asks, whatever it says.
    cloud_release changed;
    changed.files["cloud-plugin.so.json"].back() = ' ';
    RTF_ASSERT(changed.asks(_cloud_entry()));
    cloud_release other_signature;
    other_signature.files["cloud-plugin.so.json.sig"] = plugin_fixture::unhex(plugin_fixture::MANIFEST_SIG_HEX);
    RTF_ASSERT(other_signature.asks(_cloud_entry()));

    // A download that fails is no answer.
    cloud_release offline;
    offline.failures = 1;
    RTF_ASSERT_THROWS(offline.asks(_cloud_entry()), r_exception);
}

// Revere Cloud follows revere's update by itself: from the last release's copy, and from one with no manifest.
void test_r_plugin_store::test_cloud_updates_by_itself()
{
    auto plugin = s_top / "system_plugins" / CLOUD_FILE;
    for(bool has_manifest : {true, false})
    {
        fs::remove_all(s_top / "system_plugins");
        _write(plugin, "the last release's");
        if(has_manifest)
            _write(plugin_manifest_path(plugin.string()), cloud_update_fixture::MANIFEST_V58_LINUX);
        world w;
        cloud_release release;
        r_plugin_store store(_cloud_deps(w, release));
        store.auto_update();
        RTF_ASSERT(_until([&]() { return _cloud_runs(w); }));
        RTF_ASSERT(_read(plugin) == cloud_update_fixture::PLUGIN_BYTES);
        RTF_ASSERT(_read(plugin_manifest_path(plugin.string())) == cloud_update_fixture::MANIFEST_V59);
    }
}

// One with no manifest is never replaced by a plugin that isn't signed as it should be, whether it would have gone in
// by itself or a person asked for it.
void test_r_plugin_store::test_cloud_without_manifest_needs_a_signature()
{
    auto plugin = s_top / "system_plugins" / CLOUD_FILE;
    auto refused = [&](function<void(cloud_release&)> spoil) {
        fs::remove_all(s_top / "system_plugins");
        _write(plugin, "the last release's");
        world w;
        cloud_release release;
        spoil(release);
        r_plugin_store store(_cloud_deps(w, release));
        store.auto_update();
        RTF_ASSERT(_until([&]() { return !store.auto_updating(REVERE_CLOUD_CATALOG_ID); }));
        RTF_ASSERT(!_cloud_runs(w) && _read(plugin) == "the last release's");
        _open(store);
        string why;
        if(store.install(REVERE_CLOUD_CATALOG_ID, 1, why))
            _idle(store);
        RTF_ASSERT(!_cloud_runs(w) && _read(plugin) == "the last release's");
        RTF_ASSERT(!fs::exists(plugin_manifest_path(plugin.string())));
    };
    // The manifest was changed; another manifest's signature; a signature from another key; the plugin itself was changed.
    refused([](cloud_release& r) { r.files["cloud-plugin.so.json"] = cloud_update_fixture::MANIFEST_V59_REMOTE; });
    refused([](cloud_release& r) { r.files["cloud-plugin.so.json.sig"] = plugin_fixture::unhex(cloud_update_fixture::MANIFEST_V59_REMOTE_SIG_HEX); });
    refused([](cloud_release& r) { r.files["cloud-plugin.so.json.sig"] = plugin_fixture::unhex(plugin_fixture::MANIFEST_SIG_HEX); });
    refused([](cloud_release& r) { r.files["cloud-plugin.so"].back() = '!'; });
}

// What the new version asks for couldn't be downloaded: tried again later, not left for the person as if it asked for more.
void test_r_plugin_store::test_auto_update_retries_unknown()
{
    auto plugin = s_top / "system_plugins" / CLOUD_FILE;
    _write(plugin, "the last release's");
    _write(plugin_manifest_path(plugin.string()), cloud_update_fixture::MANIFEST_V58_LINUX);
    world w;
    cloud_release release;
    release.failures = 2;
    r_plugin_store store(_cloud_deps(w, release));
    store.auto_update();
    RTF_ASSERT(_until([&]() { return _cloud_runs(w); }));
    RTF_ASSERT(w.fetches == 3 && w.installs == 1);

    // The page doesn't say "asks for more" for it either.
    world w2;
    cloud_release offline;
    offline.failures = 1000;
    r_plugin_store page(_cloud_deps(w2, offline));
    auto s = _open(page);
    auto e = _find(s, REVERE_CLOUD_CATALOG_ID);
    RTF_ASSERT(e->state == r_plugin_state::needs_update && e->update_blocked.empty() && e->can_update);
}
