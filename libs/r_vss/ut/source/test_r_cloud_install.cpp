#include "test_r_cloud_install.h"
#include "r_vss/r_cloud_install.h"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <thread>

using namespace r_vss;
using namespace std;
namespace fs = std::filesystem;

REGISTER_TEST_FIXTURE(test_r_cloud_install);

namespace
{

fs::path s_dir;

// A fake plugin host and installer.
struct fake_host
{
    mutex lock;
    vector<string> loaded;
    vector<r_skipped_system_plugin> skipped;
    r_plugin_install_result install_result;
    bool load_ok {true};
    atomic<int> installs {0};
    vector<string> load_paths;
    atomic<bool> hold {false};   // keeps an install running until cleared
    r_plugin_install_result check_result;
    atomic<int> checks {0};
    atomic<bool> hold_check {false};   // keeps a check running until cleared

    fake_host()
    {
        install_result.status = r_plugin_install::ok;
        install_result.path = "/plugins/revere_cloud_system_plugin.dll";
        check_result.status = r_plugin_install::ok;
        check_result.release_version = "0.0.44";
    }

    r_cloud_install::deps deps(bool release = true)
    {
        r_cloud_install::deps d;
        d.install_dir = "/plugins";
        d.terms_path = (s_dir / "revere_cloud_terms.json").string();
        d.release_build = release;
        d.install = [this](const string& dir) {
            ++installs;
            while(hold)
                this_thread::sleep_for(chrono::milliseconds(5));
            auto r = install_result;
            if(r.ok())
                r.path = dir + "/revere_cloud_system_plugin.dll";
            return r;
        };
        d.load = [this](const string& path, string& why) {
            lock_guard<mutex> g(lock);
            load_paths.push_back(path);
            if(!load_ok)
            {
                why = "not a system plugin";
                return false;
            }
            loaded.push_back(REVERE_CLOUD_PLUGIN_NAME);
            skipped.clear();
            return true;
        };
        d.loaded = [this]() { lock_guard<mutex> g(lock); return loaded; };
        d.skipped = [this]() { lock_guard<mutex> g(lock); return skipped; };
        d.check = [this]() {
            ++checks;
            while(hold_check)
                this_thread::sleep_for(chrono::milliseconds(5));
            return check_result;
        };
        return d;
    }
};

r_skipped_system_plugin _skipped(r_plugin_check status, const string& detail)
{
    r_skipped_system_plugin s;
    s.name = REVERE_CLOUD_PLUGIN_NAME;
    s.path = "/plugins/revere_cloud_system_plugin.dll";
    s.check.status = status;
    s.check.detail = detail;
    return s;
}

// Waits for a started install to finish.
r_cloud_install_status _wait(r_cloud_install& ci)
{
    for(int i = 0; i < 1000; ++i)
    {
        auto s = ci.status();
        if(s.state != r_cloud_state::installing)
            return s;
        this_thread::sleep_for(chrono::milliseconds(5));
    }
    return ci.status();
}

// Waits for a started check to finish.
r_cloud_install_status _wait_check(r_cloud_install& ci)
{
    for(int i = 0; i < 1000; ++i)
    {
        auto s = ci.status();
        if(s.update_check != r_cloud_update_check::checking)
            return s;
        this_thread::sleep_for(chrono::milliseconds(5));
    }
    return ci.status();
}

string _read(const fs::path& p)
{
    ifstream f(p);
    stringstream s;
    s << f.rdbuf();
    return s.str();
}

}

void test_r_cloud_install::setup()
{
    auto stamp = chrono::steady_clock::now().time_since_epoch().count();
    s_dir = fs::temp_directory_path() / ("r_cloud_install_ut_" + to_string(stamp));
    fs::create_directories(s_dir);
}

void test_r_cloud_install::teardown()
{
    error_code ec;
    fs::remove_all(s_dir, ec);
}

