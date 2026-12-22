#include "test_r_recording_access.h"
#include "r_vss/r_recording_access.h"
#include "r_vss/r_storage_ops.h"
#include "r_utils/r_file_access.h"
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#ifdef IS_WINDOWS
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#else
#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/xattr.h>
#endif
#endif

using namespace r_vss;
using namespace r_utils;
using namespace std;
namespace fs = std::filesystem;
using others = r_file_access::others;

REGISTER_TEST_FIXTURE(test_r_recording_access);

static fs::path _root;   // a folder every account can get to, whose new folders are open to them, as on a second drive
static fs::path _dir;    // in it, where a camera records

static const vector<string> CAMERA_FILES = {"Garage.nts", "Garage_sub.nts", "Garage.mdb", "Garage.db", "Garage.mdnts", "Garage.mdnts.db",
                                            "Garage.thumbs", "Garage.thumbs.db", "Garage.pics", "Garage.pics.db", "Garage.best"};

static void _write(const fs::path& p, const string& body = "x")
{
    ofstream f(p, ios::binary);
    f << body;
}

// A folder as a new one is on a second drive: others may look in it, and open what is in it.
static fs::path _open_folder(const string& name)
{
    auto d = _root / name;
    fs::create_directories(d);
#ifndef IS_WINDOWS
    chmod(d.c_str(), 0755);
#endif
    return d;
}

static void _camera_file(const fs::path& p)
{
    _write(p);
#ifndef IS_WINDOWS
    chmod(p.c_str(), 0644);
#endif
}

static others _who(const fs::path& p) { return r_file_access::who_else(p.u8string()); }

static size_t _open_files(const fs::path& dir)
{
    size_t n = 0;
    for(const auto& f : CAMERA_FILES)
        n += _who(dir / f) != others::none ? 1 : 0;
    return n;
}

#ifdef IS_WINDOWS
static bool _run(const string& command) { return system((command + " >nul 2>&1").c_str()) == 0; }

// Gives a folder this owner or this access list, in Windows' own notation (SDDL): icacls takes no account that the
// computer doesn't know. What is in the folder follows, where it takes its access from there.
static bool _set_access(const fs::path& p, const string& sddl, SECURITY_INFORMATION what)
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if(!ConvertStringSecurityDescriptorToSecurityDescriptorA(sddl.c_str(), SDDL_REVISION_1, &descriptor, nullptr))
        return false;
    BOOL present = FALSE, by_default = FALSE;
    PACL acl = nullptr;
    PSID owner = nullptr;
    auto wide = p.wstring();
    const bool ok = GetSecurityDescriptorDacl(descriptor, &present, &acl, &by_default) &&
                    GetSecurityDescriptorOwner(descriptor, &owner, &by_default) &&
                    SetNamedSecurityInfoW(wide.data(), SE_FILE_OBJECT, what, owner, nullptr, acl, nullptr) == ERROR_SUCCESS;
    LocalFree(descriptor);
    return ok;
}

static bool _names(const fs::path& p, const string& sid)
{
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    PACL acl = nullptr;
    if(GetNamedSecurityInfoW(p.wstring().c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &acl, nullptr, &descriptor) != ERROR_SUCCESS)
        return false;
    LPSTR text = nullptr;
    const bool found = ConvertSecurityDescriptorToStringSecurityDescriptorA(descriptor, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &text, nullptr) &&
                       string(text).find(sid) != string::npos;
    LocalFree(text);
    LocalFree(descriptor);
    return found;
}
#endif

void test_r_recording_access::setup()
{
    const auto name = "revere_recording_access_ut_" + to_string(std::chrono::steady_clock::now().time_since_epoch().count());
#ifdef IS_WINDOWS
    _root = fs::temp_directory_path() / name;
    fs::create_directories(_root);
    // As Windows sets up a second drive: any signed-in account may change what is on it, handed down to everything there.
    RTF_ASSERT(_run("icacls \"" + _root.string() + "\" /grant *S-1-5-11:(OI)(CI)M"));
#else
    _root = fs::path("/tmp") / name;
    fs::create_directories(_root);
    chmod(_root.c_str(), 0755);
#endif
    _dir = _open_folder("recordings");
    for(const auto& f : CAMERA_FILES)
        _camera_file(_dir / f);
}

void test_r_recording_access::teardown()
{
    error_code ec;
    fs::remove_all(_root, ec);
}

