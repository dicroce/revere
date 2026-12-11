#include "r_vss/r_storage_folder.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <system_error>

using namespace std;
namespace fs = std::filesystem;

// Whether path is top or in it, by whole path components: /tmpfiles isn't in /tmp.
static bool _in(const fs::path& path, const fs::path& top)
{
    auto p = path.begin();
    for(auto t = top.begin(); t != top.end(); ++t, ++p)
        if(p == path.end() || *p != *t)
            return false;
    return true;
}

string r_vss::storage_folder_problem(const string& dir)
{
    if(dir.empty() || !fs::path(dir).is_absolute())
        return "Enter the full path of a folder on the machine Revere runs on.";

    auto normal = fs::path(dir).lexically_normal();
    // macOS's /tmp and /var/tmp are links to /private/tmp and /private/var/tmp.
    if(_in(normal, "/tmp") || _in(normal, "/var/tmp") || _in(normal, "/private/tmp") || _in(normal, "/private/var/tmp"))
        return "Revere can't keep recordings in " + dir + ": what's in /tmp and /var/tmp gets deleted. Choose a folder elsewhere, such as one under /srv or /mnt.";

    // A name nothing else uses, so the check never touches a file that was there.
    random_device rd;
    char name[64];
    snprintf(name, sizeof(name), ".revere-write-check-%08x%08x", (unsigned)rd(), (unsigned)rd());
    auto probe = fs::path(dir) / name;

    bool made = false;
    {
        ofstream f(probe, ios::out | ios::binary);
        made = f.is_open();
    }
    if(!made)
        return "Revere can't keep recordings in " + dir + ": it needs a folder there, on the machine Revere runs on, that Revere may write in.";

    error_code ec;
    fs::remove(probe, ec);
    return string();
}
