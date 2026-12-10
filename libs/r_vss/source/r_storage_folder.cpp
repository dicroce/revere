#include "r_vss/r_storage_folder.h"
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>
#include <system_error>
#ifndef IS_WINDOWS
#include <pwd.h>
#include <unistd.h>
#endif

using namespace std;
namespace fs = std::filesystem;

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

r_vss::service_homes r_vss::how_revere_sees_homes()
{
    if(getenv("INVOCATION_ID") == nullptr)
        return service_homes::not_a_service;
    error_code ec;
    fs::directory_iterator it("/home", ec);
    return (ec || it == fs::directory_iterator()) ? service_homes::hidden : service_homes::visible;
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

string r_vss::storage_folder_problem(const string& dir, service_homes homes)
{
    if(dir.empty() || !fs::path(dir).is_absolute())
        return "Enter the full path of a folder on the machine Revere runs on.";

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
        return problem;
    }

    error_code ec;
    fs::remove(probe, ec);
    return string();
}
