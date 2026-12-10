#include "r_vss/r_storage_folder.h"
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <system_error>

using namespace std;
namespace fs = std::filesystem;

string r_vss::storage_folder_problem(const string& dir)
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
        return "Revere can't keep recordings in " + dir + ": it needs a folder there, on the machine Revere runs on, that Revere may write in.";

    error_code ec;
    fs::remove(probe, ec);
    return string();
}
