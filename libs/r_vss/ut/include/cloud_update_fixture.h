#ifndef _cloud_update_fixture_h
#define _cloud_update_fixture_h

#include <string>
#include <vector>

// Revere Cloud's manifests on both sides of an update, for test_r_plugin_store: those published with releases
// v0.0.47 and v0.0.58, and one for 0.0.59 as scripts/release/write_plugin_manifest.py writes it from the plugin's own
// setup declaration, its first. Signed with OpenSSL the way the release CI signs (see plugin_manifest_fixture.h) by
// CLOUD_KEY, a key made for these tests whose private half was thrown away.
namespace cloud_update_fixture
{

inline const std::string CLOUD_KEY =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE0GMEZZdWbFP9JE+6zBjLI7TpsMyn\n"
    "E1mXtIkaAuW+UZEdKRyQrMWDMEBVKL0/Of9i3jdAeal+JSZOeXZLAOUajg==\n"
    "-----END PUBLIC KEY-----\n";

// The plugin file the 0.0.59 manifests describe.
inline const std::string PLUGIN_BYTES = "revere cloud test plugin\n";

// Release v0.0.47's five, as they are: for plugin interface 1.1.
inline const std::vector<std::string> MANIFESTS_V47 = {
    "{\"format\":1,\"platform\":\"windows\",\"arch\":\"x86_64\",\"revere_version\":\"0.0.47\",\"file\":\"revere_cloud_system_plugin."
    "dll\",\"size\":3454976,\"sha256\":\"a86949254c2e6638aff47e226414aaae87b7dbbe08c91574be4ae55704576629\",\"plugin_api\":\""
    "1.1\"}",
    "{\"format\":1,\"platform\":\"macos\",\"arch\":\"arm64\",\"revere_version\":\"0.0.47\",\"file\":\"revere_cloud_system_plugin.dyl"
    "ib\",\"size\":4371136,\"sha256\":\"a1db883faa985f4d527afa9a7eeefbc62fe6c294133f170a912f16eb90ebfe6e\",\"plugin_api\":\"1"
    ".1\"}",
    "{\"format\":1,\"platform\":\"macos\",\"arch\":\"x86_64\",\"revere_version\":\"0.0.47\",\"file\":\"revere_cloud_system_plugin.dy"
    "lib\",\"size\":4670448,\"sha256\":\"5531f138f4184cada10de6aa7ae4c56d3d4d4c4c37a4e9bb975427c384a45f74\",\"plugin_api\":\""
    "1.1\"}",
    "{\"format\":1,\"platform\":\"linux\",\"arch\":\"x86_64\",\"revere_version\":\"0.0.47\",\"file\":\"revere_cloud_system_plugin.so"
    "\",\"size\":6672160,\"sha256\":\"182714a94ba6de282e84a777d753884d030b39bf423a0380757f01d651340c5c\",\"plugin_api\":\"1.1"
    "\"}",
    "{\"format\":1,\"platform\":\"linux\",\"arch\":\"arm64\",\"revere_version\":\"0.0.47\",\"file\":\"revere_cloud_system_plugin.so\""
    ",\"size\":6024416,\"sha256\":\"9af803eb20d9243757c63749d4019178dd5b0741833c63b4eb8bca94d7079e21\",\"plugin_api\":\"1.1\""
    "}"
};

// Release v0.0.58's five: for 1.2, as the next one is.
inline const std::vector<std::string> MANIFESTS_V58 = {
    "{\"format\":1,\"platform\":\"windows\",\"arch\":\"x86_64\",\"revere_version\":\"0.0.58\",\"file\":\"revere_cloud_system_plugin."
    "dll\",\"size\":3777536,\"sha256\":\"90820d1609115db4152a1ecb6394ed952b150fecf74e89f456ff287f67b8a58e\",\"plugin_api\":\""
    "1.2\"}",
    "{\"format\":1,\"platform\":\"macos\",\"arch\":\"arm64\",\"revere_version\":\"0.0.58\",\"file\":\"revere_cloud_system_plugin.dyl"
    "ib\",\"size\":4881168,\"sha256\":\"3623a3acada93898eebc28829ad3a1a71dead154ac37540b2f92b9cb1e242798\",\"plugin_api\":\"1"
    ".2\"}",
    "{\"format\":1,\"platform\":\"macos\",\"arch\":\"x86_64\",\"revere_version\":\"0.0.58\",\"file\":\"revere_cloud_system_plugin.dy"
    "lib\",\"size\":5214592,\"sha256\":\"10e6ff25d5323f2c50021a453e9a9621a0329df92741e4608ece378a269f3ff1\",\"plugin_api\":\""
    "1.2\"}",
    "{\"format\":1,\"platform\":\"linux\",\"arch\":\"x86_64\",\"revere_version\":\"0.0.58\",\"file\":\"revere_cloud_system_plugin.so"
    "\",\"size\":7333960,\"sha256\":\"0ad5c1f1fe54ecf4e829497e5b604743f56d33bb6cc88bdef94a0011a3da378c\",\"plugin_api\":\"1.2"
    "\"}",
    "{\"format\":1,\"platform\":\"linux\",\"arch\":\"arm64\",\"revere_version\":\"0.0.58\",\"file\":\"revere_cloud_system_plugin.so\""
    ",\"size\":6650368,\"sha256\":\"db42afa7c3923cf0afb0ee19edbee99751128dd43299bc8ac903226a5ce68559\",\"plugin_api\":\"1.2\""
    "}"
};

// The one of them for Linux on x86_64.
inline const std::string MANIFEST_V58_LINUX = MANIFESTS_V58[3];

inline const std::string MANIFEST_V59 =
    "{\"format\":1,\"platform\":\"linux\",\"arch\":\"x86_64\",\"revere_version\":\"0.0.59\",\"file\":\"revere_cloud_system_plugin.so"
    "\",\"size\":25,\"sha256\":\"22da8ab2e04414ece945a284b8a45a2deffd16a03299789d46f45a560e4520d5\",\"plugin_api\":\"1.2\",\"se"
    "tup_api\":\"1.0\",\"setup\":{\"settings\":[{\"id\":\"load_reporting\",\"scope\":\"plugin\",\"type\":\"switch\",\"name\":\"Send this "
    "computer's load to Revere Cloud\",\"remote\":false,\"help\":\"Every 5 minutes: how much CPU and memory Revere uses, "
    "and this computer's total CPU and memory use, its number of cores and its memory size. Nothing about other pro"
    "grams.\"}],\"actions\":[],\"status\":{\"rows\":false,\"summary\":false}}}";
inline const std::string MANIFEST_V59_SIG_HEX =
    "3045022100d6f9dd71afefb6ed763548a42a7a7936db51dbc0def6bed303ab23cfa8f2cc6f0220479af2e59f5e7c46726833b9a559dbfd"
    "e03e403b236e24dbd6fb9565198332e0";

// The same, but the cloud could change the setting.
inline const std::string MANIFEST_V59_REMOTE =
    "{\"format\":1,\"platform\":\"linux\",\"arch\":\"x86_64\",\"revere_version\":\"0.0.59\",\"file\":\"revere_cloud_system_plugin.so"
    "\",\"size\":25,\"sha256\":\"22da8ab2e04414ece945a284b8a45a2deffd16a03299789d46f45a560e4520d5\",\"plugin_api\":\"1.2\",\"se"
    "tup_api\":\"1.0\",\"setup\":{\"settings\":[{\"id\":\"load_reporting\",\"scope\":\"plugin\",\"type\":\"switch\",\"name\":\"Send this "
    "computer's load to Revere Cloud\",\"remote\":true,\"help\":\"Every 5 minutes: how much CPU and memory Revere uses, a"
    "nd this computer's total CPU and memory use, its number of cores and its memory size. Nothing about other prog"
    "rams.\"}],\"actions\":[],\"status\":{\"rows\":false,\"summary\":false}}}";
inline const std::string MANIFEST_V59_REMOTE_SIG_HEX =
    "3046022100e4277dc24a7ff34f3754b39af214ba7c19297053d4e2256675b8574d33d14f8f0221009b6836b13b00ca38326871e8de6cfa"
    "0168d4a16c7c981a242537c35f180313f5";

}

#endif