void test_r_recording_access::test_a_folder_of_recordings_becomes_private()
{
    RTF_ASSERT(_who(_dir) == others::by_default);
    RTF_ASSERT_EQUAL(_open_files(_dir), CAMERA_FILES.size());

    RTF_ASSERT_EQUAL(keep_recordings_private(_dir.string()), string());
    RTF_ASSERT(_who(_dir) == others::none);
    RTF_ASSERT_EQUAL(_open_files(_dir), (size_t)0);
#ifdef IS_WINDOWS
    // As Windows' own tool shows it.
    RTF_ASSERT(!_run("icacls \"" + _dir.string() + "\" | findstr /C:\"Authenticated Users\""));
    RTF_ASSERT(!_run("icacls \"" + (_dir / "Garage.nts").string() + "\" | findstr /C:\"Authenticated Users\""));
    RTF_ASSERT(_run("icacls \"" + _root.string() + "\" | findstr /C:\"Authenticated Users\""));
    // The README's way back, and what the next look does.
    RTF_ASSERT(_run("icacls \"" + _dir.string() + "\" /reset /t"));
    RTF_ASSERT(_who(_dir) == others::by_default);
    RTF_ASSERT_EQUAL(_open_files(_dir), CAMERA_FILES.size());
    RTF_ASSERT_EQUAL(keep_recordings_private(_dir.string()), string());
    RTF_ASSERT(_who(_dir) == others::none);
    RTF_ASSERT_EQUAL(_open_files(_dir), (size_t)0);
#else
    struct stat st;
    RTF_ASSERT(stat(_dir.c_str(), &st) == 0 && (st.st_mode & 0707) == 0700);
    RTF_ASSERT(stat((_dir / "Garage.nts").c_str(), &st) == 0 && (st.st_mode & 0707) == 0600);
#endif

    // The account Revere runs as still reads, writes, makes and deletes in it.
    _write(_dir / "Garage.nts", "more");
    _write(_dir / "Porch.nts");
    RTF_ASSERT(fs::file_size(_dir / "Garage.nts") == 4);
    RTF_ASSERT(fs::remove(_dir / "Porch.nts"));
    RTF_ASSERT_EQUAL(keep_recordings_private(_dir.string()), string());
}

void test_r_recording_access::test_new_files_and_open_ones_are_private_too()
{
    // One being written while it changes, as a recording is.
    fstream writing(_dir / "Garage.nts", ios::in | ios::out | ios::binary);
    writing << "before";
    writing.flush();
    keep_recordings_private(_dir.string());
    writing << "after";
    writing.flush();
    RTF_ASSERT(writing.good());
    RTF_ASSERT(_who(_dir / "Garage.nts") == others::none);
    RTF_ASSERT_EQUAL(fs::file_size(_dir / "Garage.nts"), (uintmax_t)11);
    writing.close();

    // One made after: the next look takes care of it (on Windows it was private from the start).
    _camera_file(_dir / "Porch.nts");
#ifdef IS_WINDOWS
    RTF_ASSERT(_who(_dir / "Porch.nts") == others::none);
#endif
    keep_recordings_private(_dir.string());
    RTF_ASSERT(_who(_dir / "Porch.nts") == others::none);

#ifdef IS_WINDOWS
    // The README's way to let another account in reaches the files that are there, and stays. On the folder alone it
    // does when there are only recordings in it: those take their access from the folder.
    const string users = "*S-1-5-32-545:";
    auto let_in = [](const fs::path& to, const string& whom) { return _run("icacls \"" + to.string() + "\" /grant \"" + whom + "\""); };
    RTF_ASSERT(let_in(_dir, users + "(OI)(CI)F"));
    RTF_ASSERT(_who(_dir / "Garage.nts") == others::by_default);
    RTF_ASSERT(let_in(_dir / "*", users + "F"));
    keep_recordings_private(_dir.string());
    RTF_ASSERT(_who(_dir) == others::on_purpose);
    RTF_ASSERT(_who(_dir / "Garage.nts") == others::on_purpose);

    // Beside other files each recording is closed by itself, so it takes the second command.
    const auto mixed = _open_folder("mixed");
    _camera_file(mixed / "Garage.nts");
    _camera_file(mixed / "holiday.mp4");
    keep_recordings_private(mixed.string());
    RTF_ASSERT(let_in(mixed, users + "(OI)(CI)RX"));
    RTF_ASSERT(_who(mixed / "Garage.nts") == others::none);
    RTF_ASSERT(let_in(mixed / "*", users + "RX"));
    keep_recordings_private(mixed.string());
    RTF_ASSERT(_who(mixed / "Garage.nts") == others::on_purpose);
#endif
}

