#include "test_r_storage_folder.h"
#include "r_vss/r_storage_folder.h"
#include <chrono>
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
    // Not in the temp folder, which the check refuses (test_a_temp_folder_is_refused).
    _root = fs::current_path() / ("r_storage_folder_ut_" + to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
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
    for(auto p : {"/tmp", "/tmp/", "/tmp/recordings", "/var/tmp/recordings", "/srv/../tmp/recordings"})
        RTF_ASSERT(storage_folder_problem(p).find(deleted) != string::npos);

    // Only those two: a name that starts the same, or a tmp folder elsewhere, gets the usual check.
    for(auto p : {"/tmpfiles/recordings", "/srv/tmp/recordings", "/var/tmpx/recordings"})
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
