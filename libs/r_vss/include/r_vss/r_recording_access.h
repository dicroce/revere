#ifndef __r_vss_r_recording_access_h
#define __r_vss_r_recording_access_h

#include "r_disco/r_camera.h"
#include "r_utils/r_macro.h"
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace r_vss
{

// Recordings are for the account Revere runs as (r_utils/r_file_access.h), wherever a person keeps them.

// Takes the access other accounts have by default away from the recordings in dir: from the folder itself when there is
// nothing in it but recordings, and from each recording file. Everything else in the folder is left alone, and so is a
// folder someone shared on purpose, or one on a network drive.
// Returns what a person should know, "" when the recordings are only this account's: other accounts can still open
// them, or delete them, and why.
R_API std::string keep_recordings_private(const std::string& dir);

// The same for one file just made in such a folder, before anything is written to it.
R_API void keep_new_recording_private(const std::string& path);

// The folder a camera's file is in: its record or motion path, as the camera has it.
R_API std::string recording_folder(const std::string& top_dir, const std::string& file_path);

// The folders the cameras' recordings are in, the default one included.
R_API std::set<std::string> recording_folders(const std::string& top_dir, const std::vector<r_disco::r_camera>& cameras);

// Keeps the folders so, and what was found for each, for the pages that show where a camera records.
class r_recording_access
{
public:
    R_API void tend(const std::set<std::string>& dirs);
    // What keep_recordings_private() last said of the folder.
    R_API std::string note(const std::string& dir) const;

private:
    mutable std::mutex _lock;
    std::map<std::string, std::string> _notes;
};

}

#endif
