
#include "r_vss/r_plugin_installer.h"
#include "r_vss/r_build_info.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_file.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_sha256.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/3rdparty/json/json.h"
#include <stdexcept>
#include <cctype>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <memory>

using namespace r_vss;
using namespace r_utils;
using namespace std;
namespace fs = std::filesystem;

namespace
{

constexpr size_t MAX_MANIFEST_BYTES = 64 * 1024;
constexpr size_t MAX_SIGNATURE_BYTES = 1024;

r_plugin_install_result _result(r_plugin_install status, const string& detail, r_plugin_check check = r_plugin_check::unreadable)
{
    r_plugin_install_result r;
    r.status = status;
    r.check = check;
    r.detail = detail;
    return r;
}

string _plugin_ext(const string& platform)
{
    if(platform == "windows")
        return ".dll";
    if(platform == "macos")
        return ".dylib";
    return ".so";
}

}

string r_vss::plugin_asset_platform(const string& platform, const string& arch)
{
    // The installers' platform names: revere-v0.0.41-linux-arm64-cloud.run,
    // revere-v0.0.41-macos-intel-cloud.command, ...
    if(platform == "linux" && arch == "arm64")
        return "linux-arm64";
    if(platform == "macos" && arch == "x86_64")
        return "macos-intel";
    return platform;
}

string r_vss::plugin_file_extension(const string& platform)
{
    return _plugin_ext(platform);
}

string r_vss::revere_cloud_plugin_file()
{
    return "revere_cloud_system_plugin" + _plugin_ext(plugin_platform());
}

r_plugin_release_assets r_vss::revere_cloud_release_assets(const string& revere_version, const string& platform, const string& arch,
                                                          const r_release_feed& feed)
{
    auto asset_platform = plugin_asset_platform(platform, arch);
    auto plugin = "revere-v" + revere_version + "-" + asset_platform + "-cloud-plugin" + _plugin_ext(platform);

    r_plugin_release_assets a;
    a.plugin_url = release_asset_url(feed, revere_version, plugin);
    a.manifest_url = release_asset_url(feed, revere_version, plugin_manifest_path(plugin));
    a.signature_url = release_asset_url(feed, revere_version, plugin_signature_path(plugin));
    return a;
}

// Step 1 of an install, and all of a check for an update: fetches a release's
// manifest and signature, and checks them. ok, with the manifest and its bytes, if
// they pass.
static r_plugin_install_result _fetch_checked_manifest(const r_plugin_release_assets& assets,
                                                       const string& file_name,
                                                       const r_plugin_fetch& fetch,
                                                       const string& revere_version,
                                                       const vector<string>& trusted_keys,
                                                       const string& platform,
                                                       const string& arch,
                                                       r_plugin_manifest& m,
                                                       vector<uint8_t>& manifest_bytes,
                                                       vector<uint8_t>& signature_bytes)
{
    try
    {
        manifest_bytes = fetch(assets.manifest_url, MAX_MANIFEST_BYTES);
    }
    catch(const r_not_found_exception&)
    {
        return _result(r_plugin_install::not_available, "this release has no plugin for " + platform + " " + arch);
    }
    catch(const exception& e)
    {
        return _result(r_plugin_install::download_failed, e.what());
    }
    try
    {
        signature_bytes = fetch(assets.signature_url, MAX_SIGNATURE_BYTES);
    }
    catch(const exception& e)
    {
        return _result(r_plugin_install::download_failed, e.what());
    }

    string manifest_json(manifest_bytes.begin(), manifest_bytes.end());
    string signature(signature_bytes.begin(), signature_bytes.end());
    auto check = check_plugin_manifest(manifest_json, signature, file_name, revere_version, trusted_keys, platform, arch, m);
    if(!check.ok())
        return _result(r_plugin_install::check_failed, string(plugin_check_name(check.status)) + ": " + check.detail, check.status);
    return _result(r_plugin_install::ok, string(), r_plugin_check::ok);
}

