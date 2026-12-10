#include "test_r_storage_folder.h"
#include "r_vss/r_storage_folder.h"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#ifndef IS_WINDOWS
#include <unistd.h>
#endif

using namespace r_vss;
using namespace std;
namespace fs = std::filesystem;

REGISTER_TEST_FIXTURE(test_r_storage_folder);

static fs::path _root;

void test_r_storage_folder::setup()
{
    _root = fs::temp_directory_path() / ("r_storage_folder_ut_" + to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::remove_all(_root);
    fs::create_directories(_root);
}

void test_r_storage_folder::teardown()
{
    std::error_code ec;
    fs::permissions(_root / "locked", fs::perms::owner_all, ec);
    fs::remove_all(_root, ec);
}

static bool _empty_folder(const fs::path& dir)
{
    return fs::is_directory(dir) && fs::directory_iterator(dir) == fs::directory_iterator();
}

// The answer, with the path it names taken out: what's left is the same for every folder Revere can't use.
static string _answer_without(const fs::path& dir)
{
    auto answer = storage_folder_problem(dir.string());
    auto at = answer.find(dir.string());
    if(at != string::npos)
        answer.erase(at, dir.string().size());
    return answer;
}

void test_r_storage_folder::test_a_folder_revere_can_write_in_is_taken()
{
    auto dir = _root / "recordings";
    fs::create_directories(dir);
    RTF_ASSERT(storage_folder_problem(dir.string()).empty());
    // The check leaves nothing behind.
    RTF_ASSERT(_empty_folder(dir));

    // With a separator at the end too.
    RTF_ASSERT(storage_folder_problem(dir.string() + "/").empty());
    RTF_ASSERT(_empty_folder(dir));
}

void test_r_storage_folder::test_every_folder_it_cant_use_gets_one_answer()
{
    // No folder there; a file there; a file's "folder"; a folder Revere may not write in (below): the same words for
    // each, so they don't tell which exist.
    auto missing = _root / "not-there";
    auto file = _root / "a-file";
    { ofstream f(file); f << "x"; }

    auto answer = _answer_without(missing);
    RTF_ASSERT(!answer.empty());
    RTF_ASSERT(storage_folder_problem(missing.string()).find(missing.string()) != string::npos);
    RTF_ASSERT(_answer_without(file) == answer);
    RTF_ASSERT(_answer_without(file / "below") == answer);
    RTF_ASSERT(!fs::exists(missing));
    RTF_ASSERT(fs::file_size(file) == 1);

#ifndef IS_WINDOWS
    // Root may write in it anyway: skip.
    if(geteuid() != 0)
    {
        auto locked = _root / "locked";
        fs::create_directories(locked);
        fs::permissions(locked, fs::perms::owner_read | fs::perms::owner_exec, fs::perm_options::replace);
        RTF_ASSERT(_answer_without(locked) == answer);
        fs::permissions(locked, fs::perms::owner_all, fs::perm_options::replace);
        RTF_ASSERT(_empty_folder(locked));
    }
#endif
}

void test_r_storage_folder::test_a_path_that_isnt_full_is_refused()
{
    auto full_path = string("full path");
    RTF_ASSERT(storage_folder_problem("").find(full_path) != string::npos);
    RTF_ASSERT(storage_folder_problem("recordings").find(full_path) != string::npos);
    RTF_ASSERT(storage_folder_problem("./recordings").find(full_path) != string::npos);
    RTF_ASSERT(storage_folder_problem("../recordings").find(full_path) != string::npos);
    // Nothing was made relative to wherever the recorder runs from.
    RTF_ASSERT(!fs::exists("recordings"));
}

void test_r_storage_folder::test_a_service_says_why_a_home_folder_cant_be_used()
{
    // A folder in a home that isn't there (nothing is made under /home).
    const string in_home = "/home/.revere-storage-folder-ut-not-there/recordings";
    RTF_ASSERT(!fs::exists("/home/.revere-storage-folder-ut-not-there"));
    const string reinstall = "install the service again", access = "give it access";

    auto plain = storage_folder_problem(in_home);
    RTF_ASSERT(!plain.empty());
    RTF_ASSERT(plain.find(reinstall) == string::npos && plain.find(access) == string::npos);

    // A service installed with home folders hidden: the same answer, and to install it again.
    auto hidden = storage_folder_problem(in_home, service_homes::hidden);
    RTF_ASSERT(hidden.find(plain) == 0);
    RTF_ASSERT(hidden.find(reinstall) != string::npos && hidden.find(access) == string::npos);

    // One that sees them, running as a user of its own: to give that user access.
    auto visible = storage_folder_problem(in_home, service_homes::visible);
    RTF_ASSERT(visible.find(plain) == 0);
    RTF_ASSERT(visible.find(access) != string::npos && visible.find(reinstall) == string::npos);
    RTF_ASSERT(visible.find("runs as a service, as ") != string::npos);

    // Not for a folder outside the homes, nor for one it can use.
    auto missing = (_root / "not-there").string();
    if(!in_a_home_folder(missing))
    {
        RTF_ASSERT(storage_folder_problem(missing, service_homes::hidden) == storage_folder_problem(missing));
        RTF_ASSERT(storage_folder_problem(missing, service_homes::visible) == storage_folder_problem(missing));
    }
    RTF_ASSERT(storage_folder_problem(_root.string(), service_homes::hidden).empty());
    RTF_ASSERT(storage_folder_problem(_root.string(), service_homes::visible).empty());

    // Only a systemd service gets a hint.
    auto invocation = getenv("INVOCATION_ID");
    string saved = invocation ? invocation : "";
#ifndef IS_WINDOWS
    unsetenv("INVOCATION_ID");
    RTF_ASSERT(how_revere_sees_homes() == service_homes::not_a_service);
    if(invocation)
        setenv("INVOCATION_ID", saved.c_str(), 1);
#endif
}

void test_r_storage_folder::test_which_paths_are_in_a_home_folder()
{
    for(auto p : {"/home", "/home/", "/home/someone/recordings", "/root/x", "/run/user/1000/media", "/srv/../home/x"})
        RTF_ASSERT(in_a_home_folder(p));
    for(auto p : {"/homework/x", "/srv/home/x", "/run/x", "/home/../srv/x", "/", "/mnt/recordings"})
        RTF_ASSERT(!in_a_home_folder(p));
}
