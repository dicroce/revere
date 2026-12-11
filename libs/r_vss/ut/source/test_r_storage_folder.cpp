#include "test_r_storage_folder.h"
#include "r_vss/r_storage_folder.h"
#include <algorithm>
#include <vector>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#ifndef IS_WINDOWS
#include <unistd.h>
#endif

using namespace r_vss;
using namespace std;
namespace fs = std::filesystem;

REGISTER_TEST_FIXTURE(test_r_storage_folder);

static fs::path _root;

static bool _in_a_temp_folder(const fs::path& p)
{
    auto normal = p.lexically_normal();
    for(auto top : {"/tmp", "/var/tmp", "/private/tmp", "/private/var/tmp"})
    {
        auto t = fs::path(top);
        auto m = std::mismatch(t.begin(), t.end(), normal.begin(), normal.end());
        if(m.first == t.end())
            return true;
    }
    return false;
}

// Where the tests make their folders: not in a temp folder, which the check refuses (test_a_temp_folder_is_refused).
// The current folder, or else the test program's own folder.
static fs::path _place_outside_temp_folders()
{
    vector<fs::path> places{fs::current_path()};
    std::error_code ec;
    auto exe = fs::read_symlink("/proc/self/exe", ec);
    if(!ec)
        places.push_back(exe.parent_path());
    for(auto& p : places)
        if(!_in_a_temp_folder(p))
            return p;
    const char* why = "test_r_storage_folder needs a folder outside /tmp and /var/tmp: run it from one";
    fprintf(stderr, "%s\n", why);
    throw runtime_error(why);
}

void test_r_storage_folder::setup()
{
    _root = _place_outside_temp_folders() / ("r_storage_folder_ut_" + to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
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

void test_r_storage_folder::test_a_temp_folder_is_refused()
{
    // By its path, before anything is made there: the same answer whether it exists or not.
    const string deleted = "gets deleted";
    for(auto p : {"/tmp", "/tmp/", "/tmp/recordings", "/var/tmp/recordings", "/srv/../tmp/recordings",
                  "/private/tmp/recordings", "/private/var/tmp/recordings"})
        RTF_ASSERT(storage_folder_problem(p).find(deleted) != string::npos);

    // Only those two: a name that starts the same, or a tmp folder elsewhere, gets the usual check.
    for(auto p : {"/tmpfiles/recordings", "/srv/tmp/recordings", "/var/tmpx/recordings", "/private/tmpx/recordings",
                  "/private/srv/recordings"})
        RTF_ASSERT(storage_folder_problem(p).find(deleted) == string::npos);
    RTF_ASSERT(storage_folder_problem(_root.string()).empty());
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
