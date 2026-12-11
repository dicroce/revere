#include "test_r_self_update.h"
#include "r_vss/r_self_update.h"
#include "r_vss/r_self_updater.h"
#include "r_vss/r_release_feed.h"
#include "r_utils/r_exception.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <sys/stat.h>
#ifndef IS_WINDOWS
#include <unistd.h>
#endif
#include <vector>

using namespace r_vss;
using namespace r_utils;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_self_update);

namespace
{
// A P-256 key made only for these fixtures; its private half was deleted once they were signed.
static const std::string UPDATE_TEST_KEY =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE/sdf/XpADOQYOZ9ir7YvHerBqF0R\n"
    "6tzwXRsFoam52/iVxfuuVMpTCsiB6GcztAtIYDafgLsYZ+yTgt4wKqYMOw==\n"
    "-----END PUBLIC KEY-----\n";

static const std::string MANIFEST = "{\"format\":1,\"version\":\"0.0.60\",\"platform\":\"linux\",\"arch\":\"x86_64\",\"min_from_version\":\"0.0.50\",\"notes_url\":\"https://example.com/notes/0.0.60\",\"held\":false,\"assets\":[{\"kind\":\"appimage\",\"file\":\"revere-v0.0.60-linux-x86_64.AppImage\",\"size\":18,\"sha256\":\"5e6585aab17d465b816c10e082a7069174527b6eec5d32ae97c83fa9dc9c271b\"}]}";
// openssl dgst -sha256 -sign, as hex (verifies: True)
static const std::string MANIFEST_SIG_HEX = "3045022053541671196d84e4aac753707c06b087379f240e93560d9e3b6cae0fa6b1e6e7022100bc8c99addcb7b69e496866ae49021671d42583a11ce2728e09446c4b5f9c0930";

static const std::string MANIFEST_HELD = "{\"format\":1,\"version\":\"0.0.60\",\"platform\":\"linux\",\"arch\":\"x86_64\",\"min_from_version\":\"0.0.50\",\"notes_url\":\"https://example.com/notes/0.0.60\",\"held\":true,\"assets\":[{\"kind\":\"appimage\",\"file\":\"revere-v0.0.60-linux-x86_64.AppImage\",\"size\":18,\"sha256\":\"5e6585aab17d465b816c10e082a7069174527b6eec5d32ae97c83fa9dc9c271b\"}]}";
// openssl dgst -sha256 -sign, as hex (verifies: True)
static const std::string MANIFEST_HELD_SIG_HEX = "3045022030c88a4121b204fac7d30650e3a85201890c8beff9cfc73bb23e3645877e319b022100896cc6511655cca4dc120cf470afdf62368ed6c226543e8c9ab77e6c64c7fbe2";

static const std::string MANIFEST_MIN_FROM = "{\"format\":1,\"version\":\"0.0.60\",\"platform\":\"linux\",\"arch\":\"x86_64\",\"min_from_version\":\"0.0.59\",\"notes_url\":\"https://example.com/notes/0.0.60\",\"held\":false,\"assets\":[{\"kind\":\"appimage\",\"file\":\"revere-v0.0.60-linux-x86_64.AppImage\",\"size\":18,\"sha256\":\"5e6585aab17d465b816c10e082a7069174527b6eec5d32ae97c83fa9dc9c271b\"}]}";
// openssl dgst -sha256 -sign, as hex (verifies: True)
static const std::string MANIFEST_MIN_FROM_SIG_HEX = "304502206f9468cbcb16f95577f4cfea48c2c96a02c637bac237b33828ba07f05f237f17022100a087fb3cb3442b78de60aeba70ba0aabef3cd42eea5190ffee43450d50f39ad8";

static const std::string ASSET = "new appimage bytes";

static const string RELEASES =
    "[{\"tag_name\":\"v0.0.61-rc1\",\"prerelease\":true,\"assets\":[]},"
    "{\"tag_name\":\"v0.0.60\",\"assets\":[{\"name\":\"revere-v0.0.60-linux-update.json\"}]},"
    "{\"tag_name\":\"v0.0.59\",\"assets\":[]},"
    "{\"tag_name\":\"v0.0.58\",\"assets\":[]}]";

vector<uint8_t> bytes(const string& s) { return vector<uint8_t>(s.begin(), s.end()); }

vector<uint8_t> from_hex(const string& h)
{
    vector<uint8_t> out;
    for(size_t i = 0; i + 1 < h.size(); i += 2)
        out.push_back((uint8_t)stoi(h.substr(i, 2), nullptr, 16));
    return out;
}

// A feed: serves bodies by URL and 404s the rest, as http_get does.
struct fake_feed
{
    r_release_feed feed {release_feed_at("https://feed.test")};
    map<string, vector<uint8_t>> files;
    vector<string> fetched;
    bool releases_down {false};

