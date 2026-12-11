#ifndef _r_vss_r_release_feed_h
#define _r_vss_r_release_feed_h

#include "r_utils/r_macro.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace r_vss
{

// What revere downloads from its releases, and from where: the plugin store's catalog and plugins
// (r_plugin_catalog.h, r_plugin_installer.h), and anything else a release publishes for revere to fetch. A release's
// files are its assets, at
//   <the feed's downloads>v<version>/<asset>
// which is GitHub's release download layout (https://github.com/dicroce/revere/releases/download/v0.0.41/...), and the
// releases published are listed as GitHub's releases JSON lists them. Integrity rests on the signatures checked on
// what is fetched, never on where it came from or on TLS: r_ssl_socket falls back to no certificate check when it
// finds no CA bundle.

// An http(s) URL split for a request: target is the path and query, exactly as given.
struct r_http_url
{
    std::string scheme;   // "https" or "http"
    std::string host;
    int port {0};         // 443 or 80 unless the URL names one
    std::string target;   // "/a/b?c=d", "/" if the URL has none
};

// Throws r_invalid_argument_exception if url isn't an absolute http or https URL.
R_API r_http_url parse_http_url(const std::string& url);

// The URL a redirect's Location header points to, from the URL that answered:
// absolute, scheme-relative ("//host/x") or path-absolute ("/x"). Throws
// r_invalid_argument_exception for anything else.
R_API std::string resolve_redirect(const std::string& from_url, const std::string& location);

// GETs url's body, following up to 5 redirects (GitHub's release downloads redirect
// once, to a signed CDN URL). Never from https to http. Throws r_not_found_exception
// on a 404, and r_exception on any other failure, or a body bigger than max_bytes.
R_API std::vector<uint8_t> http_get(const std::string& url, size_t max_bytes, uint64_t timeout_ms = 60000);

// Fetches a URL's body, like http_get; tests give a fake one.
typedef std::function<std::vector<uint8_t>(const std::string& url, size_t max_bytes)> r_release_fetch;

// Where releases come from.
struct r_release_feed
{
    std::string downloads;   // a release's assets are at downloads + "v<version>/<asset>"; ends in '/'
    std::string releases;    // the releases published, as GitHub's releases JSON
    bool github {true};      // false: another feed, chosen by REVERE_RELEASE_FEED_URL
};

// dicroce/revere's newest releases on GitHub, for a dev build to choose from (github_release_feed().releases).
constexpr const char* REVERE_RELEASES_API_URL = "https://api.github.com/repos/dicroce/revere/releases?per_page=30";

// dicroce/revere's releases on GitHub.
R_API r_release_feed github_release_feed();

// A feed laid out like GitHub's at base, an http or https URL: <base>/v<version>/<asset>, and the releases at
// <base>/releases. Throws r_invalid_argument_exception if base isn't an http or https URL.
R_API r_release_feed release_feed_at(const std::string& base);

// The feed feed_url names (REVERE_RELEASE_FEED_URL, null when unset): release_feed_at(feed_url) when it's an http or
// https URL; GitHub's when it's unset or empty, or isn't one (which is logged). A hidden switch, for trying a release's
// plugins (or anything else it publishes) from another feed before GitHub has them. What any feed
// gives is checked against the same keys (release_feed_keys()).
R_API r_release_feed release_feed_from(const char* feed_url);

// This process's feed: release_feed_from(REVERE_RELEASE_FEED_URL), read once.
R_API const r_release_feed& release_feed();

// The URL of version's asset in feed.
R_API std::string release_asset_url(const r_release_feed& feed, const std::string& version, const std::string& asset);

// The public keys (PEM) what a feed gives is checked with: trusted, the release keys; and, only when require_signed is
// false, the key in the file test_key_path names (null or empty: none), when it holds one. A test key, so a dev build
// can try a test feed signed with it; a build that requires signed plugins (a release build) never trusts one.
R_API std::vector<std::string> release_feed_keys(const std::vector<std::string>& trusted,
                                                 const char* test_key_path,
                                                 bool require_signed);

// This build's: trusted_plugin_keys(), REVERE_RELEASE_FEED_TEST_KEY and signed_system_plugins_required(), read once.
// What revere installs from a feed, and the plugins it loads, are checked against these.
R_API const std::vector<std::string>& release_feed_keys();

enum class r_plugin_install
{
    ok,
    not_available,     // the release has no such file for this platform (a 404): offer the download page
    download_failed,   // couldn't fetch an asset: no network, the feed down, a timeout
    check_failed,      // fetched, but the signature, version, platform, size or hash is wrong
    write_failed       // couldn't write it into the plugin folder
};

// "ok", "not_available", ... for logs and status JSON.
R_API const char* plugin_install_name(r_plugin_install status);

// One signed file of a release: its text, once one of the trusted keys was found to have signed it.
struct r_signed_asset
{
    r_plugin_install status {r_plugin_install::download_failed};   // ok, not_available, download_failed or check_failed
    std::string detail;   // what failed; empty when ok
    std::string text;     // the file, when ok
    bool ok() const { return status == r_plugin_install::ok; }
};

// Fetches url (at most max_bytes) and its signature (url + ".sig"), and checks one of trusted_keys signed it before
// anything reads it: not_available if url isn't there (a 404), download_failed if either can't be fetched,
// check_failed if no trusted key signed it. What the file says is the caller's to check.
R_API r_signed_asset fetch_signed_asset(const r_release_fetch& fetch,
                                        const std::string& url,
                                        size_t max_bytes,
                                        const std::vector<std::string>& trusted_keys);

// The x.y.z a version starts with, when it's followed by nothing or by "-":
// "0.0.42-dirty" and "0.0.42" give "0.0.42", "0.0.41-5-gabc1234" gives "0.0.41".
// Empty for anything else ("unknown", "abc1234", "0.0", "v0.0.41").
R_API std::string release_base_version(const std::string& version);

// <0, 0 or >0 as release version a (x.y.z) is older than, the same as or newer than b.
// Throws r_invalid_argument_exception if either isn't x.y.z.
R_API int compare_release_versions(const std::string& a, const std::string& b);

// A published release, from a feed's list of releases.
struct r_published_release
{
    std::string version;               // "0.0.41", from the tag "v0.0.41"
    std::vector<std::string> assets;   // its asset file names
};

// The releases in GitHub's releases JSON (GET /repos/{owner}/{repo}/releases), in its
// order. Drafts, prereleases and tags that aren't vx.y.z are left out. Throws
// r_invalid_argument_exception if it isn't a JSON array.
R_API std::vector<r_published_release> parse_published_releases(const std::string& json);

}

#endif