void test_r_recording_access::test_other_things_in_the_folder_are_left_alone()
{
    // A person's own files beside the recordings, one with an ending Revere uses too, and a folder.
    _camera_file(_dir / "holiday.mp4");
    _camera_file(_dir / "contacts.db");
    fs::create_directories(_dir / "photos");
    keep_recordings_private(_dir.string());
    RTF_ASSERT_EQUAL(_open_files(_dir), (size_t)0);
    RTF_ASSERT(_who(_dir) == others::by_default);
    RTF_ASSERT(_who(_dir / "holiday.mp4") == others::by_default);
    RTF_ASSERT(_who(_dir / "contacts.db") == others::by_default);

    // What a disk or desktop puts in every folder doesn't count as someone's own.
    auto disk = _open_folder("disk");
    _camera_file(disk / "Garage.nts");
    fs::create_directories(disk / "lost+found");
    _write(disk / ".DS_Store");
    keep_recordings_private(disk.string());
    RTF_ASSERT(_who(disk) == others::none);
}

void test_r_recording_access::test_names_in_any_language()
{
    const auto dir = _root / fs::u8path("Vid\xc3\xa9os \xe9\x98\xb2\xe7\x8a\xaf");
    fs::create_directories(dir);
    _camera_file(dir / fs::u8path("Entr\xc3\xa9" "e.nts"));
    _camera_file(dir / fs::u8path("Entr\xc3\xa9" "e.thumbs"));
    keep_recordings_private(dir.u8string());
    RTF_ASSERT(_who(dir) == others::none);
    RTF_ASSERT(_who(dir / fs::u8path("Entr\xc3\xa9" "e.nts")) == others::none);
    RTF_ASSERT(_who(dir / fs::u8path("Entr\xc3\xa9" "e.thumbs")) == others::none);

    // One a person put there with a camera's.
    const auto mixed = _root / "mixed";
    fs::create_directories(mixed);
    _camera_file(mixed / "Garage.nts");
    _camera_file(mixed / fs::u8path("\xf0\x9f\x8e\x89.mp4"));
    keep_recordings_private(mixed.u8string());
    RTF_ASSERT(_who(mixed / "Garage.nts") == others::none);
    RTF_ASSERT(_who(mixed / fs::u8path("\xf0\x9f\x8e\x89.mp4")) == others::by_default);
}

void test_r_recording_access::test_a_folder_shared_on_purpose_is_left_and_said()
{
#if defined(IS_WINDOWS)
    RTF_ASSERT(_run("icacls \"" + _dir.string() + "\" /grant *S-1-5-32-545:(OI)(CI)R"));
#elif defined(__linux__)
    // user::rwx, user:nobody:r-x, group::r-x, mask::r-x, other::r-x
    const uint32_t nobody = 65534;
    vector<uint8_t> acl = {2, 0, 0, 0};
    auto entry = [&](uint16_t tag, uint16_t perm, uint32_t id) {
        for(uint32_t v : {(uint32_t)tag | ((uint32_t)perm << 16), id})
            for(int i = 0; i < 4; ++i)
                acl.push_back((uint8_t)(v >> (8 * i)));
    };
    entry(0x01, 7, 0xffffffff); entry(0x02, 5, nobody); entry(0x04, 5, 0xffffffff); entry(0x10, 5, 0xffffffff); entry(0x20, 5, 0xffffffff);
    if(setxattr(_dir.c_str(), "system.posix_acl_access", acl.data(), acl.size(), 0) != 0)
        RTF_SKIP("this disk keeps no access lists");
#else
    if(system(("chmod +a 'everyone allow list,search,readattr' '" + _dir.string() + "'").c_str()) != 0)
        RTF_SKIP("this disk keeps no access lists");
#endif
    RTF_ASSERT(_who(_dir) == others::on_purpose);
    const auto said = keep_recordings_private(_dir.string());
    RTF_ASSERT(said.find("their folder is shared") != string::npos);
    RTF_ASSERT(_who(_dir) == others::on_purpose);
    RTF_ASSERT_EQUAL(_open_files(_dir), CAMERA_FILES.size());

    // Kept with what was found, for the pages that show it; gone when the sharing is.
    r_recording_access access;
    access.tend({_dir.string()});
    RTF_ASSERT_EQUAL(access.note(_dir.string()), said);
    RTF_ASSERT_EQUAL(access.note(_root.string()), string());
#if defined(IS_WINDOWS)
    RTF_ASSERT(_run("icacls \"" + _dir.string() + "\" /remove:g *S-1-5-32-545"));
#elif defined(__linux__)
    removexattr(_dir.c_str(), "system.posix_acl_access");
#else
    system(("chmod -N '" + _dir.string() + "'").c_str());
#endif
    access.tend({_dir.string()});
    RTF_ASSERT_EQUAL(access.note(_dir.string()), string());
    RTF_ASSERT_EQUAL(_open_files(_dir), (size_t)0);
}

