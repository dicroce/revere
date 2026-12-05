#ifndef _plugin_host_dirs_h
#define _plugin_host_dirs_h

#include "r_vss/r_system_plugin_host.h"
#include "r_utils/r_file.h"
#include <string>

// The folders a test's plugin host loads from: the test's own data folder, and nothing else. The host's one-argument
// constructor also loads "system_plugins" in the working directory. A full build puts the real plugins there, so a
// test run from its bin directory had plugins it never installed.
inline r_vss::r_system_plugin_dirs test_plugin_dirs(const std::string& top)
{
    r_vss::r_system_plugin_dirs dirs;
    dirs.load.push_back(top + PATH_SLASH + "system_plugins");
    return dirs;
}

#endif