r_plugin_install_result r_vss::install_system_plugin(const r_plugin_release_assets& assets,
                                                     const string& dir,
                                                     const string& file_name,
                                                     const r_plugin_fetch& fetch,
                                                     const string& revere_version,
                                                     const vector<string>& trusted_keys,
                                                     const string& platform,
                                                     const string& arch)
{
    // 1. The manifest and its signature, checked before the plugin is fetched.
    r_plugin_manifest m;
    vector<uint8_t> manifest_bytes, signature_bytes;
    auto checked = _fetch_checked_manifest(assets, file_name, fetch, revere_version, trusted_keys, platform, arch,
                                           m, manifest_bytes, signature_bytes);
    if(!checked.ok())
        return checked;

    // 2. The plugin, checked against the manifest.
    vector<uint8_t> plugin;
    try
    {
        plugin = fetch(assets.plugin_url, (size_t)m.size);
    }
    catch(const exception& e)
    {
        return _result(r_plugin_install::download_failed, e.what());
    }
    if(plugin.size() != m.size)
        return _result(r_plugin_install::check_failed,
                       "size_mismatch: got " + to_string(plugin.size()) + " bytes, the manifest says " + to_string(m.size),
                       r_plugin_check::size_mismatch);
    r_sha256 hash;
    hash.update(plugin.data(), plugin.size());
    hash.finalize();
    if(hash.get_as_string() != m.sha256)
        return _result(r_plugin_install::check_failed, "hash_mismatch: its sha256 isn't the manifest's", r_plugin_check::hash_mismatch);

    // 3. Written beside any old copy: signature, manifest, then the plugin, each atomically.
    auto path = (fs::u8path(dir) / fs::u8path(file_name)).u8string();
    string plugin_path(path.begin(), path.end());
    try
    {
        r_fs::mkdir_p(dir);
        // Temporary files an interrupted install left behind.
        error_code ec;
        for(fs::directory_iterator it(fs::u8path(dir), ec), end; !ec && it != end; it.increment(ec))
        {
            auto name = it->path().filename().u8string();
            if(r_string_utils::starts_with(string(name.begin(), name.end()), file_name) &&
               string(name.begin(), name.end()).find(".tmp-") != string::npos)
            {
                error_code rec;
                fs::remove(it->path(), rec);
            }
        }
        // Installing again after choosing to uninstall: keep it.
        error_code mec;
        fs::remove(fs::u8path(plugin_uninstall_marker_path(plugin_path)), mec);
        if(mec)
            throw runtime_error("couldn't keep it from being uninstalled at the next start: " + mec.message());
        r_fs::atomic_write_file(signature_bytes.data(), signature_bytes.size(), plugin_signature_path(plugin_path));
        r_fs::atomic_write_file(manifest_bytes.data(), manifest_bytes.size(), plugin_manifest_path(plugin_path));
        r_fs::atomic_write_file(plugin.data(), plugin.size(), plugin_path);
    }
    catch(const exception& e)
    {
        return _result(r_plugin_install::write_failed, e.what());
    }

    // 4. As the loader will see it.
    auto installed = check_system_plugin(plugin_path, revere_version, trusted_keys, platform, arch);
    if(!installed.ok())
        return _result(r_plugin_install::check_failed,
                       string("after writing it, ") + plugin_check_name(installed.status) + ": " + installed.detail, installed.status);

    auto r = _result(r_plugin_install::ok, string(), r_plugin_check::ok);
    r.path = plugin_path;
    return r;
}

static string _url_file_name(const string& url)
{
    return url.substr(url.rfind('/') + 1);
}

string r_vss::choose_plugin_release(const vector<r_published_release>& releases,
                                    const string& base_version,
                                    const string& platform,
                                    const string& arch)
{
    if(release_base_version(base_version) != base_version || base_version.empty())
        return string();

    string best;
    for(const auto& r : releases)
    {
        if(compare_release_versions(r.version, base_version) > 0)
            continue;
        if(!best.empty() && compare_release_versions(r.version, best) <= 0)
            continue;
        auto a = revere_cloud_release_assets(r.version, platform, arch);
        auto has = [&](const string& url) {
            return find(r.assets.begin(), r.assets.end(), _url_file_name(url)) != r.assets.end();
        };
        if(has(a.plugin_url) && has(a.manifest_url) && has(a.signature_url))
            best = r.version;
    }
    return best;
}

static const size_t MAX_RELEASES_BYTES = 16 * 1024 * 1024;

