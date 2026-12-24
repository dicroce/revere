#include "r_utils/r_file_access.h"
#include <algorithm>
#include <filesystem>
#include <system_error>
#ifdef IS_WINDOWS
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#else
#include <cerrno>
#include <grp.h>
#include <pwd.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/xattr.h>
#endif
#ifdef __APPLE__
#include <sys/acl.h>
#include <sys/mount.h>
#include <sys/param.h>
#endif
#endif

using namespace r_utils;
using namespace std;

bool r_file_access::acl_names_others(const vector<uint8_t>& acl, const vector<uint32_t>& ours)
{
    // A 4-byte version, 2, then 8 bytes an entry: what it is, what it allows, and whom (little-endian).
    constexpr uint16_t ACL_USER = 0x02, ACL_GROUP = 0x08, ACL_MASK = 0x10;
    auto u16 = [&](size_t at) { return (uint16_t)(acl[at] | (acl[at + 1] << 8)); };
    auto u32 = [&](size_t at) { return (uint32_t)u16(at) | ((uint32_t)u16(at + 2) << 16); };
    if(acl.size() < 4 || u32(0) != 2)
        return false;
    uint16_t mask = 7;
    for(size_t at = 4; at + 8 <= acl.size(); at += 8)
        if(u16(at) == ACL_MASK)
            mask = u16(at + 2);
    for(size_t at = 4; at + 8 <= acl.size(); at += 8)
    {
        const auto tag = u16(at);
        const auto id = u32(at + 4);
        if((u16(at + 2) & mask & 7) == 0 || id == 0)
            continue;
        if(tag == ACL_GROUP || (tag == ACL_USER && std::find(ours.begin(), ours.end(), id) == ours.end()))
            return true;
    }
    return false;
}

#ifdef IS_WINDOWS

namespace
{
struct local_free { void operator()(void* p) const { if(p) LocalFree(p); } };
using local_ptr = unique_ptr<void, local_free>;

vector<uint8_t> _well_known(WELL_KNOWN_SID_TYPE type)
{
    DWORD size = SECURITY_MAX_SID_SIZE;
    vector<uint8_t> sid(size);
    if(!CreateWellKnownSid(type, nullptr, sid.data(), &size))
        return {};
    sid.resize(size);
    return sid;
}

// The account this program runs as.
vector<uint8_t> _me()
{
    HANDLE token = nullptr;
    if(!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token))
        return {};
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    vector<uint8_t> info(size);
    const bool ok = size > 0 && GetTokenInformation(token, TokenUser, info.data(), size, &size);
    CloseHandle(token);
    if(!ok)
        return {};
    auto sid = reinterpret_cast<TOKEN_USER*>(info.data())->User.Sid;
    auto bytes = reinterpret_cast<uint8_t*>(sid);
    return vector<uint8_t>(bytes, bytes + GetLengthSid(sid));
}

bool _is_root(const wstring& path)
{
    auto p = filesystem::path(path);
    return p.has_root_path() && p.relative_path().empty();
}

// Whether this computer can't name the account: it is gone, as after Windows was installed again, or it is one of a work
// network that is away. That can take seconds to find out, so the answer is kept, and asked for again after an hour.
bool _unknown(PSID sid)
{
    using clock = chrono::steady_clock;
    static mutex lock;
    static map<vector<uint8_t>, pair<bool, clock::time_point>> asked;
    auto bytes = reinterpret_cast<uint8_t*>(sid);
    const vector<uint8_t> key(bytes, bytes + GetLengthSid(sid));
    lock_guard<mutex> g(lock);
    auto found = asked.find(key);
    if(found != asked.end() && (!found->second.first || clock::now() - found->second.second < chrono::hours(1)))
        return found->second.first;
    wchar_t name[256], domain[256];
    DWORD name_size = 256, domain_size = 256;
    SID_NAME_USE use;
    const bool unknown = !LookupAccountSidW(nullptr, sid, name, &name_size, domain, &domain_size, &use) && GetLastError() == ERROR_NONE_MAPPED;
    asked[key] = {unknown, clock::now()};
    return unknown;
}

wstring _volume(const wstring& path)
{
    vector<wchar_t> root(MAX_PATH + 1);
    return GetVolumePathNameW(path.c_str(), root.data(), (DWORD)root.size()) ? wstring(root.data()) : wstring();
}
}