void test_r_cloud_install::test_release_version()
{
    RTF_ASSERT(is_release_version("0.0.41"));
    RTF_ASSERT(is_release_version("10.20.300"));
    RTF_ASSERT(!is_release_version("0.0.40-4-gabc1234"));
    RTF_ASSERT(!is_release_version("abc1234"));
    RTF_ASSERT(!is_release_version("unknown"));
    RTF_ASSERT(!is_release_version("0.0"));
    RTF_ASSERT(!is_release_version("0.0.41."));
    RTF_ASSERT(!is_release_version("0.0.41.1"));
    RTF_ASSERT(!is_release_version(""));
}

void test_r_cloud_install::test_states()
{
    fake_host host;
    r_cloud_install ci(host.deps());
    auto s = ci.status();
    RTF_ASSERT(s.state == r_cloud_state::not_installed);
    RTF_ASSERT(s.can_install);
    RTF_ASSERT(!s.terms_accepted);
    RTF_ASSERT(s.error_kind.empty());

    // Found but skipped: from an older installer or revere, or tampered with.
    host.skipped = {_skipped(r_plugin_check::no_manifest, "no manifest")};
    s = ci.status();
    RTF_ASSERT(s.state == r_cloud_state::needs_update);
    RTF_ASSERT(s.detail == "no_manifest: no manifest");
    RTF_ASSERT(s.can_install);
    host.skipped = {_skipped(r_plugin_check::wrong_version, "built for revere 0.0.40")};
    RTF_ASSERT(ci.status().state == r_cloud_state::needs_update);
    host.skipped = {_skipped(r_plugin_check::hash_mismatch, "")};
    s = ci.status();
    RTF_ASSERT(s.state == r_cloud_state::failed_check);
    RTF_ASSERT(s.detail == "hash_mismatch");

    // Another plugin's skip isn't Revere Cloud's.
    auto other = _skipped(r_plugin_check::hash_mismatch, "");
    other.name = "other_system_plugin";
    host.skipped = {other};
    RTF_ASSERT(ci.status().state == r_cloud_state::not_installed);

    // Loaded: installed, and nothing to install.
    host.loaded = {REVERE_CLOUD_PLUGIN_NAME};
    s = ci.status();
    RTF_ASSERT(s.state == r_cloud_state::installed);
    RTF_ASSERT(!s.can_install);

    // A build that isn't a release can't install it itself.
    fake_host dev;
    r_cloud_install dev_ci(dev.deps(false));
    RTF_ASSERT(!dev_ci.status().can_install);
    RTF_ASSERT(dev_ci.status().state == r_cloud_state::not_installed);
}

void test_r_cloud_install::test_start_refused()
{
    string why;
    {
        fake_host host;
        r_cloud_install ci(host.deps(false));
        RTF_ASSERT(!ci.start(REVERE_CLOUD_TERMS_VERSION, why));
        RTF_ASSERT(why.find("release build") != string::npos);
    }
    {
        // The terms not accepted, or an older version of them.
        fake_host host;
        r_cloud_install ci(host.deps());
        RTF_ASSERT(!ci.start("", why));
        RTF_ASSERT(why.find("terms") != string::npos);
        RTF_ASSERT(!ci.start("2020-01-01", why));
        RTF_ASSERT(!fs::exists(s_dir / "revere_cloud_terms.json"));
        RTF_ASSERT_EQUAL(host.installs.load(), 0);
    }
    {
        fake_host host;
        host.loaded = {REVERE_CLOUD_PLUGIN_NAME};
        r_cloud_install ci(host.deps());
        RTF_ASSERT(!ci.start(REVERE_CLOUD_TERMS_VERSION, why));
        RTF_ASSERT(why.find("already installed") != string::npos);
    }
    {
        // One at a time.
        fake_host host;
        host.hold = true;
        r_cloud_install ci(host.deps());
        RTF_ASSERT(ci.start(REVERE_CLOUD_TERMS_VERSION, why));
        RTF_ASSERT(ci.status().state == r_cloud_state::installing);
        RTF_ASSERT(!ci.status().can_install);
        RTF_ASSERT(!ci.start(REVERE_CLOUD_TERMS_VERSION, why));
        RTF_ASSERT(why.find("already being installed") != string::npos);
        host.hold = false;
        RTF_ASSERT(_wait(ci).state == r_cloud_state::installed);
    }
}