// The release a build of revere_version installs Revere Cloud from (r_plugin_installer.h):
// ok with release_version set, or why there's none.
static r_plugin_install_result _choose_cloud_release(const string& revere_version,
                                                     const r_plugin_fetch& fetch,
                                                     const string& platform,
                                                     const string& arch,
                                                     const r_release_feed& feed)
{
    auto base = release_base_version(revere_version);
    if(base.empty())
        return _result(r_plugin_install::not_available, "this build's version (" + revere_version + ") names no release");

    string release = revere_version;   // a release build: its own
    if(base != revere_version)
    {
        // A dev build: the newest release at or below its base.
        vector<r_published_release> releases;
        try
        {
            auto body = fetch(feed.releases, MAX_RELEASES_BYTES);
            releases = parse_published_releases(string(body.begin(), body.end()));
        }
        catch(const exception& e)
        {
            return _result(r_plugin_install::download_failed, string("the list of releases: ") + e.what());
        }
        release = choose_plugin_release(releases, base, platform, arch);
        if(release.empty())
            return _result(r_plugin_install::not_available,
                           "no release at or below v" + base + " has a plugin for " + platform + " " + arch);
    }
    auto r = _result(r_plugin_install::ok, string(), r_plugin_check::ok);
    r.release_version = release;
    return r;
}

r_plugin_install_result r_vss::install_revere_cloud_plugin(const string& dir,
                                                         const string& revere_version,
                                                         const string& file_name,
                                                         const r_plugin_fetch& fetch,
                                                         const vector<string>& trusted_keys,
                                                         const string& platform,
                                                         const string& arch,
                                                         const r_release_feed& feed)
{
    auto chosen = _choose_cloud_release(revere_version, fetch, platform, arch, feed);
    if(!chosen.ok())
        return chosen;
    const auto release = chosen.release_version;
    if(release != revere_version)
        R_LOG_INFO("Dev build %s: installing Revere Cloud from release v%s, for testing", revere_version.c_str(), release.c_str());

    // The manifest must be for exactly the release it comes from.
    auto r = install_system_plugin(revere_cloud_release_assets(release, platform, arch, feed),
                                   dir, file_name, fetch, release, trusted_keys, platform, arch);
    if(r.ok())
        r.release_version = release;
    return r;
}

r_plugin_install_result r_vss::check_revere_cloud_update(const string& revere_version,
                                                       const string& file_name,
                                                       const r_plugin_fetch& fetch,
                                                       const vector<string>& trusted_keys,
                                                       const string& platform,
                                                       const string& arch,
                                                       const r_release_feed& feed)
{
    auto chosen = _choose_cloud_release(revere_version, fetch, platform, arch, feed);
    if(!chosen.ok())
        return chosen;
    const auto release = chosen.release_version;

    // The same check an install makes before it fetches the plugin.
    r_plugin_manifest m;
    vector<uint8_t> manifest_bytes, signature_bytes;
    auto r = _fetch_checked_manifest(revere_cloud_release_assets(release, platform, arch, feed), file_name, fetch, release,
                                     trusted_keys, platform, arch, m, manifest_bytes, signature_bytes);
    if(r.ok())
        r.release_version = release;
    return r;
}

// A check needn't wait as long as a download: it fetches a few small files, and
// shutdown waits for it.
static const uint64_t UPDATE_CHECK_TIMEOUT_MS = 15000;

r_plugin_install_result r_vss::check_revere_cloud_update()
{
    auto r = check_revere_cloud_update(revere_version(),
                                       revere_cloud_plugin_file(),
                                       [](const string& url, size_t max_bytes) { return http_get(url, max_bytes, UPDATE_CHECK_TIMEOUT_MS); },
                                       release_feed_keys(),
                                       plugin_platform(),
                                       plugin_arch());
    if(r.ok())
        R_LOG_INFO("A Revere Cloud update is available, from release v%s", r.release_version.c_str());
    else
        R_LOG_INFO("No Revere Cloud update found (%s): %s", plugin_install_name(r.status), r.detail.c_str());
    return r;
}

r_plugin_install_result r_vss::install_revere_cloud_plugin(const string& dir)
{
    auto r = install_revere_cloud_plugin(dir,
                                         revere_version(),
                                         revere_cloud_plugin_file(),
                                         [](const string& url, size_t max_bytes) { return http_get(url, max_bytes); },
                                         release_feed_keys(),
                                         plugin_platform(),
                                         plugin_arch());
    if(r.ok())
        R_LOG_INFO("Installed Revere Cloud plugin %s, from release v%s", r.path.c_str(), r.release_version.c_str());
    else
        R_LOG_ERROR("Revere Cloud plugin install failed (%s): %s", plugin_install_name(r.status), r.detail.c_str());
    return r;
}