void test_r_recording_access::test_a_group_with_the_owners_name_keeps_its_access()
{
#ifdef IS_WINDOWS
    RTF_SKIP("groups on a file are Linux's and macOS's");
#else
    auto me = getpwuid(geteuid());
    auto group = getgrgid(getegid());
    struct stat st;
    if(!me || !group || stat(_dir.c_str(), &st) != 0 || string(group->gr_name) != me->pw_name || st.st_gid != getegid())
        RTF_SKIP("this account has no group of its own");
    // Someone added to it was added on purpose: only everyone else's access goes.
    keep_recordings_private(_dir.string());
    RTF_ASSERT(stat(_dir.c_str(), &st) == 0 && (st.st_mode & 0777) == 0750);
    RTF_ASSERT(stat((_dir / "Garage.nts").c_str(), &st) == 0 && (st.st_mode & 0777) == 0640);
#endif
}

void test_r_recording_access::test_a_folder_everyone_may_change_is_said()
{
#ifdef IS_WINDOWS
    RTF_SKIP("on Windows a file's own list says who may delete it");
#else
    _camera_file(_dir / "holiday.mp4");
    chmod(_dir.c_str(), 0777);
    RTF_ASSERT(keep_recordings_private(_dir.string()).find("can delete these recordings") != string::npos);
    RTF_ASSERT_EQUAL(_open_files(_dir), (size_t)0);
    // The sticky bit lets each account delete only its own files.
    chmod(_dir.c_str(), 01777);
    RTF_ASSERT_EQUAL(keep_recordings_private(_dir.string()), string());
#endif
}

#ifdef IS_WINDOWS
// While it lives this thread is an ordinary account's, not an administrator's: what an administrator made is another's.
struct as_an_ordinary_account
{
    HANDLE token {nullptr};
    bool ok {false};
    as_an_ordinary_account()
    {
        uint8_t sid[SECURITY_MAX_SID_SIZE];
        DWORD size = sizeof(sid);
        BOOL admin = FALSE;
        HANDLE mine = nullptr;
        if(!CreateWellKnownSid(WinBuiltinAdministratorsSid, nullptr, sid, &size) || !CheckTokenMembership(nullptr, sid, &admin) || !admin ||
           !OpenProcessToken(GetCurrentProcess(), TOKEN_DUPLICATE | TOKEN_QUERY | TOKEN_ASSIGN_PRIMARY | TOKEN_IMPERSONATE, &mine))
            return;
        SID_AND_ATTRIBUTES without {sid, 0};
        ok = CreateRestrictedToken(mine, DISABLE_MAX_PRIVILEGE, 1, &without, 0, nullptr, 0, nullptr, &token) && ImpersonateLoggedOnUser(token);
        CloseHandle(mine);
    }
    ~as_an_ordinary_account()
    {
        RevertToSelf();
        if(token)
            CloseHandle(token);
    }
};
#endif