void test_r_cloud_install::test_install_and_load()
{
    // An older plugin skipped for another revere version; the update installs into
    // the user folder, loads it, and records the terms.
    fake_host host;
    host.skipped = {_skipped(r_plugin_check::wrong_version, "built for revere 0.0.40")};
    r_cloud_install ci(host.deps());
    string why;
    RTF_ASSERT(ci.start(REVERE_CLOUD_TERMS_VERSION, why));
    auto s = _wait(ci);
    RTF_ASSERT(s.state == r_cloud_state::installed);
    RTF_ASSERT(s.error_kind.empty());
    RTF_ASSERT(s.terms_accepted);
    RTF_ASSERT_EQUAL(host.installs.load(), 1);
    RTF_ASSERT_EQUAL(host.load_paths.size(), (size_t)1);
    RTF_ASSERT(host.load_paths[0] == "/plugins/revere_cloud_system_plugin.dll");

    auto terms = _read(s_dir / "revere_cloud_terms.json");
    RTF_ASSERT(terms.find(REVERE_CLOUD_TERMS_VERSION) != string::npos);
    RTF_ASSERT(terms.find("accepted_at") != string::npos);
}

void test_r_cloud_install::test_failed_install()
{
    fake_host host;
    host.install_result.status = r_plugin_install::check_failed;
    host.install_result.check = r_plugin_check::bad_signature;
    host.install_result.detail = "bad_signature: no trusted key signed the manifest";
    r_cloud_install ci(host.deps());
    string why;
    RTF_ASSERT(ci.start(REVERE_CLOUD_TERMS_VERSION, why));
    auto s = _wait(ci);
    RTF_ASSERT(s.state == r_cloud_state::not_installed);
    RTF_ASSERT(s.error_kind == "check_failed");
    RTF_ASSERT(s.error_detail.find("no trusted key") != string::npos);
    RTF_ASSERT(s.can_install);
    RTF_ASSERT(host.load_paths.empty());

    // Installed but not loadable.
    host.install_result.status = r_plugin_install::ok;
    host.load_ok = false;
    RTF_ASSERT(ci.start("", why));   // the terms were accepted the first time
    s = _wait(ci);
    RTF_ASSERT(s.error_kind == "load_failed");
    RTF_ASSERT(s.error_detail == "not a system plugin");

    // A try that works clears the error.
    host.load_ok = true;
    RTF_ASSERT(ci.start("", why));
    s = _wait(ci);
    RTF_ASSERT(s.state == r_cloud_state::installed);
    RTF_ASSERT(s.error_kind.empty());
    RTF_ASSERT(s.error_detail.empty());
}

void test_r_cloud_install::test_terms_kept()
{
    string why;
    {
        fake_host host;
        r_cloud_install ci(host.deps());
        RTF_ASSERT(ci.start(REVERE_CLOUD_TERMS_VERSION, why));
        _wait(ci);
    }
    {
        // Another run of revere remembers them.
        fake_host host;
        r_cloud_install ci(host.deps());
        RTF_ASSERT(ci.status().terms_accepted);
        RTF_ASSERT(ci.start("", why));
        _wait(ci);
    }
    {
        // Terms accepted at an older version must be accepted again.
        ofstream(s_dir / "revere_cloud_terms.json") << "{\"version\": \"2020-01-01\", \"accepted_at\": \"2020-01-01T00:00:00Z\"}";
        fake_host host;
        r_cloud_install ci(host.deps());
        RTF_ASSERT(!ci.status().terms_accepted);
        RTF_ASSERT(!ci.start("", why));
    }
    {
        // A file that isn't json is no acceptance, and no crash.
        ofstream(s_dir / "revere_cloud_terms.json") << "not json";
        fake_host host;
        r_cloud_install ci(host.deps());
        RTF_ASSERT(!ci.status().terms_accepted);
    }
}

