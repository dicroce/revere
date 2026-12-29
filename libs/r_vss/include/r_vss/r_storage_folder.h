#ifndef __r_vss_r_storage_folder_h
#define __r_vss_r_storage_folder_h

#include "r_utils/r_macro.h"
#include <string>

namespace r_vss
{

// What stops Revere keeping a camera's recordings in dir (the folder someone names to move them to), in words for the
// person who typed it; empty when nothing does. dir has to be the full path of a folder Revere can make files in,
// which this finds out by making one there and removing it. A path with no folder at it, a file, and a folder Revere
// may not write in all get the same answer, so the answer doesn't tell which paths exist on the machine. A folder in
// /tmp or /var/tmp (or macOS's /private/tmp and /private/var/tmp they link to) is refused by its path: what's kept
// there is deleted (at a restart, and a service's own /tmp when it stops).
//
// When Revere runs as a service (how_revere_sees_homes()), a path in a home folder, or on a disk the desktop mounted for
// a person, that it can't use gets a line more, saying why and what to do. It goes by the path typed and how Revere runs, so it tells nothing more.
enum class service_homes
{
    not_a_service,
    hidden,    // a service installed with home folders hidden from it (ProtectHome=yes, by an older Revere)
    visible    // a service that sees them, running as a user of its own
};
R_API std::string storage_folder_problem(const std::string& dir, service_homes homes = service_homes::not_a_service);

// What stops Revere keeping recordings in dir because of its name, or "": nanots names a recording's index after the first
// ".nts" in its path, which has to be the one at the end of the recording's own name. Part of the above, and asked again
// wherever recordings are made or moved.
R_API std::string folder_name_problem(const std::string& dir);

// The folder a person picked in the desktop app, to ask the above about: the folder picker gives the top of a Windows drive
// as "E:", which to Windows is no full path but wherever Revere last was on that drive.
R_API std::string picked_folder(const std::string& dir);

// Whether dir is in a home folder: /home, /root or /run/user, or one of them.
R_API bool in_a_home_folder(const std::string& dir);

// For dir on a disk the desktop mounted for a person (/media/<user>/<disk>/... or /run/media/<user>/<disk>/..., where
// <user> is a user of this machine), the person's folder that the disk is in (/media/<user>), which the desktop lets
// only that person through; "" otherwise (and on Windows).
R_API std::string desktop_mounts_folder(const std::string& dir);

// Whether /proc/self/cgroup's text puts the process in the system service --install-service makes (revere.service).
// A desktop Revere started by a user service (a compositor, say) has INVOCATION_ID too, but not this cgroup.
R_API bool cgroup_is_revere_service(const std::string& proc_self_cgroup);

// How Revere sees home folders: not_a_service unless it runs as revere.service (cgroup_is_revere_service()); then
// hidden when its /home is empty or can't be read, as ProtectHome=yes leaves it, and visible otherwise.
R_API service_homes how_revere_sees_homes();

}

#endif
