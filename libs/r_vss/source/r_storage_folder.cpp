#include "r_vss/r_storage_folder.h"
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>
#include <system_error>
#include <vector>
#ifndef IS_WINDOWS
#include <pwd.h>
#include <unistd.h>
#endif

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

bool r_vss::in_a_home_folder(const string& dir)
{
    auto path = fs::path(dir).lexically_normal();
    for(auto home : {"/home", "/root", "/run/user"})
    {
        auto h = fs::path(home);
        auto mismatch = std::mismatch(h.begin(), h.end(), path.begin(), path.end());
        if(mismatch.first == h.end())
            return true;
    }
    return false;
}

string r_vss::desktop_mounts_folder(const string& dir)
{
#ifndef IS_WINDOWS
    auto path = fs::path(dir).lexically_normal();
    for(auto base : {"/media", "/run/media"})
    {
        auto b = fs::path(base);
        auto mismatch = std::mismatch(b.begin(), b.end(), path.begin(), path.end());
        if(mismatch.first != b.end())
            continue;
        vector<string> below;
        for(auto it = mismatch.second; it != path.end(); ++it)
            if(!it->empty())
                below.push_back(it->string());
        // The person's folder, then the disk in it.
        if(below.size() >= 2 && getpwnam(below[0].c_str()) != nullptr)
            return (b / below[0]).string();
    }
#else
    (void)dir;
#endif
    return string();
}

bool r_vss::cgroup_is_revere_service(const string& proc_self_cgroup)
{
    size_t start = 0;
    while(start < proc_self_cgroup.size())
    {
        auto end = proc_self_cgroup.find('\n', start);
        if(end == string::npos)
            end = proc_self_cgroup.size();
        auto line = proc_self_cgroup.substr(start, end - start);
        start = end + 1;
        // "<id>:<controllers>:<path>"; the path may itself hold ':'.
        auto first = line.find(':');
        auto second = first == string::npos ? string::npos : line.find(':', first + 1);
        if(second != string::npos && line.substr(second + 1) == "/system.slice/revere.service")
            return true;
    }
    return false;
}

r_vss::service_homes r_vss::how_revere_sees_homes()
{
#ifdef IS_WINDOWS
    return service_homes::not_a_service;
#else
    ifstream f("/proc/self/cgroup");
    string cgroup((istreambuf_iterator<char>(f)), istreambuf_iterator<char>());
    if(!cgroup_is_revere_service(cgroup))
        return service_homes::not_a_service;
    error_code ec;
    fs::directory_iterator it("/home", ec);
    return (ec || it == fs::directory_iterator()) ? service_homes::hidden : service_homes::visible;
#endif
}

// The name of the user Revere runs as, in quotes, or "its own user" when it can't be told.
static string _service_user()
{
#ifndef IS_WINDOWS
    if(auto pw = getpwuid(geteuid()); pw && pw->pw_name && *pw->pw_name)
        return string("the user \"") + pw->pw_name + "\"";
#endif
    return "its own user";
}

string r_vss::picked_folder(const string& dir)
{
    return (dir.size() == 2 && dir[1] == ':') ? dir + "\\" : dir;
}

string r_vss::folder_name_problem(const string& dir)
{
    if(dir.find(".nts") == string::npos)
        return string();
    return "Revere can't keep recordings in " + dir + ": a folder with \".nts\" in its name doesn't work. Choose another folder.";
}

string r_vss::storage_folder_problem(const string& dir, service_homes homes)
{
    if(dir.empty() || !fs::path(dir).is_absolute())
        return "Enter the full path of a folder on the machine Revere runs on.";
    if(const auto problem = folder_name_problem(dir); !problem.empty())
        return problem;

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
    {
        string problem = "Revere can't keep recordings in " + dir + ": it needs a folder there, on the machine Revere runs on, that Revere may write in.";
        if(homes != service_homes::not_a_service && in_a_home_folder(dir))
        {
            if(homes == service_homes::hidden)
                problem += " This Revere service was installed with home folders hidden from it: install the service again (revere --install-service) to let it use one, or choose a folder outside them, such as one under /srv or /mnt.";
            else
                problem += " Revere runs as a service, as " + _service_user() + ", which may not write in another user's home folder: give it access to the folder (see the README), or choose one outside home folders, such as under /srv or /mnt.";
        }
        else if(homes != service_homes::not_a_service)
        {
            auto person = desktop_mounts_folder(dir);
            if(!person.empty())
                problem += " Revere runs as a service, as " + _service_user() + ", and the desktop lets only its owner through " + person +
                           ", the folder it mounted this disk in: let Revere's user through it too (see the README), or mount the disk under /mnt instead.";
        }
        return problem;
    }

    error_code ec;
    fs::remove(probe, ec);
    return string();
}
