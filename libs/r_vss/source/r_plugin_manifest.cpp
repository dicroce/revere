
#include "r_vss/r_plugin_manifest.h"
#include "r_vss/r_release_feed.h"
#include "r_utils/r_platform.h"
#include "r_vss/r_build_info.h"
#include "r_vss/r_system_plugin.h"
#include "r_utils/r_ecdsa.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_sha256.h"
#include "r_utils/3rdparty/json/json.h"
#include <cstdint>
#include <filesystem>
#include <fstream>

using namespace r_vss;
using namespace r_utils;
using namespace std;
namespace fs = std::filesystem;

namespace
{

// Far more than a manifest or a DER P-256 signature (at most 72 bytes) needs:
// anything bigger isn't one, and isn't read.
constexpr uintmax_t MAX_MANIFEST_BYTES = 64 * 1024;
constexpr uintmax_t MAX_SIGNATURE_BYTES = 1024;

r_plugin_check_result _result(r_plugin_check status, const string& detail = string())
{
    r_plugin_check_result r;
    r.status = status;
    r.detail = detail;
    return r;
}

// The whole file, if it's no bigger than max_bytes.
bool _read_small(const string& path, uintmax_t max_bytes, string& out, string& why)
{
    error_code ec;
    auto size = fs::file_size(fs::u8path(path), ec);
    if(ec)
    {
        why = path + ": " + ec.message();
        return false;
    }
    if(size > max_bytes)
    {
        why = path + " is " + to_string(size) + " bytes, more than " + to_string(max_bytes);
        return false;
    }
    ifstream f(fs::u8path(path), ios::binary);
    if(!f)
    {
        why = path + ": can't open it";
        return false;
    }
    out.assign(istreambuf_iterator<char>(f), istreambuf_iterator<char>());
    if(f.bad())
    {
        why = path + ": read failed";
        return false;
    }
    return true;
}

bool _is_lower_hex_sha256(const string& s)
{
    if(s.size() != 64)
        return false;
    for(char c : s)
    {
        if(!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    return true;
}

}

r_plugin_manifest r_vss::parse_plugin_manifest(const string& json)
{
    nlohmann::json j;
    try
    {
        j = nlohmann::json::parse(json);
    }
    catch(const exception& e)
    {
        R_STHROW(r_invalid_argument_exception, ("Plugin manifest isn't json: %s", e.what()));
    }
    if(!j.is_object())
        R_STHROW(r_invalid_argument_exception, ("Plugin manifest isn't a json object."));

    auto str = [&](const char* key) {
        auto it = j.find(key);
        if(it == j.end() || !it->is_string())
            R_STHROW(r_invalid_argument_exception, ("Plugin manifest has no string \"%s\".", key));
        return it->get<string>();
    };
    auto unsigned_number = [&](const char* key) {
        auto it = j.find(key);
        if(it == j.end() || !it->is_number_unsigned())
            R_STHROW(r_invalid_argument_exception, ("Plugin manifest has no whole number \"%s\".", key));
        return it->get<uint64_t>();
    };

    r_plugin_manifest m;
    auto format = unsigned_number("format");
    if(format != 1)
        R_STHROW(r_invalid_argument_exception, ("Plugin manifest format %llu isn't one this revere reads (1).", (unsigned long long)format));
    m.format = 1;
    m.platform = str("platform");
    m.arch = str("arch");
    m.revere_version = str("revere_version");
    m.file = str("file");
    m.size = unsigned_number("size");
    m.sha256 = str("sha256");
    auto api = j.find("plugin_api");
    if(api != j.end() && (!api->is_string() || !parse_plugin_api(api->get<string>(), m.plugin_api)))
        R_STHROW(r_invalid_argument_exception, ("Plugin manifest's plugin_api isn't a plugin interface version, \"<major>.<minor>\"."));

    auto setup_api = j.find("setup_api");
    auto setup = j.find("setup");
    if(setup_api != j.end() || setup != j.end())
    {
        if(setup_api == j.end() || !setup_api->is_string() || setup == j.end())
            R_STHROW(r_invalid_argument_exception, ("Plugin manifest has a setup without a setup_api string, or the other way round."));
        m.setup = parse_plugin_setup(setup_api->get<string>(), setup->dump());
        m.has_setup = true;
    }

    if(m.file.empty() || m.file.find_first_of("/\\:") != string::npos || m.file == "." || m.file == "..")
        R_STHROW(r_invalid_argument_exception, ("Plugin manifest's file \"%s\" isn't a plain file name.", m.file.c_str()));
    if(!_is_lower_hex_sha256(m.sha256))
        R_STHROW(r_invalid_argument_exception, ("Plugin manifest's sha256 isn't 64 lowercase hex digits."));
    return m;
}

const char* r_vss::plugin_check_name(r_plugin_check status)
{
    switch(status)
    {
        case r_plugin_check::ok: return "ok";
        case r_plugin_check::no_manifest: return "no_manifest";
        case r_plugin_check::bad_signature: return "bad_signature";
        case r_plugin_check::malformed: return "malformed";
        case r_plugin_check::wrong_file: return "wrong_file";
        case r_plugin_check::wrong_platform: return "wrong_platform";
        case r_plugin_check::wrong_version: return "wrong_version";
        case r_plugin_check::size_mismatch: return "size_mismatch";
        case r_plugin_check::hash_mismatch: return "hash_mismatch";
        case r_plugin_check::unreadable: return "unreadable";
        case r_plugin_check::wrong_plugin_api: return "wrong_plugin_api";
        case r_plugin_check::wont_load: return "wont_load";
    }
    return "unknown";
}

string r_vss::plugin_manifest_path(const string& plugin_path)
{
    return plugin_path + ".json";
}

string r_vss::plugin_signature_path(const string& plugin_path)
{
    return plugin_path + ".json.sig";
}

string r_vss::plugin_uninstall_marker_path(const string& plugin_path)
{
    return plugin_path + ".uninstall";
}

string r_vss::plugin_platform()
{
    return r_utils::r_platform::os_id();
}

string r_vss::plugin_arch()
{
    return r_utils::r_platform::arch_name();
}

const vector<string>& r_vss::trusted_plugin_keys()
{
    // The release signing key's public half (P-256). Its private half is the
    // REVERE_PLUGIN_SIGNING_KEY secret in dicroce/revere's release environment, and
    // an encrypted offline copy. Generated 2026-11-12.
    static const vector<string> keys = {
        "-----BEGIN PUBLIC KEY-----\n"
        "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAEyoJaveiI9dV8iMd1BCuTJ5waLQlE\n"
        "Lb/o4EjKncI5WScnbgqhP/t4XoNJxwdCaXcnMAEmMUy733L4laq3PEZGhg==\n"
        "-----END PUBLIC KEY-----\n"
    };
    return keys;
}

r_plugin_check_result r_vss::check_plugin_manifest(const string& manifest_json,
                                                   const string& signature,
                                                   const string& file_name,
                                                   const string& revere_version,
                                                   const vector<string>& trusted_keys,
                                                   const string& platform,
                                                   const string& arch,
                                                   r_plugin_manifest& manifest)
{
    if(manifest_json.size() > MAX_MANIFEST_BYTES)
        return _result(r_plugin_check::malformed, "the manifest is " + to_string(manifest_json.size()) + " bytes");
    if(signature.size() > MAX_SIGNATURE_BYTES)
        return _result(r_plugin_check::bad_signature, "the signature is " + to_string(signature.size()) + " bytes");

    // The signature first: nothing in an unsigned manifest is believed, or even parsed.
    bool signed_by_trusted = false;
    for(const auto& key : trusted_keys)
    {
        if(ecdsa_p256_sha256_verify(key,
                                    reinterpret_cast<const uint8_t*>(manifest_json.data()), manifest_json.size(),
                                    reinterpret_cast<const uint8_t*>(signature.data()), signature.size()))
        {
            signed_by_trusted = true;
            break;
        }
    }
    if(!signed_by_trusted)
        return _result(r_plugin_check::bad_signature,
                       trusted_keys.empty() ? string("no trusted keys") : string("no trusted key signed the manifest"));

    r_plugin_manifest m;
    try
    {
        m = parse_plugin_manifest(manifest_json);
    }
    catch(const exception& e)
    {
        return _result(r_plugin_check::malformed, e.what());
    }

    if(m.file != file_name)
        return _result(r_plugin_check::wrong_file, "the manifest is for " + m.file);
    if(m.platform != platform || m.arch != arch)
        return _result(r_plugin_check::wrong_platform, "built for " + m.platform + " " + m.arch + ", this is " + platform + " " + arch);
    if(m.revere_version != revere_version)
        return _result(r_plugin_check::wrong_version, "built for revere " + m.revere_version + ", this is " + revere_version);
    if(m.plugin_api != 0)
    {
        auto api = check_plugin_api_version(m.plugin_api, R_SYSTEM_PLUGIN_API_VERSION);
        if(!api.ok())
            return api;
    }

    manifest = m;
    return _result(r_plugin_check::ok);
}

r_plugin_check_result r_vss::check_system_plugin(const string& plugin_path,
                                                 const string& revere_version,
                                                 const vector<string>& trusted_keys,
                                                 const string& platform,
                                                 const string& arch)
{
    auto manifest_path = plugin_manifest_path(plugin_path);
    auto signature_path = plugin_signature_path(plugin_path);

    error_code ec;
    if(!fs::exists(fs::u8path(manifest_path), ec))
        return _result(r_plugin_check::no_manifest, "no " + manifest_path);
    if(!fs::exists(fs::u8path(signature_path), ec))
        return _result(r_plugin_check::bad_signature, "no " + signature_path);

    string manifest_json, signature, why;
    if(!_read_small(manifest_path, MAX_MANIFEST_BYTES, manifest_json, why))
        return _result(r_plugin_check::unreadable, why);
    if(!_read_small(signature_path, MAX_SIGNATURE_BYTES, signature, why))
        return _result(r_plugin_check::bad_signature, why);

    auto file_name = fs::u8path(plugin_path).filename().u8string();
    r_plugin_manifest m;
    auto r = check_plugin_manifest(manifest_json, signature, string(file_name.begin(), file_name.end()),
                                   revere_version, trusted_keys, platform, arch, m);
    if(!r.ok())
        return r;

    auto size = fs::file_size(fs::u8path(plugin_path), ec);
    if(ec)
        return _result(r_plugin_check::unreadable, plugin_path + ": " + ec.message());
    if(size != m.size)
        return _result(r_plugin_check::size_mismatch, "it's " + to_string(size) + " bytes, the manifest says " + to_string(m.size));

    ifstream f(fs::u8path(plugin_path), ios::binary);
    if(!f)
        return _result(r_plugin_check::unreadable, plugin_path + ": can't open it");
    r_sha256 hash;
    vector<char> buffer(64 * 1024);
    while(f)
    {
        f.read(buffer.data(), (streamsize)buffer.size());
        auto got = f.gcount();
        if(got > 0)
            hash.update(reinterpret_cast<const uint8_t*>(buffer.data()), (size_t)got);
    }
    if(f.bad())
        return _result(r_plugin_check::unreadable, plugin_path + ": read failed");
    hash.finalize();
    if(hash.get_as_string() != m.sha256)
        return _result(r_plugin_check::hash_mismatch, "its sha256 isn't the manifest's");

    return _result(r_plugin_check::ok);
}

r_plugin_check_result r_vss::check_system_plugin(const string& plugin_path)
{
    // The release keys, and a dev build's test key if it has one (release_feed_keys()): what was installed from a feed
    // checks out against the keys it was installed with.
    return check_system_plugin(plugin_path, revere_version(), release_feed_keys(), plugin_platform(), plugin_arch());
}

string r_vss::plugin_api_name(uint32_t api_version)
{
    return to_string(api_version >> 16) + "." + to_string(api_version & 0xffff);
}

bool r_vss::parse_plugin_api(const string& name, uint32_t& api_version)
{
    auto dot = name.find('.');
    if(dot == string::npos)
        return false;
    auto number = [](const string& digits, uint32_t& out) {
        if(digits.empty() || digits.size() > 5)
            return false;
        uint32_t v = 0;
        for(char c : digits)
        {
            if(c < '0' || c > '9')
                return false;
            v = v * 10 + (uint32_t)(c - '0');
        }
        out = v;
        return v <= 0xffff;
    };
    uint32_t major = 0, minor = 0;
    if(!number(name.substr(0, dot), major) || !number(name.substr(dot + 1), minor) || major == 0)
        return false;
    api_version = major << 16 | minor;
    return true;
}

r_plugin_check_result r_vss::check_plugin_api_version(uint32_t plugin_api, uint32_t host_api)
{
    auto major = [](uint32_t v) { return v >> 16; };
    auto minor = [](uint32_t v) { return v & 0xffff; };
    if(major(plugin_api) != major(host_api))
        return _result(r_plugin_check::wrong_plugin_api, "it needs plugin interface v" + to_string(major(plugin_api)) +
                                                         ", this revere has v" + to_string(major(host_api)));
    if(minor(plugin_api) > minor(host_api))
        return _result(r_plugin_check::wrong_plugin_api, "it needs plugin interface v" + plugin_api_name(plugin_api) +
                                                         ", this revere has v" + plugin_api_name(host_api));
    return _result(r_plugin_check::ok);
}

r_plugin_check_result r_vss::check_plugin_api(const string& plugin_path, uint32_t host_api)
{
    auto manifest_path = plugin_manifest_path(plugin_path);
    error_code ec;
    if(!fs::exists(fs::u8path(manifest_path), ec))
        return _result(r_plugin_check::ok);
    string json, why;
    if(!_read_small(manifest_path, MAX_MANIFEST_BYTES, json, why))
        return _result(r_plugin_check::ok);
    // Only "plugin_api": a manifest that's otherwise malformed is check_system_plugin()'s to report.
    nlohmann::json j = nlohmann::json::parse(json, nullptr, false);
    if(!j.is_object())
        return _result(r_plugin_check::ok);
    auto api = j.find("plugin_api");
    uint32_t plugin_api = 0;
    if(api == j.end() || !api->is_string() || !parse_plugin_api(api->get<string>(), plugin_api))
        return _result(r_plugin_check::ok);
    return check_plugin_api_version(plugin_api, host_api);
}

bool r_vss::read_plugin_setup(const string& plugin_path, shared_ptr<const r_plugin_setup>& setup, string& why)
{
    setup.reset();
    auto manifest_path = plugin_manifest_path(plugin_path);
    error_code ec;
    if(!fs::exists(fs::u8path(manifest_path), ec))
        return true;
    string json, read_why;
    if(!_read_small(manifest_path, MAX_MANIFEST_BYTES, json, read_why))
        return true;
    nlohmann::json j = nlohmann::json::parse(json, nullptr, false);
    if(!j.is_object())
        return true;
    auto setup_api = j.find("setup_api");
    auto setup_json = j.find("setup");
    if(setup_api == j.end() && setup_json == j.end())
        return true;
    if(setup_api == j.end() || !setup_api->is_string() || setup_json == j.end())
    {
        why = "its manifest has a setup without a setup_api string, or the other way round";
        return false;
    }
    try
    {
        setup = make_shared<const r_plugin_setup>(parse_plugin_setup(setup_api->get<string>(), setup_json->dump()));
    }
    catch(const exception& e)
    {
        why = string("its setup is malformed: ") + e.what();
        return false;
    }
    return true;
}

string r_vss::plugin_load_error_text(const string& error)
{
    auto fits = [](const string& name) { return !name.empty() && name.size() <= 255 && name.find_first_of("\r\n") == string::npos; };

    // macOS: "dlopen(<plugin>, 0x0002): Library not loaded: @executable_path/../libs/libavcodec.62.28.103.dylib\n  Referenced from: ..."
    const string mac = "Library not loaded: ";
    auto at = error.find(mac);
    if(at != string::npos)
    {
        auto start = at + mac.size();
        auto end = error.find_first_of("\r\n", start);
        auto path = error.substr(start, end == string::npos ? string::npos : end - start);
        while(!path.empty() && path.back() == ' ')
            path.pop_back();
        auto slash = path.find_last_of('/');
        auto name = slash == string::npos ? path : path.substr(slash + 1);
        if(fits(name))
            return "it needs " + name + ", which this revere doesn't have";
    }

    // Linux: "<needed>: cannot open shared object file: No such file or directory"
    const string linux_tail = ": cannot open shared object file";
    at = error.find(linux_tail);
    if(at != string::npos)
    {
        auto start = error.rfind(": ", at == 0 ? 0 : at - 1);
        start = start == string::npos ? 0 : start + 2;
        auto name = error.substr(start, at - start);
        auto slash = name.find_last_of('/');
        if(slash != string::npos)
            name = name.substr(slash + 1);
        if(fits(name))
            return "it needs " + name + ", which this revere doesn't have";
    }

    // Windows: LoadLibrary's ERROR_MOD_NOT_FOUND (126), or ERROR_PROC_NOT_FOUND (127) for a
    // library there that lacks a function the plugin needs.
    if(error.find("Windows error code: 126") != string::npos)
        return "it needs a library this revere doesn't have";
    if(error.find("Windows error code: 127") != string::npos)
        return "it needs a function this revere's libraries don't have";

    return error;
}