// A dev build with a base version installs too, with a warning that names the base
// before and the release after; a release build has no warning.
void test_r_cloud_install::test_dev_build()
{
    {
        fake_host host;
        r_cloud_install ci(host.deps());
        RTF_ASSERT(ci.status().dev_warning.empty());
    }

    fake_host host;
    host.install_result.release_version = "0.0.41";
    auto d = host.deps(false);
    d.revere_version = "0.0.42-dirty";
    d.dev_base_version = "0.0.42";
    r_cloud_install ci(d);
    auto s = ci.status();
    RTF_ASSERT(s.can_install);
    RTF_ASSERT(s.dev_warning.find("Dev build (0.0.42-dirty)") == 0);
    RTF_ASSERT(s.dev_warning.find("at or below v0.0.42, for testing. It may not match this build.") != string::npos);

    string why;
    RTF_ASSERT(ci.start(REVERE_CLOUD_TERMS_VERSION, why));
    s = _wait(ci);
    RTF_ASSERT(s.state == r_cloud_state::installed);
    RTF_ASSERT(s.error_kind.empty());
    RTF_ASSERT(s.dev_warning == "Dev build (0.0.42-dirty): the cloud plugin was installed from release v0.0.41, for testing. It may not match this build.");
    RTF_ASSERT_EQUAL(host.installs.load(), 1);
}

// A plugin that needs updating is checked for an update in the background; nothing
// else is, and the update itself waits for start().
void test_r_cloud_install::test_check_for_update()
{
    {
        // Not installed, loaded, or failed its check: no check.
        fake_host host;
        r_cloud_install ci(host.deps());
        ci.check_for_update();
        host.loaded = {REVERE_CLOUD_PLUGIN_NAME};
        ci.check_for_update();
        host.loaded.clear();
        host.skipped = {_skipped(r_plugin_check::hash_mismatch, "")};
        ci.check_for_update();
        RTF_ASSERT_EQUAL(host.checks.load(), 0);
        RTF_ASSERT(ci.status().update_check == r_cloud_update_check::not_checked);
    }
    {
        // A build that can't install doesn't check.
        fake_host host;
        host.skipped = {_skipped(r_plugin_check::wrong_version, "built for revere 0.0.43")};
        r_cloud_install ci(host.deps(false));
        ci.check_for_update();
        RTF_ASSERT_EQUAL(host.checks.load(), 0);
    }
    {
        // Needs updating, and the release has it: available, and nothing installed yet.
        fake_host host;
        host.skipped = {_skipped(r_plugin_check::wrong_version, "built for revere 0.0.43")};
        host.hold_check = true;
        r_cloud_install ci(host.deps());
        ci.check_for_update();
        RTF_ASSERT(ci.status().update_check == r_cloud_update_check::checking);
        ci.check_for_update();   // one at a time
        host.hold_check = false;
        auto s = _wait_check(ci);
        RTF_ASSERT_EQUAL(host.checks.load(), 1);
        RTF_ASSERT(s.state == r_cloud_state::needs_update);
        RTF_ASSERT(s.update_check == r_cloud_update_check::available);
        RTF_ASSERT(s.update_version == "0.0.44");
        RTF_ASSERT(s.can_install);
        RTF_ASSERT_EQUAL(host.installs.load(), 0);

        // The user says yes.
        string why;
        RTF_ASSERT(ci.start(REVERE_CLOUD_TERMS_VERSION, why));
        s = _wait(ci);
        RTF_ASSERT(s.state == r_cloud_state::installed);
        RTF_ASSERT_EQUAL(host.installs.load(), 1);
    }
    {
        // None found: unavailable, with why.
        fake_host host;
        host.skipped = {_skipped(r_plugin_check::no_manifest, "no manifest")};
        host.check_result = r_plugin_install_result();
        host.check_result.status = r_plugin_install::not_available;
        host.check_result.detail = "this release has no plugin for windows x86_64";
        r_cloud_install ci(host.deps());
        ci.check_for_update();
        auto s = _wait_check(ci);
        RTF_ASSERT(s.update_check == r_cloud_update_check::unavailable);
        RTF_ASSERT(s.update_version.empty());
        RTF_ASSERT(s.update_detail == "not_available: this release has no plugin for windows x86_64");
    }
    {
        // A check that throws is unavailable too.
        fake_host host;
        host.skipped = {_skipped(r_plugin_check::wrong_version, "")};
        auto d = host.deps();
        d.check = []() -> r_plugin_install_result { throw runtime_error("no network"); };
        r_cloud_install ci(d);
        ci.check_for_update();
        auto s = _wait_check(ci);
        RTF_ASSERT(s.update_check == r_cloud_update_check::unavailable);
        RTF_ASSERT(s.update_detail == "download_failed: no network");
    }
}

