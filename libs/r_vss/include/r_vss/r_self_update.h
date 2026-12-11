#ifndef _r_vss_r_self_update_h
#define _r_vss_r_self_update_h

// Exploratory: Revere telling the person a new version is out, and installing it on their OK. Off unless
// REVERE_SELF_UPDATE=1. Built on r_release_feed.h: the same feed, keys and fetch as the plugin store.
//
// Each release publishes revere-v<ver>-<platform>-<arch>-update.json and its .sig beside its installers
// (scripts/release/write_update_manifest.py):
//   {"format":1,"version":"0.0.60","platform":"linux","arch":"x86_64","min_from_version":"0.0.50",
//    "notes_url":"https://...","held":false,
//    "assets":[{"kind":"appimage","file":"revere-v0.0.60-linux-x86_64.AppImage","size":123,"sha256":"<hex>"}]}

#include "r_utils/r_macro.h"
#include "r_vss/r_release_feed.h"
#include <cstdint>
#include <string>
#include <vector>

namespace r_vss
{

// How this copy of Revere was installed: whether it looks for updates, and whether it can install one itself.
enum class r_install_kind
{
    unknown,             // not a kind it knows how to replace: it tells, and links the release page
    appimage,            // a Linux AppImage ($APPIMAGE): swapped in place, then started on trial
    windows_installer,   // installed by the Windows installer: its setup is run (not in the prototype)
    macos_app,           // a .app in /Applications or ~/Applications: swapped in place (not in the prototype)
    deb,                 // the .deb, run from a desktop: apt asks for the password (not in the prototype)
    service,             // a system service: never replaced from inside; the command to run is shown
    snap,                // snapd updates it: no check
    appliance,           // the appliance agent updates it: no check
    dev_build            // not a release build: no check
};
R_API const char* install_kind_name(r_install_kind kind);

// What the choice of kind looks at. install_facts() gathers them; detect_install_kind() is the choice, so it can be
// tested without the environment.
struct r_install_facts
{
    bool dev_build {false};          // revere_version() isn't exactly the release version (no tag, or -dirty)
    bool appliance {false};
    std::string snap;                // $SNAP
    std::string appimage;            // $APPIMAGE
    bool system_service {false};     // run by systemd as a system service
    std::string exe_path;
    bool dpkg_owns_exe {false};
    bool windows_installed {false};  // the Windows installer's uninstall entry is for this exe's folder
    std::string platform;            // plugin_platform()
};
R_API r_install_facts install_facts();
R_API r_install_kind detect_install_kind(const r_install_facts& facts);
R_API bool checks_for_updates(r_install_kind kind);
R_API bool installs_itself(r_install_kind kind);   // in the prototype: the AppImage only

struct r_update_asset
{
    std::string kind;     // "appimage", "windows-app-setup", "windows-cloud-setup", "dmg", "deb"
    std::string file;
    uint64_t size {0};
    std::string sha256;   // lowercase hex
};

struct r_update_manifest
{
    std::string version;
    std::string platform;
    std::string arch;
    std::string min_from_version;   // empty: any version may update to it
    std::string notes_url;
    bool held {false};              // pulled from updates without being unpublished
    std::vector<r_update_asset> assets;
};

// revere-v<version>-<platform>-<arch>-update.json: one per build a release ships (linux x86_64 and arm64 are two).
R_API std::string update_manifest_name(const std::string& version, const std::string& platform, const std::string& arch);

// Parses an update manifest and checks it is for this release, platform and arch. Returns "" when it's good, or why
// it isn't. Only ever called on text whose signature has been checked.
R_API std::string parse_update_manifest(const std::string& text,
                                        const std::string& version,
                                        const std::string& platform,
                                        const std::string& arch,
                                        r_update_manifest& out);

// The asset an install kind uses, or nullptr. `cloud`: the Windows installer with Revere Cloud.
R_API const r_update_asset* update_asset_for(const r_update_manifest& m, r_install_kind kind, bool cloud = false);

// The newest published release newer than `running` (compared without -dirty or a commit suffix), or "".
R_API std::string newest_release_after(const std::vector<r_published_release>& releases, const std::string& running);

enum class r_update_state
{
    off,          // this kind doesn't check, or the switch is off
    up_to_date,
    available,    // offer: install (installs_itself) or manual (the release page, or a command)
    failed        // couldn't tell: the feed down, or a manifest that failed its checks
};
R_API const char* update_state_name(r_update_state s);

struct r_update_check
{
    r_update_state state {r_update_state::off};
    std::string version;        // when available
    std::string notes_url;
    bool can_install {false};   // Revere installs it itself, on the person's OK
    std::string manual;         // otherwise, what the person does instead
    r_update_asset asset;       // when can_install
    std::string detail;         // why failed, or why manual
};

// One check: the releases list, the newest release's signed update manifest, and what to offer. Never downloads an
// installer. `skipped`: a version the person chose to skip, which is then not offered.
R_API r_update_check check_for_update(const r_release_fetch& fetch,
                                      const r_release_feed& feed,
                                      const std::vector<std::string>& keys,
                                      const std::string& running,
                                      r_install_kind kind,
                                      const std::string& platform,
                                      const std::string& arch,
                                      const std::string& skipped = std::string());

// Downloads an asset and writes it to `dest` (owner-only), only if its size and sha256 match the signed manifest.
// Returns "" or why not. Prototype: the body is held in memory (capped at the signed size), not streamed.
R_API std::string download_update_asset(const r_release_fetch& fetch,
                                        const r_release_feed& feed,
                                        const std::string& version,
                                        const r_update_asset& asset,
                                        const std::string& dest);

// The AppImage swap. `fresh` is the verified new AppImage, in the same folder as `appimage`. The current file
// becomes `appimage`.previous, then `fresh` becomes `appimage` (0755). Returns "" or why not; on failure nothing is
// left half done.
R_API std::string swap_appimage(const std::string& appimage, const std::string& fresh);
// Puts `appimage`.previous back, after a trial that didn't come up.
R_API std::string restore_appimage(const std::string& appimage);

}

#endif
