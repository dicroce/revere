#include "test_r_motion_plugin_abi.h"
#include "r_vss/r_motion_event_plugin_host.h"
#include "r_vss/r_early_alerts.h"
#include "r_vss/r_person_tracker.h"
#include "r_disco/r_camera.h"
#include <string>

using namespace r_vss;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_motion_plugin_abi);

namespace
{
int current() { return R_MOTION_PLUGIN_ABI_VERSION; }
int older() { return R_MOTION_PLUGIN_ABI_VERSION - 1; }
}

void test_r_motion_plugin_abi::test_a_matching_plugin_loads()
{
    RTF_ASSERT(motion_plugin_abi_problem(current).empty());
}

// A plugin built against other headers would use the host's objects (an
// r_detection, the host itself) with the wrong layout: it's refused, and the
// log says why and what to do.
void test_r_motion_plugin_abi::test_a_stale_plugin_is_refused()
{
    auto none = motion_plugin_abi_problem(nullptr);
    RTF_ASSERT(none.find("built before motion plugins carried an ABI version") != string::npos);
    RTF_ASSERT(none.find("rebuild it with this Revere") != string::npos);

    auto old = motion_plugin_abi_problem(older);
    RTF_ASSERT(old.find("ABI version " + to_string(R_MOTION_PLUGIN_ABI_VERSION - 1)) != string::npos);
    RTF_ASSERT(old.find("this Revere's is " + to_string(R_MOTION_PLUGIN_ABI_VERSION)) != string::npos);
}

// A plugin built for another Revere often doesn't open at all: it needs a function this Revere's libraries no longer
// have under that name, so its ABI version can't even be asked. The log says that, and to rebuild it.
void test_r_motion_plugin_abi::test_a_plugin_that_does_not_open_says_why()
{
    const string rebuilt = "it needs a function this Revere's libraries don't have, so it was built for another version of Revere; rebuild it with this Revere";
    RTF_ASSERT(motion_plugin_load_problem("Failed to load library 'C:\\revere\\motion_plugins\\yolox_motion_plugin.dll'. Windows error code: 127") == rebuilt);
    RTF_ASSERT(motion_plugin_load_problem("Failed to load library '/opt/revere/motion_plugins/yolox_motion_plugin.so': /opt/revere/motion_plugins/yolox_motion_plugin.so: "
                                          "undefined symbol: _ZNK5r_vss14r_early_alerts17is_parked_vehicleE") == rebuilt);
    RTF_ASSERT(motion_plugin_load_problem("Failed to load library 'p.dylib': dlopen(p.dylib, 0x0002): Symbol not found: __ZNK5r_vss14r_early_alerts17is_parked_vehicleE") == rebuilt);
    // Anything else is the loader's own reason, as for a system plugin.
    RTF_ASSERT(motion_plugin_load_problem("Failed to load library 'C:\\p.dll'. Windows error code: 126") == "it needs a library this revere doesn't have");
    RTF_ASSERT(motion_plugin_load_problem("Failed to load library 'p.so': libncnn.so.1: cannot open shared object file: No such file or directory") ==
               "it needs libncnn.so.1, which this revere doesn't have");
}

// The classes a motion plugin shares with revere, as large as they are in this version of the plugin interface. If one
// changes size and the version doesn't, a plugin built before loads, and revere writes past the end of its objects.
// So when this fails: raise R_MOTION_PLUGIN_ABI_VERSION (r_motion_plugin.h) and write the new version and sizes here.
// Sizes depend on the compiler and its standard library, so one platform's stand for all.
void test_r_motion_plugin_abi::test_a_shared_class_that_changes_size_needs_a_new_version()
{
#if defined(__linux__) && defined(__x86_64__) && defined(__GLIBCXX__)
    RTF_ASSERT(R_MOTION_PLUGIN_ABI_VERSION == 5);
    RTF_ASSERT(sizeof(r_disco::r_camera) == 1512);
    RTF_ASSERT(sizeof(r_detection) == 128);
    RTF_ASSERT(sizeof(r_early_alerts) == 136);
    RTF_ASSERT(sizeof(r_person_tracker) == 88);
    RTF_ASSERT(sizeof(r_motion_event_plugin_host) == 152);
#else
    RTF_SKIP("the sizes are kept for 64-bit PCs with Linux");
#endif
}
