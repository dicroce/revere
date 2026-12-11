#include "r_vss/r_self_update.h"
#include "r_vss/r_appliance.h"
#include "r_vss/r_build_info.h"
#include "r_vss/r_plugin_manifest.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_file.h"
#include "r_utils/r_sha256.h"
#include "r_utils/3rdparty/json/json.h"
#include <cstdio>
#include <cstdlib>
#ifndef IS_WINDOWS
#include <sys/stat.h>
#include <unistd.h>
#endif

using namespace r_vss;
using namespace r_utils;
using namespace std;

static const size_t MAX_RELEASES_BYTES = 4 * 1024 * 1024;
static const size_t MAX_MANIFEST_BYTES = 64 * 1024;

const char* r_vss::install_kind_name(r_install_kind kind)
{
    switch(kind)
    {
    case r_install_kind::appimage: return "appimage";
    case r_install_kind::windows_installer: return "windows_installer";
    case r_install_kind::macos_app: return "macos_app";
    case r_install_kind::deb: return "deb";
    case r_install_kind::service: return "service";
    case r_install_kind::snap: return "snap";
    case r_install_kind::appliance: return "appliance";
    case r_install_kind::dev_build: return "dev_build";
    default: return "unknown";
    }
}

static string _env(const char* name)
{
    auto v = getenv(name);
    return v ? string(v) : string();
}

r_install_facts r_vss::install_facts()
{
    r_install_facts f;
    auto release = revere_release_version();
    f.dev_build = revere_version() != release || release_base_version(release) != release;
    f.appliance = r_appliance::IMAGE_MARKER[0] != '\0' && r_fs::file_exists(r_appliance::IMAGE_MARKER);
    f.snap = _env("SNAP");
    f.appimage = _env("APPIMAGE");
    // systemd sets INVOCATION_ID for every unit it starts; a desktop session's own processes don't have it unless a
    // user unit started them, and those have XDG_RUNTIME_DIR. A system service has the first and not the second.
    f.system_service = !_env("INVOCATION_ID").empty() && _env("XDG_RUNTIME_DIR").empty();
    f.platform = plugin_platform();
#ifndef IS_WINDOWS
    char buf[4096];
    auto n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if(n > 0)
        f.exe_path = string(buf, (size_t)n);
    // The .deb installs to /opt/revere and leaves dpkg's file list beside it.
    f.dpkg_owns_exe = f.exe_path.rfind("/opt/revere/", 0) == 0 && r_fs::file_exists("/var/lib/dpkg/info/revere.list");
#endif
    // Windows (the installer's uninstall entry) and macOS (the bundle) are stubs in the prototype.
    return f;
}

r_install_kind r_vss::detect_install_kind(const r_install_facts& f)
{
    // Those that update some other way come first, whatever else is true.
    if(f.appliance)
        return r_install_kind::appliance;
    if(!f.snap.empty())
        return r_install_kind::snap;
    if(f.dev_build)
        return r_install_kind::dev_build;
    // A service is never replaced from inside, however it was installed.
    if(f.system_service)
        return r_install_kind::service;
    if(!f.appimage.empty() && f.platform == "linux")
        return r_install_kind::appimage;
    if(f.dpkg_owns_exe)
        return r_install_kind::deb;
    if(f.windows_installed && f.platform == "windows")
        return r_install_kind::windows_installer;
    if(f.platform == "macos" && f.exe_path.find(".app/Contents/MacOS/") != string::npos &&
       (f.exe_path.rfind("/Applications/", 0) == 0 || f.exe_path.find("/Applications/") != string::npos))
        return r_install_kind::macos_app;
    return r_install_kind::unknown;
}

bool r_vss::checks_for_updates(r_install_kind kind)
{
    return kind != r_install_kind::snap && kind != r_install_kind::appliance && kind != r_install_kind::dev_build;
}

bool r_vss::installs_itself(r_install_kind kind)
{
    return kind == r_install_kind::appimage;
}

string r_vss::update_manifest_name(const string& version, const string& platform, const string& arch)
{
    return "revere-v" + version + "-" + platform + "-" + arch + "-update.json";
}

