#ifndef __r_vss_r_storage_folder_h
#define __r_vss_r_storage_folder_h

#include "r_utils/r_macro.h"
#include <string>

namespace r_vss
{

// What stops Revere keeping a camera's recordings in dir (the folder someone names to move them to), in words for the
// person who typed it; empty when nothing does. dir has to be the full path of a folder Revere can make files in,
// which this finds out by making one there and removing it. A path with no folder at it, a file, and a folder Revere
// may not write in all get the same answer, so the answer doesn't tell which paths exist on the machine.
//
// homes_hidden says Revere can't see into home folders (homes_hidden()): then a path in one that it can't use gets a
// line more, saying why and where to look instead. It goes by the path typed alone, so it tells nothing more.
R_API std::string storage_folder_problem(const std::string& dir, bool homes_hidden = false);

// Whether dir is in a home folder: /home, /root or /run/user, or one of them.
R_API bool in_a_home_folder(const std::string& dir);

// Whether Revere runs as a systemd service (INVOCATION_ID is set) that can't see into home folders: its /home is empty
// or can't be read, as the service's ProtectHome=yes leaves it.
R_API bool homes_hidden();

}

#endif