r_file_access::others r_file_access::who_else(const string& path)
{
    auto wide = filesystem::u8path(path).wstring();
    PACL acl = nullptr;
    PSECURITY_DESCRIPTOR descriptor = nullptr;
    if(GetNamedSecurityInfoW(wide.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &acl, nullptr, &descriptor) != ERROR_SUCCESS)
        return others::none;
    local_ptr held(descriptor);
    // No list at all, as on a disk that keeps none: everyone may do anything.
    if(!acl)
        return others::by_default;

    vector<vector<uint8_t>> ours{_me()};
    for(auto type : {WinLocalSystemSid, WinBuiltinAdministratorsSid, WinCreatorOwnerSid, WinCreatorOwnerRightsSid})
        ours.push_back(_well_known(type));
    PSID installer = nullptr;
    if(ConvertStringSidToSidW(L"S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464", &installer))
    {
        auto bytes = reinterpret_cast<uint8_t*>(installer);
        ours.emplace_back(bytes, bytes + GetLengthSid(installer));
        LocalFree(installer);
    }

    // A drive's own list is the one it came with, though nothing hands it down.
    const bool root = _is_root(wide);
    auto found = others::none;
    bool unknown = false;
    for(DWORD i = 0; i < acl->AceCount; ++i)
    {
        void* entry = nullptr;
        if(!GetAce(acl, i, &entry))
            continue;
        auto header = reinterpret_cast<ACE_HEADER*>(entry);
        if(header->AceType != ACCESS_ALLOWED_ACE_TYPE)
            continue;
        PSID sid = &reinterpret_cast<ACCESS_ALLOWED_ACE*>(entry)->SidStart;
        if(std::any_of(ours.begin(), ours.end(), [&](vector<uint8_t>& o) { return !o.empty() && EqualSid(o.data(), sid); }))
            continue;
        if((header->AceFlags & INHERITED_ACE) == 0 && !root)
        {
            if(!_unknown(sid))
                return others::on_purpose;
            unknown = true;
            continue;
        }
        found = others::by_default;
    }
    // An account that isn't known opens nothing here. But it may be back, so its own entry is never taken off.
    return unknown && found == others::by_default ? others::on_purpose : found;
}