    fake_feed()
    {
        files[feed.releases] = bytes(RELEASES);
        serve_manifest("linux", MANIFEST, MANIFEST_SIG_HEX);
    }
    string manifest_url(const string& platform) const { return release_asset_url(feed, "0.0.60", update_manifest_name("0.0.60", platform, "x86_64")); }
    void serve_manifest(const string& platform, const string& text, const string& sig_hex)
    {
        files[manifest_url(platform)] = bytes(text);
        files[manifest_url(platform) + ".sig"] = from_hex(sig_hex);
    }
    r_release_fetch fetch()
    {
        return [this](const string& url, size_t max_bytes) -> vector<uint8_t> {
            fetched.push_back(url);
            if(releases_down && url == feed.releases)
                R_THROW(("connection refused"));
            auto it = files.find(url);
            if(it == files.end())
                R_STHROW(r_not_found_exception, ("Not found: %s", url.c_str()));
            if(it->second.size() > max_bytes)
                R_THROW(("too big"));
            return it->second;
        };
    }
};

r_update_check check(fake_feed& f, const string& running, r_install_kind kind, const string& skipped = string(),
                     const string& platform = "linux", const vector<string>& keys = {UPDATE_TEST_KEY})
{
    return check_for_update(f.fetch(), f.feed, keys, running, kind, platform, "x86_64", skipped);
}

string replace(string s, const string& a, const string& b)
{
    auto at = s.find(a);
    if(at != string::npos)
        s.replace(at, a.size(), b);
    return s;
}

string temp_dir(const string& name)
{
    auto d = filesystem::temp_directory_path() / ("r_self_update_" + name + "_" + to_string(chrono::steady_clock::now().time_since_epoch().count()));
    filesystem::remove_all(d);
    filesystem::create_directories(d);
    return d.string();
}

string read(const string& path)
{
    ifstream in(path, ios::binary);
    stringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

void write(const string& path, const string& text)
{
    ofstream out(path, ios::binary);
    out << text;
}
}

void test_r_self_update::test_install_kind()
{
    r_install_facts f;
    f.platform = "linux";
    f.appimage = "/home/a/Revere.AppImage";
    RTF_ASSERT(detect_install_kind(f) == r_install_kind::appimage);

    // Updated another way, or not a release: those win over anything else.
    auto service = f; service.system_service = true;
    RTF_ASSERT(detect_install_kind(service) == r_install_kind::service);
    auto dev = service; dev.dev_build = true;
    RTF_ASSERT(detect_install_kind(dev) == r_install_kind::dev_build);
    auto snap = dev; snap.snap = "/snap/revere/12";
    RTF_ASSERT(detect_install_kind(snap) == r_install_kind::snap);
    auto box = snap; box.appliance = true;
    RTF_ASSERT(detect_install_kind(box) == r_install_kind::appliance);

    r_install_facts deb; deb.platform = "linux"; deb.dpkg_owns_exe = true;
    RTF_ASSERT(detect_install_kind(deb) == r_install_kind::deb);
    deb.system_service = true;
    RTF_ASSERT(detect_install_kind(deb) == r_install_kind::service);

    r_install_facts win; win.platform = "windows"; win.windows_installed = true;
    RTF_ASSERT(detect_install_kind(win) == r_install_kind::windows_installer);
    win.platform = "linux";
    RTF_ASSERT(detect_install_kind(win) == r_install_kind::unknown);

    r_install_facts mac; mac.platform = "macos";
    mac.exe_path = "/Applications/Revere.app/Contents/MacOS/revere";
    RTF_ASSERT(detect_install_kind(mac) == r_install_kind::macos_app);
    mac.exe_path = "/Users/a/Applications/Revere.app/Contents/MacOS/revere";
    RTF_ASSERT(detect_install_kind(mac) == r_install_kind::macos_app);
    mac.exe_path = "/Users/a/Downloads/Revere.app/Contents/MacOS/revere";
    RTF_ASSERT(detect_install_kind(mac) == r_install_kind::unknown);

    r_install_facts bare; bare.platform = "linux"; bare.exe_path = "/home/a/build/bin/revere";
    RTF_ASSERT(detect_install_kind(bare) == r_install_kind::unknown);

    RTF_ASSERT(!checks_for_updates(r_install_kind::snap));
    RTF_ASSERT(!checks_for_updates(r_install_kind::appliance));
    RTF_ASSERT(!checks_for_updates(r_install_kind::dev_build));
    RTF_ASSERT(checks_for_updates(r_install_kind::service));
    RTF_ASSERT(checks_for_updates(r_install_kind::unknown));
    RTF_ASSERT(installs_itself(r_install_kind::appimage));
    RTF_ASSERT(!installs_itself(r_install_kind::service));
    RTF_ASSERT(!installs_itself(r_install_kind::deb));
    RTF_ASSERT(!installs_itself(r_install_kind::windows_installer));
}

void test_r_self_update::test_parse_manifest()
{
    r_update_manifest m;
    RTF_ASSERT(parse_update_manifest(MANIFEST, "0.0.60", "linux", "x86_64", m).empty());
    RTF_ASSERT(m.version == "0.0.60" && m.platform == "linux" && m.arch == "x86_64");
    RTF_ASSERT(m.min_from_version == "0.0.50");
    RTF_ASSERT(m.notes_url == "https://example.com/notes/0.0.60");
    RTF_ASSERT(!m.held);
    RTF_ASSERT(m.assets.size() == 1);
    RTF_ASSERT(m.assets[0].kind == "appimage" && m.assets[0].size == ASSET.size());
    RTF_ASSERT(update_asset_for(m, r_install_kind::appimage) == &m.assets[0]);
    RTF_ASSERT(update_asset_for(m, r_install_kind::deb) == nullptr);
    RTF_ASSERT(update_asset_for(m, r_install_kind::service) == nullptr);
    RTF_ASSERT(update_manifest_name("0.0.60", "linux", "x86_64") == "revere-v0.0.60-linux-x86_64-update.json");
    RTF_ASSERT(update_manifest_name("0.0.60", "linux", "arm64") == "revere-v0.0.60-linux-arm64-update.json");
}

void test_r_self_update::test_parse_manifest_rejects()
{
    r_update_manifest m;
    // Another release's, or another machine's: an older signed manifest can't stand in for a newer one.
    RTF_ASSERT(!parse_update_manifest(MANIFEST, "0.0.61", "linux", "x86_64", m).empty());
    RTF_ASSERT(!parse_update_manifest(MANIFEST, "0.0.60", "windows", "x86_64", m).empty());
    RTF_ASSERT(!parse_update_manifest(MANIFEST, "0.0.60", "linux", "arm64", m).empty());
    // Malformed.
    RTF_ASSERT(!parse_update_manifest("not json", "0.0.60", "linux", "x86_64", m).empty());
    RTF_ASSERT(!parse_update_manifest(replace(MANIFEST, "\"format\":1", "\"format\":2"), "0.0.60", "linux", "x86_64", m).empty());
    RTF_ASSERT(!parse_update_manifest(replace(MANIFEST, "\"held\":false", "\"held\":\"no\""), "0.0.60", "linux", "x86_64", m).empty());
    RTF_ASSERT(!parse_update_manifest(replace(MANIFEST, "https://example.com", "http://example.com"), "0.0.60", "linux", "x86_64", m).empty());
    RTF_ASSERT(!parse_update_manifest(replace(MANIFEST, "\"file\":\"revere-", "\"file\":\"../revere-"), "0.0.60", "linux", "x86_64", m).empty());
    RTF_ASSERT(!parse_update_manifest(replace(MANIFEST, "\"size\":" + to_string(ASSET.size()), "\"size\":0"), "0.0.60", "linux", "x86_64", m).empty());
    RTF_ASSERT(!parse_update_manifest(replace(MANIFEST, "\"size\":" + to_string(ASSET.size()), "\"size\":-1"), "0.0.60", "linux", "x86_64", m).empty());
    auto sha_at = MANIFEST.find("\"sha256\":\"") + 10;
    auto upper = MANIFEST; upper[sha_at] = (char)toupper(upper[sha_at] == 'a' ? 'b' : 'a');
    RTF_ASSERT(!parse_update_manifest(upper, "0.0.60", "linux", "x86_64", m).empty());
    RTF_ASSERT(!parse_update_manifest(replace(MANIFEST, ",\"sha256\"", ",\"sha\""), "0.0.60", "linux", "x86_64", m).empty());
}

void test_r_self_update::test_newest_release_after()
{
    auto releases = parse_published_releases(RELEASES);
    RTF_ASSERT(newest_release_after(releases, "0.0.58") == "0.0.60");
    RTF_ASSERT(newest_release_after(releases, "0.0.59") == "0.0.60");
    RTF_ASSERT(newest_release_after(releases, "0.0.60") == "");
    RTF_ASSERT(newest_release_after(releases, "0.0.61") == "");   // the prerelease isn't offered
    RTF_ASSERT(newest_release_after({}, "0.0.58") == "");
}

void test_r_self_update::test_check_offers_install()
{
    fake_feed f;
    auto c = check(f, "0.0.59", r_install_kind::appimage);
    RTF_ASSERT(c.state == r_update_state::available);
    RTF_ASSERT(c.version == "0.0.60");
    RTF_ASSERT(c.can_install);
    RTF_ASSERT(c.asset.kind == "appimage" && c.asset.size == ASSET.size());
    RTF_ASSERT(c.notes_url == "https://example.com/notes/0.0.60");
    // It never downloads the installer: only the list, the manifest and its signature.
    RTF_ASSERT(f.fetched.size() == 3);
}

void test_r_self_update::test_check_manual_and_none()
{
    fake_feed f;
    // A service is told, never replaced from inside.
    auto service = check(f, "0.0.59", r_install_kind::service);
    RTF_ASSERT(service.state == r_update_state::available && !service.can_install);
    RTF_ASSERT(service.manual.find("--install-service") != string::npos);
    auto unknown = check(f, "0.0.59", r_install_kind::unknown);
    RTF_ASSERT(unknown.state == r_update_state::available && !unknown.can_install && !unknown.manual.empty());

    // Up to date, or skipped: nothing offered, and no manifest fetched.
    fake_feed g;
    RTF_ASSERT(check(g, "0.0.60", r_install_kind::appimage).state == r_update_state::up_to_date);
    RTF_ASSERT(check(g, "0.0.59", r_install_kind::appimage, "0.0.60").state == r_update_state::up_to_date);
    RTF_ASSERT(g.fetched.size() == 2);

    // Kinds that are updated another way don't even ask.
    fake_feed h;
    RTF_ASSERT(check(h, "0.0.59", r_install_kind::dev_build).state == r_update_state::off);
    RTF_ASSERT(check(h, "0.0.59", r_install_kind::snap).state == r_update_state::off);
    RTF_ASSERT(check(h, "0.0.59", r_install_kind::appliance).state == r_update_state::off);
    RTF_ASSERT(h.fetched.empty());

    // Held back: not offered.
    fake_feed held;
    held.serve_manifest("linux", MANIFEST_HELD, MANIFEST_HELD_SIG_HEX);
    auto hc = check(held, "0.0.59", r_install_kind::appimage);
    RTF_ASSERT(hc.state == r_update_state::up_to_date && hc.version.empty());

    // Too old to update in place: told, not installed.
    fake_feed min_from;
    min_from.serve_manifest("linux", MANIFEST_MIN_FROM, MANIFEST_MIN_FROM_SIG_HEX);
    auto mc = check(min_from, "0.0.58", r_install_kind::appimage);
    RTF_ASSERT(mc.state == r_update_state::available && !mc.can_install);
    RTF_ASSERT(mc.detail.find("0.0.59") != string::npos);
    RTF_ASSERT(check(min_from, "0.0.59", r_install_kind::appimage).can_install);

    // A release with no update manifest (one from before them): told, pointing at the release page.
    fake_feed none;
    none.files.erase(none.manifest_url("linux"));
    none.files.erase(none.manifest_url("linux") + ".sig");
    auto nc = check(none, "0.0.59", r_install_kind::appimage);
    RTF_ASSERT(nc.state == r_update_state::available && !nc.can_install && !nc.manual.empty());
}

void test_r_self_update::test_check_refuses_bad_feed()
{
    // Another manifest's signature.
    fake_feed bad_sig;
    bad_sig.serve_manifest("linux", MANIFEST, MANIFEST_HELD_SIG_HEX);
    auto b = check(bad_sig, "0.0.59", r_install_kind::appimage);
    RTF_ASSERT(b.state == r_update_state::failed && !b.can_install);

    // Signed, but not by a key this build trusts.
    fake_feed f;
    RTF_ASSERT(check(f, "0.0.59", r_install_kind::appimage, string(), "linux", {}).state == r_update_state::failed);

    // Signed and trusted, but for another platform than the one asking.
    fake_feed other;
    other.serve_manifest("windows", MANIFEST, MANIFEST_SIG_HEX);
    auto o = check(other, "0.0.59", r_install_kind::windows_installer, string(), "windows");
    RTF_ASSERT(o.state == r_update_state::failed);

    // Changed after signing.
    fake_feed changed;
    changed.serve_manifest("linux", replace(MANIFEST, "0.0.50", "0.0.10"), MANIFEST_SIG_HEX);
    RTF_ASSERT(check(changed, "0.0.59", r_install_kind::appimage).state == r_update_state::failed);

    // The feed down.
    fake_feed down;
    down.releases_down = true;
    RTF_ASSERT(check(down, "0.0.59", r_install_kind::appimage).state == r_update_state::failed);
}

void test_r_self_update::test_download()
{
    auto dir = temp_dir("download");
    fake_feed f;
    auto c = check(f, "0.0.59", r_install_kind::appimage);
    RTF_ASSERT(c.can_install);
    auto url = release_asset_url(f.feed, "0.0.60", c.asset.file);

    f.files[url] = bytes(ASSET);
    RTF_ASSERT(download_update_asset(f.fetch(), f.feed, "0.0.60", c.asset, dir + "/new").empty());
    RTF_ASSERT(read(dir + "/new") == ASSET);

    // Longer than signed: refused at the fetch, nothing written.
    f.files[url] = bytes(ASSET + "x");
    RTF_ASSERT(!download_update_asset(f.fetch(), f.feed, "0.0.60", c.asset, dir + "/long").empty());
    RTF_ASSERT(!filesystem::exists(dir + "/long"));
    // Shorter.
    f.files[url] = bytes(ASSET.substr(1));
    RTF_ASSERT(!download_update_asset(f.fetch(), f.feed, "0.0.60", c.asset, dir + "/short").empty());
    RTF_ASSERT(!filesystem::exists(dir + "/short"));
    // The right size, other bytes.
    auto other = ASSET; other[0] = other[0] == 'x' ? 'y' : 'x';
    f.files[url] = bytes(other);
    RTF_ASSERT(!download_update_asset(f.fetch(), f.feed, "0.0.60", c.asset, dir + "/other").empty());
    RTF_ASSERT(!filesystem::exists(dir + "/other"));
    filesystem::remove_all(dir);
}

void test_r_self_update::test_swap_and_restore()
{
    auto dir = temp_dir("swap");
    auto app = dir + "/Revere.AppImage";
    write(app, "old");
    write(dir + "/fresh", "new");
    RTF_ASSERT(swap_appimage(app, dir + "/fresh").empty());
    RTF_ASSERT(read(app) == "new");
    RTF_ASSERT(read(app + ".previous") == "old");
    RTF_ASSERT(!filesystem::exists(dir + "/fresh"));
    struct stat st;
    RTF_ASSERT(stat(app.c_str(), &st) == 0 && (st.st_mode & 0111) == 0111);

    RTF_ASSERT(restore_appimage(app).empty());
    RTF_ASSERT(read(app) == "old");
    RTF_ASSERT(!filesystem::exists(app + ".previous"));
    RTF_ASSERT(!restore_appimage(app).empty());   // nothing left to restore

    // A fresh file that isn't there: the current one stays where it was.
    RTF_ASSERT(!swap_appimage(app, dir + "/missing").empty());
    RTF_ASSERT(read(app) == "old");
    filesystem::remove_all(dir);
}

namespace
{
string asset_url()
{
    return "https://feed.test/v0.0.60/revere-v0.0.60-linux-x86_64.AppImage";
}

r_self_updater::deps updater_deps(fake_feed& f, const string& dir, r_install_kind kind = r_install_kind::appimage)
{
    r_self_updater::deps d;
    d.fetch = f.fetch();
    d.feed = f.feed;
    d.keys = {UPDATE_TEST_KEY};
    d.running = "0.0.58";
    d.kind = kind;
    d.platform = "linux";
    d.arch = "x86_64";
    d.appimage = dir + "/Revere.AppImage";
    d.state_dir = dir;
    return d;
}

size_t releases_fetched(const fake_feed& f)
{
    size_t n = 0;
    for(const auto& u : f.fetched)
        n += u == f.feed.releases ? 1 : 0;
    return n;
}
}

void test_r_self_update::test_updater_check_and_install()
{
    auto dir = temp_dir("updater");
    fake_feed f;
    f.files[asset_url()] = bytes(ASSET);
    auto d = updater_deps(f, dir);
    write(d.appimage, "old appimage bytes");

    r_self_updater u(d);
    RTF_ASSERT(u.status().check.state == r_update_state::off);
    RTF_ASSERT(u.status().checked_at_ms == 0);
    string why;
    RTF_ASSERT(!u.install("0.0.60", why));   // nothing offered yet
    RTF_ASSERT(!why.empty());

    u.check();
    u.wait_idle();
    auto s = u.status();
    RTF_ASSERT(!s.checking);
    RTF_ASSERT(s.checked_at_ms > 0);
    RTF_ASSERT(s.check.state == r_update_state::available);
    RTF_ASSERT(s.check.version == "0.0.60");
    RTF_ASSERT(s.check.can_install);

    why.clear();
    RTF_ASSERT(!u.install("0.0.59", why));   // only the version on offer
    RTF_ASSERT(!why.empty());
    RTF_ASSERT(read(d.appimage) == "old appimage bytes");

    RTF_ASSERT(u.install("0.0.60", why));
    u.wait_idle();
    s = u.status();
    RTF_ASSERT(!s.installing);
    RTF_ASSERT(s.install_error.empty());
    RTF_ASSERT(s.restart_needed);
    RTF_ASSERT(read(d.appimage) == ASSET);
    RTF_ASSERT(read(d.appimage + ".previous") == "old appimage bytes");
    RTF_ASSERT(filesystem::exists(d.appimage + ".trial"));
    RTF_ASSERT(!filesystem::exists(d.appimage + ".download"));

    why.clear();
    RTF_ASSERT(!u.install("0.0.60", why));   // already in place: a restart is what's left
    RTF_ASSERT(why.find("restart") != string::npos);
    filesystem::remove_all(dir);
}

void test_r_self_update::test_updater_refuses_bad_download()
{
    auto dir = temp_dir("updater_bad");
    fake_feed f;
    f.files[asset_url()] = bytes("new appimage byteZ");   // the signed size, the wrong hash
    auto d = updater_deps(f, dir);
    write(d.appimage, "old appimage bytes");

    r_self_updater u(d);
    u.check();
    u.wait_idle();
    string why;
    RTF_ASSERT(u.install("0.0.60", why));
    u.wait_idle();
    auto s = u.status();
    RTF_ASSERT(!s.install_error.empty());
    RTF_ASSERT(!s.restart_needed);
    RTF_ASSERT(read(d.appimage) == "old appimage bytes");
    RTF_ASSERT(!filesystem::exists(d.appimage + ".previous"));
    RTF_ASSERT(!filesystem::exists(d.appimage + ".download"));
    RTF_ASSERT(!filesystem::exists(d.appimage + ".trial"));

    // A kind that can't install itself is never offered the install.
    fake_feed g;
    auto dir2 = temp_dir("updater_service");
    r_self_updater svc(updater_deps(g, dir2, r_install_kind::service));
    svc.check();
    svc.wait_idle();
    RTF_ASSERT(svc.status().check.state == r_update_state::available);
    RTF_ASSERT(!svc.status().check.can_install);
    why.clear();
    RTF_ASSERT(!svc.install("0.0.60", why));
    RTF_ASSERT(why.find("apt") != string::npos);

#ifndef IS_WINDOWS
    // An AppImage in a folder Revere can't write (root's /opt, say): told what to do instead of offered the install.
    if(geteuid() != 0)
    {
        fake_feed h;
        auto dir3 = temp_dir("updater_readonly");
        auto d3 = updater_deps(h, dir3);
        d3.state_dir.clear();
        write(d3.appimage, "old appimage bytes");
        filesystem::permissions(dir3, filesystem::perms::owner_read | filesystem::perms::owner_exec);
        r_self_updater ro(d3);
        ro.check();
        ro.wait_idle();
        filesystem::permissions(dir3, filesystem::perms::owner_all);
        RTF_ASSERT(ro.status().check.state == r_update_state::available);
        RTF_ASSERT(!ro.status().check.can_install);
        RTF_ASSERT(ro.status().check.manual.find("can't replace its AppImage") != string::npos);
        filesystem::remove_all(dir3);
    }
#endif
    filesystem::remove_all(dir);
    filesystem::remove_all(dir2);
}

void test_r_self_update::test_updater_skip_and_schedule()
{
    auto dir = temp_dir("updater_skip");
    fake_feed f;
    int64_t now = 1000;
    auto d = updater_deps(f, dir);
    d.now_ms = [&now]() { return now; };

    {
        r_self_updater u(d);
        u.check_if_due();   // never checked: checks
        u.wait_idle();
        RTF_ASSERT(releases_fetched(f) == 1);
        RTF_ASSERT(u.status().check.state == r_update_state::available);

        string why;
        RTF_ASSERT(u.skip("0.0.60", why));
        RTF_ASSERT(u.status().skipped == "0.0.60");
        RTF_ASSERT(u.status().check.state == r_update_state::up_to_date);

        now += 60LL * 60 * 1000;   // an hour on: not due
        u.check_if_due();
        u.wait_idle();
        RTF_ASSERT(releases_fetched(f) == 1);
        now += 24LL * 60 * 60 * 1000;   // a day on: due
        u.check_if_due();
        u.wait_idle();
        RTF_ASSERT(releases_fetched(f) == 2);
        RTF_ASSERT(u.status().check.state == r_update_state::up_to_date);   // still skipped
    }

    // The skip is kept across a restart, and can be taken back.
    r_self_updater again(d);
    RTF_ASSERT(again.status().skipped == "0.0.60");
    string why;
    RTF_ASSERT(again.skip("", why));
    again.check();
    again.wait_idle();
    RTF_ASSERT(again.status().check.state == r_update_state::available);

    // Kinds that are updated some other way never check.
    fake_feed s;
    auto dir2 = temp_dir("updater_snap");
    r_self_updater snap(updater_deps(s, dir2, r_install_kind::snap));
    snap.check();
    snap.wait_idle();
    RTF_ASSERT(s.fetched.empty());
    RTF_ASSERT(snap.status().check.state == r_update_state::off);
    filesystem::remove_all(dir);
    filesystem::remove_all(dir2);
}

void test_r_self_update::test_update_trial()
{
    auto dir = temp_dir("trial");
    auto appimage = dir + "/Revere.AppImage";
    string detail;

    // No trial: nothing to do.
    write(appimage, "new");
    RTF_ASSERT(!update_trial_on_start(appimage, detail));

    // The new version starts, then doesn't confirm before a second start: the previous one comes back.
    write(appimage + ".previous", "old");
    RTF_ASSERT(begin_update_trial(appimage, "0.0.58", "0.0.60").empty());
    RTF_ASSERT(!update_trial_on_start(appimage, detail));
    RTF_ASSERT(detail.find("0.0.60") != string::npos);
    RTF_ASSERT(read(appimage) == "new");
    RTF_ASSERT(update_trial_on_start(appimage, detail));
    RTF_ASSERT(detail.find("0.0.58") != string::npos);
    RTF_ASSERT(read(appimage) == "old");
    RTF_ASSERT(!filesystem::exists(appimage + ".trial"));
    RTF_ASSERT(!filesystem::exists(appimage + ".previous"));

    // The updater tells of it, and doesn't offer that version again.
    {
        fake_feed f;
        auto d = updater_deps(f, dir);
        RTF_ASSERT(d.appimage == appimage);
        r_self_updater u(d);
        RTF_ASSERT(u.status().rolled_back == "0.0.60");
        RTF_ASSERT(u.status().rolled_back_detail.find("0.0.58 is back") != string::npos);
        u.check();
        u.wait_idle();
        RTF_ASSERT(u.status().check.state == r_update_state::up_to_date);
    }

    // The new version starts and confirms: it stays, and the previous file is kept for going back by hand.
    write(appimage, "new");
    write(appimage + ".previous", "old");
    RTF_ASSERT(begin_update_trial(appimage, "0.0.58", "0.0.60").empty());
    RTF_ASSERT(!filesystem::exists(appimage + ".rolled_back"));   // a new attempt
    RTF_ASSERT(!update_trial_on_start(appimage, detail));
    update_trial_ok(appimage, "0.0.58");   // not this version's trial: it stays
    RTF_ASSERT(filesystem::exists(appimage + ".trial"));
    update_trial_ok(appimage, "0.0.60-dirty");
    RTF_ASSERT(!filesystem::exists(appimage + ".trial"));
    RTF_ASSERT(!update_trial_on_start(appimage, detail));
    RTF_ASSERT(read(appimage) == "new");
    RTF_ASSERT(read(appimage + ".previous") == "old");

    // An install while a version is on trial writes the next version's trial; the running one ending its own (its
    // minute up, or the clean quit that restarts into the next) leaves that one alone.
    RTF_ASSERT(begin_update_trial(appimage, "0.0.58", "0.0.60").empty());
    RTF_ASSERT(!update_trial_on_start(appimage, detail));
    RTF_ASSERT(begin_update_trial(appimage, "0.0.60", "0.0.61").empty());
    update_trial_ok(appimage, "0.0.60");
    RTF_ASSERT(read(appimage + ".trial").find("0.0.61") != string::npos);
    filesystem::remove_all(dir);
}
