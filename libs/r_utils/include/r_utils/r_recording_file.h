#ifndef r_utils_r_recording_file_h
#define r_utils_r_recording_file_h

#include <string>

namespace r_utils
{

// The file a recording named by `path` is really kept in: ".nts" in the place of what comes after the path's last dot, or at
// its end when there is no dot. "front.nts" is itself, and "front" is "front.nts". The last dot can be one in a folder's name,
// though: "/home/ann/.local/video/front" is "/home/ann/.nts".
//
// Cameras were added with such names, and their recordings are where this says, so it must not change. New names end in .nts
// (r_vss::typed_recording_name). To ask whether a recording is there, or whether two are one, ask about this file.
inline std::string recording_file(const std::string& path)
{
    return path.substr(0, path.find_last_of('.')) + ".nts";
}

}

#endif
