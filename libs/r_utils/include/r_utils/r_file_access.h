#ifndef __r_utils_r_file_access_h
#define __r_utils_r_file_access_h

#include "r_utils/r_macro.h"
#include <cstdint>
#include <string>
#include <vector>

namespace r_utils
{

// Which other accounts on this computer may use a file or folder, and keeping one to the account this program runs as.
// "Other" leaves out those who can use every file anyway: root; on Windows, SYSTEM and Administrators.
namespace r_file_access
{

enum class others
{
    none,
    by_default,  // the ordinary permissions of a new file there: the umask's, or on Windows those its folder or drive hands down
    on_purpose   // someone gave them access: another group, an access list entry, or on Windows an entry of its own
};

// Who else may use what is at path; none when it can't be told, as when nothing is there. On a folder's own
// permissions only: see reachable().
R_API others who_else(const std::string& path);

enum class kept
{
    yes,
    not_by_the_disk,  // FAT, exFAT, some network shares: it doesn't keep who may use a file
    refused           // this account may not change it: it's another account's, say
};

// Takes away the access other accounts have by default to the file or folder at path. On Linux and macOS the owner's
// own bits stay, and so do those of a group that is only the owner's. On Windows the account this runs as, SYSTEM and
// Administrators get full access, set in one step, so an account that only had access through everyone's keeps it; a
// folder hands that down to what's in it.
R_API kept make_private(const std::string& path);

// Whether other accounts can get as far as path: on Linux and macOS, every folder above it lets them through.
R_API bool reachable(const std::string& path);

// Whether path belongs to the account this program runs as (always, on Windows: its lists name who may use a file).
R_API bool ours(const std::string& path);

// Whether any account may delete what others made in the folder dir, whatever the files' own permissions.
R_API bool anyone_deletes_in(const std::string& dir);

// Whether path is on another computer's drive, whose own settings say who may use it (Windows only; a share mounted on
// Linux or macOS shows its permissions as any disk does).
R_API bool on_a_network_drive(const std::string& path);

// Whether an access list as Linux keeps it (the system.posix_acl_access attribute) gives anything to a user or group
// it names, other than root and the users in `ours`.
R_API bool acl_names_others(const std::vector<uint8_t>& acl, const std::vector<uint32_t>& ours);

}

}

#endif
