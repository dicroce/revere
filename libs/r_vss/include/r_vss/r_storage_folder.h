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
R_API std::string storage_folder_problem(const std::string& dir);

}

#endif