// A recorder that is paired and has no record of the terms, as one set up with Revere Cloud's own installer: pairing
// counts as accepting one fixed version, and the record says so.
void test_r_cloud_install::test_terms_by_pairing()
{
    auto file = s_dir / "revere_cloud_terms.json";
    auto accepted = [&](bool paired) {
        fake_host host;
        auto d = host.deps();
        d.paired = [paired]() { return paired; };
        return r_cloud_install(d).status().terms_accepted;
    };
    fs::remove(file);
    RTF_ASSERT(!accepted(false));
    RTF_ASSERT(!fs::exists(file));

    RTF_ASSERT(accepted(true));
    auto record = _read(file);
    RTF_ASSERT(record.find("\"by\": \"pairing\"") != string::npos);
    RTF_ASSERT(record.find(string("\"version\": \"") + REVERE_CLOUD_TERMS_VERSION_BY_PAIRING + "\"") != string::npos);
    RTF_ASSERT(record.find("accepted_at") == string::npos);   // when it was isn't known
    // It lasts, also once the recorder is no longer paired, and isn't written again.
    RTF_ASSERT(accepted(false));
    RTF_ASSERT(accepted(true));
    RTF_ASSERT(_read(file) == record);

    // Never in place of a record that is there: an older version still asks, and so does a file that can't be read.
    for(const string& there : {string("{\"version\": \"2020-01-01\", \"accepted_at\": \"2020-01-01T00:00:00Z\"}"), string("not json")})
    {
        { ofstream(file) << there; }
        RTF_ASSERT(!accepted(true));
        RTF_ASSERT(_read(file) == there);
    }
}

void test_r_cloud_install::test_paired()
{
    auto config = s_dir / "config" / "revere_cloud_cfg.json";
    fs::create_directories(config.parent_path());
    auto paired = [&](const string& text) {
        { ofstream(config) << text; }
        return revere_cloud_paired(s_dir.string());
    };
    RTF_ASSERT(!revere_cloud_paired(s_dir.string()));
    RTF_ASSERT(paired("{\"revere_cloud_gateway_id\": \"g\", \"revere_cloud_access_token\": \"t\"}"));
    // Removed from its account, or never finished pairing.
    RTF_ASSERT(!paired("{\"revere_cloud_gateway_id\": \"g\", \"revere_cloud_access_token\": \"\"}"));
    RTF_ASSERT(!paired("{\"revere_cloud_gateway_id\": \"g\"}"));
    RTF_ASSERT(!paired("{\"revere_cloud_access_token\": \"t\"}"));
    RTF_ASSERT(!paired("{\"revere_cloud_gateway_id\": 1, \"revere_cloud_access_token\": \"t\"}"));
    RTF_ASSERT(!paired("[]"));
    RTF_ASSERT(!paired("not json"));
}