void test_r_recording_access::test_recordings_in_another_accounts_folder()
{
#ifdef IS_WINDOWS
    // As after Windows was installed again: the folder is not this account's to change, and all it may do in it is what
    // every signed-in account may. The files it makes there are its own.
    RTF_ASSERT(_set_access(_root, "D:P(A;OICI;0x1301bf;;;AU)(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)", DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION));
    const auto dir = _open_folder("anothers");
    if(!_set_access(dir, "O:BA", OWNER_SECURITY_INFORMATION))   // an owner may always change the access
        RTF_SKIP("only an administrator can make the other account's folder");
    as_an_ordinary_account ordinary;
    if(!ordinary.ok)
        RTF_SKIP("only an administrator can make the other account's folder");
    for(const auto& f : CAMERA_FILES)
        _camera_file(dir / f);
    RTF_ASSERT(_who(dir) == others::by_default);
    RTF_ASSERT_EQUAL(_open_files(dir), CAMERA_FILES.size());
    RTF_ASSERT(r_file_access::make_private(dir.string()) == r_file_access::kept::refused);

    RTF_ASSERT_EQUAL(keep_recordings_private(dir.string()), string());
    RTF_ASSERT(_who(dir) == others::by_default);
    RTF_ASSERT_EQUAL(_open_files(dir), (size_t)0);

    // This account still has its files, and can make more, which the next look closes.
    _write(dir / "Garage.nts", "more");
    RTF_ASSERT(fs::file_size(dir / "Garage.nts") == 4);
    _write(dir / "Porch.nts");
    RTF_ASSERT(_who(dir / "Porch.nts") == others::by_default);
    RTF_ASSERT_EQUAL(keep_recordings_private(dir.string()), string());
    RTF_ASSERT(_who(dir / "Porch.nts") == others::none);
    _write(dir / "Porch.nts", "more");
    RTF_ASSERT(fs::file_size(dir / "Porch.nts") == 4);
    RTF_ASSERT(fs::remove(dir / "Porch.nts"));
#else
    RTF_SKIP("needs a second account");
#endif
}

void test_r_recording_access::test_an_account_this_computer_doesnt_know()
{
#ifdef IS_WINDOWS
    // As after Windows was installed again, when an administrator has let the new account in: what Revere gave the old
    // one is still there, on the folder, and the files take it from there.
    const string old = "S-1-5-21-1111111111-2222222222-3333333333-1001";
    RTF_ASSERT(_set_access(_dir, "D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FA;;;" + old + ")", DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION));
    RTF_ASSERT(_names(_dir, old) && _names(_dir / "Garage.nts", old));
    RTF_ASSERT(_who(_dir) == others::none);
    RTF_ASSERT_EQUAL(keep_recordings_private(_dir.string()), string());
    RTF_ASSERT(_names(_dir, old));
    RTF_ASSERT(_who(_dir) == others::none);
    RTF_ASSERT_EQUAL(_open_files(_dir), (size_t)0);

    // Beside what the drive gives everyone, it may be someone a person let in: left as it is.
    const auto shared = _open_folder("shared");
    _camera_file(shared / "Garage.nts");
    RTF_ASSERT(_set_access(shared, "D:(A;OICI;FA;;;" + old + ")", DACL_SECURITY_INFORMATION | UNPROTECTED_DACL_SECURITY_INFORMATION));
    RTF_ASSERT(_who(shared) == others::on_purpose);
    keep_recordings_private(shared.string());
    RTF_ASSERT(_names(shared, old));
    RTF_ASSERT(_who(shared / "Garage.nts") != others::none);
#else
    RTF_SKIP("on Windows an account's entry outlives it");
#endif
}

void test_r_recording_access::test_a_disk_that_keeps_no_permissions_is_said()
{
#ifdef __linux__
    // A file in /proc stands in for one on a FAT disk: this account's, open to all, and it takes no other permissions.
    const auto fat = _open_folder("fat");
    fs::create_symlink("/proc/self/comm", fat / "Garage.nts");
    RTF_ASSERT(r_file_access::make_private((fat / "Garage.nts").string()) == r_file_access::kept::not_by_the_disk);
    // Something else in the folder, so that it stays open.
    _camera_file(fat / "holiday.mp4");
    RTF_ASSERT(keep_recordings_private(fat.string()).find("the disk they are on can't keep files to one account") != string::npos);
#else
    RTF_SKIP("needs a disk without permissions");
#endif
}

