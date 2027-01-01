#include "test_r_storage_folder.h"
#include "r_vss/r_storage_folder.h"
#include <algorithm>
#include <vector>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#ifndef IS_WINDOWS
#include <pwd.h>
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
#ifdef IS_WINDOWS
    // No /tmp on Windows, and a path from the root with no drive isn't a full path there: refused as one, before
    // anything is made.
    for(auto p : {"/tmp/recordings", "/var/tmp/recordings", "/private/tmp/recordings"})
        RTF_ASSERT(storage_folder_problem(p).find("full path") != string::npos);
    RTF_ASSERT(storage_folder_problem(_root.string()).empty());
#else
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
#endif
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

    // One whose name would send the recordings' indexes elsewhere is refused by it.
    dir = _root / "a.nts.b";
    fs::create_directories(dir);
    RTF_ASSERT(storage_folder_problem(dir.string()).find("in its name doesn't work") != string::npos);
}

void test_r_storage_folder::test_the_top_of_a_drive_is_a_folder()
{
    // The folder picker leaves the separator off.
    RTF_ASSERT_EQUAL(picked_folder("E:"), string("E:\\"));
    for(const char* p : {"E:\\video", "/srv/video", "/", ""})
        RTF_ASSERT_EQUAL(picked_folder(p), string(p));
#ifdef IS_WINDOWS
    const auto drive = fs::temp_directory_path().root_name().string();
    RTF_ASSERT(storage_folder_problem(drive).find("full path") != string::npos);
    RTF_ASSERT(storage_folder_problem(picked_folder(drive)).find("full path") == string::npos);
#endif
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
#ifdef IS_WINDOWS
    // Revere isn't a systemd service on Windows (how_revere_sees_homes: not_a_service), so no home folder is hidden
    // from it, and /home is a Linux path.
    RTF_SKIP("Revere is a systemd service only on Linux");
#else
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

    // Only Revere's own system service gets a hint, not a process that systemd started some other way.
    auto invocation = getenv("INVOCATION_ID");
    string saved = invocation ? invocation : "";
#ifndef IS_WINDOWS
    unsetenv("INVOCATION_ID");
    RTF_ASSERT(how_revere_sees_homes() == service_homes::not_a_service);
    // A desktop Revere started by a user service (a compositor) inherits INVOCATION_ID: still not the service.
    setenv("INVOCATION_ID", "0123456789abcdef0123456789abcdef", 1);
    RTF_ASSERT(how_revere_sees_homes() == service_homes::not_a_service);
    if(invocation)
        setenv("INVOCATION_ID", saved.c_str(), 1);
    else
        unsetenv("INVOCATION_ID");
#endif
#endif
}

void test_r_storage_folder::test_only_revere_service_counts_as_the_service()
{
    // cgroup v2, with and without the last newline, and v1's named systemd hierarchy among others.
    RTF_ASSERT(cgroup_is_revere_service("0::/system.slice/revere.service\n"));
    RTF_ASSERT(cgroup_is_revere_service("0::/system.slice/revere.service"));
    RTF_ASSERT(cgroup_is_revere_service("12:cpu,cpuacct:/system.slice/revere.service\n1:name=systemd:/system.slice/revere.service\n"));

    // A desktop session, an app under a compositor's user service, a user unit of the same name, and lookalikes.
    for(auto c : {"0::/user.slice/user-1000.slice/session-3.scope\n",
                  "0::/user.slice/user-1000.slice/user@1000.service/app.slice/app-compositor-revere-1234.scope\n",
                  "0::/user.slice/user-1000.slice/user@1000.service/app.slice/revere.service\n",
                  "0::/system.slice/other-revere.service\n",
                  "0::/system.slice/revere.service/child\n",
                  "0::/system.slice/revere.service.d\n",
                  "0::/\n",
                  "/system.slice/revere.service\n",
                  ""})
        RTF_ASSERT(!cgroup_is_revere_service(c));
}

void test_r_storage_folder::test_which_paths_are_in_a_home_folder()
{
    for(auto p : {"/home", "/home/", "/home/someone/recordings", "/root/x", "/run/user/1000/media", "/srv/../home/x"})
        RTF_ASSERT(in_a_home_folder(p));
    for(auto p : {"/homework/x", "/srv/home/x", "/run/x", "/home/../srv/x", "/", "/mnt/recordings"})
        RTF_ASSERT(!in_a_home_folder(p));
}

void test_r_storage_folder::test_a_service_says_why_a_desktop_mounted_disk_cant_be_used()
{
#ifndef IS_WINDOWS
    auto pw = getpwuid(geteuid());
    RTF_ASSERT(pw != nullptr && pw->pw_name != nullptr);
    const string me = pw->pw_name;

    // A disk the desktop mounted for a person: /media/<user>/<disk>, or /run/media/<user>/<disk>.
    RTF_ASSERT_EQUAL(desktop_mounts_folder("/media/" + me + "/disk2/revere"), "/media/" + me);
    RTF_ASSERT_EQUAL(desktop_mounts_folder("/media/" + me + "/disk2"), "/media/" + me);
    RTF_ASSERT_EQUAL(desktop_mounts_folder("/run/media/" + me + "/disk2/revere/"), "/run/media/" + me);
    RTF_ASSERT_EQUAL(desktop_mounts_folder("/srv/../media/" + me + "/disk2"), "/media/" + me);
    // Not the person's folder itself, a disk mounted straight under /media, nor anything else.
    for(auto p : {string("/media/") + me, string("/media/.revere-ut-no-such-user/disk2"), string("/media"), string("/mnt/disk2"),
                  string("/mediaX/") + me + "/disk2", string("/run/user/1000/disk2"), string("/media/") + me + "/../x/y"})
        RTF_ASSERT(desktop_mounts_folder(p).empty());

    // The hint, for a service only, naming the folder in the way (nothing is made under /media).
    const string on_disk = "/media/" + me + "/.revere-storage-folder-ut-not-there/recordings";
    RTF_ASSERT(!fs::exists("/media/" + me + "/.revere-storage-folder-ut-not-there"));
    auto plain = storage_folder_problem(on_disk);
    RTF_ASSERT(!plain.empty() && plain.find("the desktop") == string::npos);
    for(auto homes : {service_homes::hidden, service_homes::visible})
    {
        auto hint = storage_folder_problem(on_disk, homes);
        RTF_ASSERT(hint.find(plain) == 0);
        RTF_ASSERT(hint.find("the desktop lets only its owner through /media/" + me + ",") != string::npos);
        RTF_ASSERT(hint.find("mount the disk under /mnt") != string::npos);
        RTF_ASSERT(hint.find("install the service again") == string::npos);
    }
#endif
}
