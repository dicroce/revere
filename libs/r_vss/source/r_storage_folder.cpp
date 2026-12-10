#include "r_vss/r_storage_folder.h"
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <random>
#include <system_error>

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

bool r_vss::homes_hidden()
{
    if(getenv("INVOCATION_ID") == nullptr)
        return false;
    error_code ec;
    fs::directory_iterator it("/home", ec);
    return ec || it == fs::directory_iterator();
}

string r_vss::storage_folder_problem(const string& dir, bool homes_hidden)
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
        if(homes_hidden && in_a_home_folder(dir))
            problem += " Revere runs as a service, which can't see into home folders (/home, /root and /run/user): choose a folder outside them, such as one under /srv or /mnt.";
        return problem;
    }

    error_code ec;
    fs::remove(probe, ec);
    return string();
}