void test_r_recording_access::test_nothing_is_said_when_nobody_else_can_get_there()
{
#ifdef IS_WINDOWS
    RTF_SKIP("Windows doesn't ask the folders above a file");
#else
    _camera_file(_dir / "holiday.mp4");
    chmod(_dir.c_str(), 0777);
    RTF_ASSERT(r_file_access::reachable(_dir.string()));
    RTF_ASSERT(r_file_access::ours(_dir.string()));
    if(geteuid() != 0)
        RTF_ASSERT(!r_file_access::ours("/"));
    chmod(_root.c_str(), 0700);
    RTF_ASSERT(!r_file_access::reachable(_dir.string()));
    RTF_ASSERT_EQUAL(keep_recordings_private(_dir.string()), string());
    // The folder's own bits don't count: they are judged apart.
    chmod(_root.c_str(), 0755);
    chmod(_dir.c_str(), 0700);
    RTF_ASSERT(r_file_access::reachable(_dir.string()));
#endif
}

void test_r_recording_access::test_whom_an_access_list_names()
{
    struct entry { uint16_t tag; uint16_t perm; uint32_t id; };
    auto names_others = [](const vector<entry>& entries) {
        vector<uint8_t> acl = {2, 0, 0, 0};
        for(const auto& e : entries)
            for(uint32_t v : {(uint32_t)e.tag | ((uint32_t)e.perm << 16), e.id})
                for(int i = 0; i < 4; ++i)
                    acl.push_back((uint8_t)(v >> (8 * i)));
        return r_file_access::acl_names_others(acl, {990, 1000});
    };
    const uint32_t none = 0xffffffff;
    const entry owner{0x01, 7, none}, group{0x04, 5, none}, mask{0x10, 7, none}, other{0x20, 5, none};
    // Revere's own user let into a person's folder, as the README has it: nobody else is named.
    RTF_ASSERT(!names_others({owner, {0x02, 7, 990}, group, mask, other}));
    RTF_ASSERT(!names_others({owner, {0x02, 7, 1000}, {0x02, 7, 0}, group, mask, other}));
    RTF_ASSERT(!names_others({owner, group, other}));
    RTF_ASSERT(names_others({owner, {0x02, 7, 990}, {0x02, 4, 1001}, group, mask, other}));
    RTF_ASSERT(names_others({owner, group, {0x08, 5, 44}, mask, other}));
    // Named, but allowed nothing: by its own entry, or by the mask.
    RTF_ASSERT(!names_others({owner, {0x02, 0, 1001}, group, mask, other}));
    RTF_ASSERT(!names_others({owner, {0x02, 7, 1001}, group, {0x10, 0, none}, other}));
    // Not one of these lists, or cut short.
    RTF_ASSERT(!r_file_access::acl_names_others({}, {}));
    RTF_ASSERT(!r_file_access::acl_names_others({1, 0, 0, 0, 2, 0, 7, 0, 1, 0, 0, 0}, {}));
    RTF_ASSERT(!r_file_access::acl_names_others({2, 0, 0, 0, 2, 0, 7, 0, 1}, {}));
}

void test_r_recording_access::test_a_copied_recording_is_private_from_the_start()
{
    // Moved to another disk beside other things: copied, and only the copy is made private, before it has any video.
    auto to = _open_folder("other_disk");
    _camera_file(to / "holiday.mp4");
    r_storage_op op;
    bool looked = false, copy_open = true;
    move_storage_files({{(_dir / "Garage.nts").string(), (to / "Garage.nts").string()}}, op, [&]() {
        looked = true;
        copy_open = _who(to / "Garage.nts") != others::none;
    }, [](const string&, const string&) { return false; });
    RTF_ASSERT(looked && !copy_open);
    RTF_ASSERT(_who(to / "holiday.mp4") == others::by_default);
}

void test_r_recording_access::test_which_folders_are_looked_after()
{
    r_disco::r_camera a, b, c;
    a.record_file_path.set_value("Garage.nts");
    a.motion_detection_file_path.set_value("Garage.mdb");
    b.record_file_path.set_value((_dir / "Porch.nts").string());
    b.motion_detection_file_path.set_value((_root / "motion" / "Porch.mdb").string());
    const auto top = (_root / "top").string();
    // Bare names are in the default folder, which counts with no camera in it too.
    RTF_ASSERT(recording_folders(top, {c}) == set<string>({(_root / "top" / "video").string()}));
    RTF_ASSERT(recording_folders(top, {a, b, c}) == set<string>({(_root / "top" / "video").string(), _dir.string(), (_root / "motion").string()}));
    // One that isn't there says nothing.
    RTF_ASSERT_EQUAL(keep_recordings_private((_root / "motion").string()), string());
    RTF_ASSERT_EQUAL(keep_recordings_private(string()), string());
}