r_file_access::kept r_file_access::make_private(const string& path)
{
    auto wide = filesystem::u8path(path).wstring();
    DWORD flags = 0;
    auto volume = _volume(wide);
    if(!volume.empty() && GetVolumeInformationW(volume.c_str(), nullptr, 0, nullptr, nullptr, &flags, nullptr, 0) && (flags & FILE_PERSISTENT_ACLS) == 0)
        return kept::not_by_the_disk;

    vector<vector<uint8_t>> sids{_me(), _well_known(WinLocalSystemSid), _well_known(WinBuiltinAdministratorsSid)};
    const auto attributes = GetFileAttributesW(wide.c_str());
    if(attributes == INVALID_FILE_ATTRIBUTES || std::any_of(sids.begin(), sids.end(), [](const vector<uint8_t>& s) { return s.empty(); }))
        return kept::refused;
    const bool folder = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

    vector<EXPLICIT_ACCESSW> entries(sids.size());
    for(size_t i = 0; i < sids.size(); ++i)
    {
        entries[i] = {};
        entries[i].grfAccessPermissions = FILE_ALL_ACCESS;
        entries[i].grfAccessMode = SET_ACCESS;
        entries[i].grfInheritance = folder ? SUB_CONTAINERS_AND_OBJECTS_INHERIT : NO_INHERITANCE;
        entries[i].Trustee.TrusteeForm = TRUSTEE_IS_SID;
        entries[i].Trustee.TrusteeType = TRUSTEE_IS_UNKNOWN;
        entries[i].Trustee.ptstrName = reinterpret_cast<LPWSTR>(sids[i].data());
    }
    PACL acl = nullptr;
    if(SetEntriesInAclW((ULONG)entries.size(), entries.data(), nullptr, &acl) != ERROR_SUCCESS)
        return kept::refused;
    local_ptr held(acl);
    // Protected: nothing is handed down to it from the folder above any more.
    return SetNamedSecurityInfoW(wide.data(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                                 nullptr, nullptr, acl, nullptr) == ERROR_SUCCESS ? kept::yes : kept::refused;
}

// Windows doesn't ask the folders above a file, unless a policy says so.
bool r_file_access::reachable(const string&) { return true; }

bool r_file_access::ours(const string&) { return true; }

// Deleting takes the right to delete that file, or full control of its folder: the ordinary shared access hasn't that.
bool r_file_access::anyone_deletes_in(const string&) { return false; }

bool r_file_access::on_a_network_drive(const string& path)
{
    auto volume = _volume(filesystem::u8path(path).wstring());
    return !volume.empty() && GetDriveTypeW(volume.c_str()) == DRIVE_REMOTE;
}

#else

static string _user_name(uid_t uid)
{
    auto p = getpwuid(uid);
    return p && p->pw_name ? p->pw_name : string();
}

// Whether the group is only its file's owner's, or this account's: named after the user, as Linux makes one for each,
// so anyone else in it was added on purpose. Root's counts too.
static bool _a_users_own_group(gid_t gid, uid_t owner)
{
    if(gid == 0)
        return true;
    auto g = getgrgid(gid);
    const string name = g && g->gr_name ? g->gr_name : string();
    return !name.empty() && (name == _user_name(owner) || name == _user_name(geteuid()));
}

// The group files get when nobody chose one: "staff" on macOS and "users" on some Linux systems, which hold everyone.
static bool _the_owners_first_group(gid_t gid, uid_t owner)
{
    auto p = getpwuid(owner);
    return p && p->pw_gid == gid;
}

static bool _acl_shares(const string& path, uid_t owner)
{
#if defined(__linux__)
    vector<uint8_t> acl(4096);
    auto n = getxattr(path.c_str(), "system.posix_acl_access", acl.data(), acl.size());
    if(n <= 0)
        return false;
    acl.resize((size_t)n);
    return r_file_access::acl_names_others(acl, {(uint32_t)geteuid(), (uint32_t)owner});
#elif defined(__APPLE__)
    (void)owner;
    auto acl = acl_get_file(path.c_str(), ACL_TYPE_EXTENDED);
    if(!acl)
        return false;
    bool allows = false;
    acl_entry_t entry;
    for(int which = ACL_FIRST_ENTRY; !allows && acl_get_entry(acl, which, &entry) == 0; which = ACL_NEXT_ENTRY)
    {
        acl_tag_t tag;
        allows = acl_get_tag_type(entry, &tag) == 0 && tag == ACL_EXTENDED_ALLOW;
    }
    acl_free(acl);
    return allows;
#else
    (void)path; (void)owner;
    return false;
#endif
}

// An external disk on a Mac usually ignores who owns a file: every account counts as the owner of all of it.
static bool _owners_ignored(const string& path)
{
#ifdef __APPLE__
    struct statfs fs;
    return statfs(path.c_str(), &fs) == 0 && (fs.f_flags & MNT_IGNORE_OWNERSHIP) != 0;
#else
    (void)path;
    return false;
#endif
}

r_file_access::others r_file_access::who_else(const string& path)
{
    struct stat st;
    if(::stat(path.c_str(), &st) != 0)
        return others::none;
    if(_acl_shares(path, st.st_uid))
        return others::on_purpose;
    // With an access list the group's bits are the most it allows anyone, not the group's own.
    const bool group = (st.st_mode & S_IRWXG) != 0 && !_a_users_own_group(st.st_gid, st.st_uid);
    if(group && !_the_owners_first_group(st.st_gid, st.st_uid))
        return others::on_purpose;
    return (group || (st.st_mode & S_IRWXO) != 0 || _owners_ignored(path)) ? others::by_default : others::none;
}

r_file_access::kept r_file_access::make_private(const string& path)
{
    struct stat st;
    if(::stat(path.c_str(), &st) != 0)
        return kept::refused;
    // A link one account made to another's file isn't followed.
    struct stat link;
    if(::lstat(path.c_str(), &link) != 0 || (S_ISLNK(link.st_mode) && link.st_uid != st.st_uid))
        return kept::refused;
    if(_owners_ignored(path))
        return kept::not_by_the_disk;
    const mode_t take = S_IRWXO | (_a_users_own_group(st.st_gid, st.st_uid) ? 0 : S_IRWXG);
    if((st.st_mode & take) == 0)
        return kept::yes;
    const int failed = ::chmod(path.c_str(), st.st_mode & 07777 & ~take) != 0 ? errno : 0;
    // FAT and exFAT refuse a mode they can't keep, or say yes and keep none.
    struct stat now;
    if(::stat(path.c_str(), &now) == 0 && (now.st_mode & take) == 0)
        return kept::yes;
    const bool ours = st.st_uid == geteuid() || geteuid() == 0;
    return (failed && !ours) || failed == EROFS ? kept::refused : kept::not_by_the_disk;
}

bool r_file_access::reachable(const string& path)
{
    error_code ec;
    auto p = filesystem::weakly_canonical(path, ec);
    if(ec)
        return true;
    for(p = p.parent_path(); ; p = p.parent_path())
    {
        struct stat st;
        if(::stat(p.c_str(), &st) == 0 && (st.st_mode & S_IXOTH) == 0)
            return false;
        if(p == p.parent_path())
            return true;
    }
}

bool r_file_access::ours(const string& path)
{
    struct stat st;
    return ::stat(path.c_str(), &st) == 0 && st.st_uid == geteuid();
}

bool r_file_access::anyone_deletes_in(const string& dir)
{
    struct stat st;
    return ::stat(dir.c_str(), &st) == 0 && (st.st_mode & (S_IWOTH | S_IXOTH)) == (S_IWOTH | S_IXOTH) && (st.st_mode & S_ISVTX) == 0;
}

bool r_file_access::on_a_network_drive(const string&) { return false; }

#endif
