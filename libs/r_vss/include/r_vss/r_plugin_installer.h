#ifndef _r_vss_r_plugin_installer_h
#define _r_vss_r_plugin_installer_h

#include "r_vss/r_plugin_manifest.h"
#include "r_vss/r_release_feed.h"
#include "r_utils/r_macro.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace r_vss
{

// Downloading and installing a signed system plugin (project-planning
// docs/IN_APP_PLUGIN_INSTALL.md, sections 1, 2 and 4), from a release feed (r_release_feed.h).

// Fetches a URL's body (r_release_feed.h); tests give a fake one.
typedef r_release_fetch r_plugin_fetch;


// A release's Revere Cloud plugin: three assets beside its installers.
struct r_plugin_release_assets
{
    std::string plugin_url;
    std::string manifest_url;
    std::string signature_url;
};

// The platform part of a release's asset names, as the installers name it: windows,
// macos, macos-intel, linux, linux-arm64.
R_API std::string plugin_asset_platform(const std::string& platform, const std::string& arch);

// The file name extension a platform's plugins have: ".dll", ".dylib" or ".so".
R_API std::string plugin_file_extension(const std::string& platform);

// The file a Revere Cloud plugin is installed as: revere_cloud_system_plugin.dll,
// .dylib or .so. Its manifest names this file.
R_API std::string revere_cloud_plugin_file();

// Release v<revere_version>'s assets in feed for platform and arch (as
// plugin_platform() and plugin_arch() name them):
//   revere-v0.0.41-windows-cloud-plugin.dll, and .dll.json, .dll.json.sig
// The platform part is the installers': windows, macos, macos-intel, linux, linux-arm64.
R_API r_plugin_release_assets revere_cloud_release_assets(const std::string& revere_version,
                                                          const std::string& platform,
                                                          const std::string& arch,
                                                          const r_release_feed& feed = release_feed());


struct r_plugin_install_result
{
    r_plugin_install status {r_plugin_install::download_failed};
    r_plugin_check check {r_plugin_check::unreadable};   // what the check found, when check_failed
    std::string detail;   // what failed, for the log and the UI; empty when ok
    std::string path;     // the installed plugin's path, when ok
    std::string release_version;   // the release it came from ("0.0.41"), when ok
    bool ok() const { return status == r_plugin_install::ok; }
};


// Downloads a plugin into dir as file_name, with its manifest and signature beside it:
//  1. fetches the manifest and signature, and checks them (check_plugin_manifest())
//     before fetching the plugin;
//  2. fetches the plugin, and checks its size and sha256 against the manifest;
//  3. writes the signature, the manifest and then the plugin, each to a temporary
//     file that is flushed to disk and renamed over the old one;
//  4. checks the installed plugin as the loader will (check_system_plugin()).
// Nothing is written unless steps 1 and 2 pass. The plugin at dir/file_name must not
// be loaded: Windows can't replace a loaded DLL, and replacing a running library's
// file elsewhere isn't safe. The caller loads it after (r_system_plugin_host::load_and_start).
R_API r_plugin_install_result install_system_plugin(const r_plugin_release_assets& assets,
                                                    const std::string& dir,
                                                    const std::string& file_name,
                                                    const r_plugin_fetch& fetch,
                                                    const std::string& revere_version,
                                                    const std::vector<std::string>& trusted_keys,
                                                    const std::string& platform,
                                                    const std::string& arch);

// Which release a build installs Revere Cloud from.
//
// A release build ("0.0.42") installs from its own release, and the manifest must be
// for exactly that version. A dev build ("0.0.42-dirty", "0.0.41-5-gabc1234") has no
// release of its own, so for testing it installs from the newest published release
// at or below its base version (the x.y.z it starts with) that has a signed plugin
// for this platform. The manifest must then be for exactly that release. The
// signature, platform, size and hash checks are the same for both.


// The newest release at or below base_version that has this platform's Revere Cloud
// plugin, its manifest and its signature; empty if none has.
R_API std::string choose_plugin_release(const std::vector<r_published_release>& releases,
                                        const std::string& base_version,
                                        const std::string& platform,
                                        const std::string& arch);


// Installs Revere Cloud for a build of revere_version into dir as file_name, from the
// release chosen as above, from feed. A release build fetches nothing else; a dev build first
// fetches feed's list of releases. not_available if a dev build's version has no base,
// or no release has a plugin for it. On ok, release_version is the release used.
R_API r_plugin_install_result install_revere_cloud_plugin(const std::string& dir,
                                                          const std::string& revere_version,
                                                          const std::string& file_name,
                                                          const r_plugin_fetch& fetch,
                                                          const std::vector<std::string>& trusted_keys,
                                                          const std::string& platform,
                                                          const std::string& arch,
                                                          const r_release_feed& feed = release_feed());

// The same for this build: revere_version(), revere_cloud_plugin_file(),
// http_get, release_feed_keys(), plugin_platform() and plugin_arch(), from release_feed().
R_API r_plugin_install_result install_revere_cloud_plugin(const std::string& dir);

// Whether install_revere_cloud_plugin() would find a plugin, without downloading it:
// chooses the release the same way, then fetches its manifest and signature and
// checks them. ok, with release_version, if they pass; otherwise not_available,
// download_failed or check_failed, as an install would fail. Nothing is written.
R_API r_plugin_install_result check_revere_cloud_update(const std::string& revere_version,
                                                        const std::string& file_name,
                                                        const r_plugin_fetch& fetch,
                                                        const std::vector<std::string>& trusted_keys,
                                                        const std::string& platform,
                                                        const std::string& arch,
                                                        const r_release_feed& feed = release_feed());

// The same for this build, from release_feed(), with a shorter timeout than an install's.
R_API r_plugin_install_result check_revere_cloud_update();

}

#endif