static bool _hex64(const string& s)
{
    if(s.size() != 64)
        return false;
    for(char c : s)
        if(!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    return true;
}

// A file name with no path in it: the asset's URL and the local file are built from it.
static bool _plain_file_name(const string& s)
{
    return !s.empty() && s.size() < 256 && s.find_first_of("/\\") == string::npos && s != "." && s != ".." &&
           s.find('\0') == string::npos;
}

string r_vss::parse_update_manifest(const string& text, const string& version, const string& platform, const string& arch, r_update_manifest& out)
{
    nlohmann::json j;
    try
    {
        j = nlohmann::json::parse(text);
    }
    catch(const exception&)
    {
        return "not JSON";
    }
    if(!j.is_object() || !j.contains("format") || !j["format"].is_number_integer() || j["format"].get<int>() != 1)
        return "not format 1";
    auto str = [&](const char* k) { return j.contains(k) && j[k].is_string() ? j[k].get<string>() : string(); };
    r_update_manifest m;
    m.version = str("version");
    m.platform = str("platform");
    m.arch = str("arch");
    m.min_from_version = str("min_from_version");
    m.notes_url = str("notes_url");
    if(j.contains("held"))
    {
        if(!j["held"].is_boolean())
            return "held is not true or false";
        m.held = j["held"].get<bool>();
    }
    // The signed manifest must be this release's, for this machine: an older signed one can't be offered as new.
    if(m.version != version)
        return "for version " + m.version + ", not " + version;
    if(m.platform != platform || m.arch != arch)
        return "for " + m.platform + "/" + m.arch + ", not " + platform + "/" + arch;
    if(!m.notes_url.empty() && m.notes_url.rfind("https://", 0) != 0)
        return "notes_url is not https";
    if(!j.contains("assets") || !j["assets"].is_array())
        return "no assets";
    for(auto& a : j["assets"])
    {
        if(!a.is_object() || !a.contains("kind") || !a["kind"].is_string() || !a.contains("file") || !a["file"].is_string() ||
           !a.contains("size") || !a["size"].is_number_unsigned() || !a.contains("sha256") || !a["sha256"].is_string())
            return "an asset is missing kind, file, size or sha256";
        r_update_asset x;
        x.kind = a["kind"].get<string>();
        x.file = a["file"].get<string>();
        x.size = a["size"].get<uint64_t>();
        x.sha256 = a["sha256"].get<string>();
        if(!_plain_file_name(x.file))
            return "an asset's file name has a path in it";
        if(x.size == 0)
            return "an asset of 0 bytes";
        if(!_hex64(x.sha256))
            return "an asset's sha256 is not 64 lowercase hex digits";
        m.assets.push_back(x);
    }
    out = m;
    return string();
}

const r_update_asset* r_vss::update_asset_for(const r_update_manifest& m, r_install_kind kind, bool cloud)
{
    string want;
    switch(kind)
    {
    case r_install_kind::appimage: want = "appimage"; break;
    case r_install_kind::windows_installer: want = cloud ? "windows-cloud-setup" : "windows-app-setup"; break;
    case r_install_kind::macos_app: want = "dmg"; break;
    case r_install_kind::deb: want = "deb"; break;
    default: return nullptr;
    }
    for(auto& a : m.assets)
        if(a.kind == want)
            return &a;
    return nullptr;
}

string r_vss::newest_release_after(const vector<r_published_release>& releases, const string& running)
{
    auto base = release_base_version(running);
    string best;
    for(auto& r : releases)
    {
        if(r.version.empty() || release_base_version(r.version) != r.version)
            continue;   // a prerelease or an odd tag: not offered
        if(compare_release_versions(r.version, base) <= 0)
            continue;
        if(best.empty() || compare_release_versions(r.version, best) > 0)
            best = r.version;
    }
    return best;
}

const char* r_vss::update_state_name(r_update_state s)
{
    switch(s)
    {
    case r_update_state::up_to_date: return "up_to_date";
    case r_update_state::available: return "available";
    case r_update_state::failed: return "failed";
    default: return "off";
    }
}

static string _manual_for(r_install_kind kind, const string& version)
{
    switch(kind)
    {
    case r_install_kind::service:
        return "Revere runs as a system service, so it doesn't replace itself. To update it, run: "
               "sudo apt install --only-upgrade revere (if it came from apt), or install " + version +
               " from the release page and run --install-service again.";
    case r_install_kind::deb:
        return "Update it with your software updater, or: sudo apt install --only-upgrade revere";
    default:
        return "Download " + version + " from the release page and install it.";
    }
}

r_update_check r_vss::check_for_update(const r_release_fetch& fetch,
                                       const r_release_feed& feed,
                                       const vector<string>& keys,
                                       const string& running,
                                       r_install_kind kind,
                                       const string& platform,
                                       const string& arch,
                                       const string& skipped)
{
    r_update_check c;
    if(!checks_for_updates(kind))
    {
        c.state = r_update_state::off;
        c.detail = string("this install (") + install_kind_name(kind) + ") is updated another way";
        return c;
    }

    vector<r_published_release> releases;
    try
    {
        auto body = fetch(feed.releases, MAX_RELEASES_BYTES);
        releases = parse_published_releases(string(body.begin(), body.end()));
    }
    catch(const exception& e)
    {
        c.state = r_update_state::failed;
        c.detail = string("couldn't read the releases: ") + e.what();
        return c;
    }

    auto newest = newest_release_after(releases, running);
    if(newest.empty() || newest == skipped)
    {
        c.state = r_update_state::up_to_date;
        if(!newest.empty())
            c.detail = newest + " was skipped";
        return c;
    }

    auto signed_manifest = fetch_signed_asset(fetch, release_asset_url(feed, newest, update_manifest_name(newest, platform, arch)), MAX_MANIFEST_BYTES, keys);
    c.version = newest;
    if(signed_manifest.status == r_plugin_install::not_available)
    {
        // A release from before update manifests, or one with none for this platform: point at the release page.
        c.state = r_update_state::available;
        c.manual = _manual_for(r_install_kind::unknown, newest);
        c.detail = "the release has no update manifest for " + platform;
        return c;
    }
    if(!signed_manifest.ok())
    {
        c.state = r_update_state::failed;
        c.detail = signed_manifest.detail;
        return c;
    }

    r_update_manifest m;
    auto why = parse_update_manifest(signed_manifest.text, newest, platform, arch, m);
    if(!why.empty())
    {
        c.state = r_update_state::failed;
        c.detail = "the update manifest " + why;
        return c;
    }
    if(m.held)
    {
        c.state = r_update_state::up_to_date;
        c.version.clear();
        c.detail = newest + " is held back from updates";
        return c;
    }

    c.state = r_update_state::available;
    c.notes_url = m.notes_url;
    if(!m.min_from_version.empty() && compare_release_versions(release_base_version(running), m.min_from_version) < 0)
    {
        c.manual = _manual_for(r_install_kind::unknown, newest);
        c.detail = "updating in place needs " + m.min_from_version + " or later";
        return c;
    }
    auto asset = update_asset_for(m, kind);
    if(installs_itself(kind) && asset)
    {
        c.can_install = true;
        c.asset = *asset;
        return c;
    }
    c.manual = _manual_for(kind, newest);
    return c;
}

string r_vss::download_update_asset(const r_release_fetch& fetch, const r_release_feed& feed, const string& version, const r_update_asset& asset, const string& dest)
{
    vector<uint8_t> body;
    try
    {
        body = fetch(release_asset_url(feed, version, asset.file), (size_t)asset.size);
    }
    catch(const exception& e)
    {
        return string("download failed: ") + e.what();
    }
    if(body.size() != asset.size)
        return "the download is " + to_string(body.size()) + " bytes, not " + to_string(asset.size);
    r_sha256 h;
    h.update(body.data(), body.size());
    h.finalize();
    if(h.get_as_string() != asset.sha256)
        return "the download's sha256 doesn't match the signed manifest";
    try
    {
        r_fs::atomic_write_file(body.data(), body.size(), dest);
#ifndef IS_WINDOWS
        chmod(dest.c_str(), 0700);
#endif
    }
    catch(const exception& e)
    {
        return string("couldn't write it: ") + e.what();
    }
    return string();
}

string r_vss::swap_appimage(const string& appimage, const string& fresh)
{
#ifdef IS_WINDOWS
    return "not on Windows";
#else
    auto previous = appimage + ".previous";
    if(chmod(fresh.c_str(), 0755) != 0)
        return "couldn't make the new AppImage runnable";
    // The current file is kept as .previous by a second link to it, and the new one renamed over it: the path always
    // names one or the other, never nothing.
    unlink(previous.c_str());
    if(link(appimage.c_str(), previous.c_str()) == 0)
    {
        if(rename(fresh.c_str(), appimage.c_str()) != 0)
        {
            unlink(previous.c_str());   // the current file is still in place: nothing half done
            return "couldn't move the new AppImage into place";
        }
        return string();
    }
    // A filesystem without hard links (FAT, exFAT): two renames, with a moment between them when the path is empty.
    if(rename(appimage.c_str(), previous.c_str()) != 0)
        return "couldn't move the current AppImage aside";
    if(rename(fresh.c_str(), appimage.c_str()) != 0)
    {
        rename(previous.c_str(), appimage.c_str());   // put it back: nothing half done
        return "couldn't move the new AppImage into place";
    }
    return string();
#endif
}

string r_vss::restore_appimage(const string& appimage)
{
#ifdef IS_WINDOWS
    return "not on Windows";
#else
    auto previous = appimage + ".previous";
    if(!r_fs::file_exists(previous))
        return "there is no previous AppImage";
    if(rename(previous.c_str(), appimage.c_str()) != 0)
        return "couldn't put the previous AppImage back";
    return string();
#endif
}
