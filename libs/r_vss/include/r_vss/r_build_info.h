
#ifndef _r_vss_r_build_info_h
#define _r_vss_r_build_info_h

#include "r_utils/r_macro.h"
#include <cstdint>
#include <string>

namespace r_vss
{

// Which build of Revere this is, for the About box, the local API (/version,
// /cameras) and support. All of it is stamped on every build
// (libs/r_vss/build_info.cmake), so an incremental build after a pull, commit or
// new tag reports the source it built, with no CMake configure needed.

// git describe without the leading v ("0.0.31", "0.0.31-4-gabc1234"), with
// "-dirty" appended when the tree had uncommitted changes at build time.
R_API std::string revere_version();
// The same without "-dirty": the release it is or follows, for matching
// downloads to it (a Revere Cloud plugin for this version).
R_API std::string revere_release_version();

// Commits up to the built revision (git rev-list --count HEAD); 0 if unknown.
R_API int64_t revere_build_number();

// When this build was made, ISO 8601 UTC ("2026-10-15T20:01:02Z").
R_API std::string revere_build_time();

// Short git hash of the built revision, or "unknown".
R_API std::string revere_git_revision();
// git describe as it is, with its leading v ("v0.0.31-4-gabc1234"), or "unknown".
R_API std::string revere_git_describe();

// The CMake configuration this was compiled as: "Release", "Debug", ...
R_API std::string revere_build_type();

// One line for support: "Revere 0.0.31 (build 273) · built 2026-10-15T20:01:02Z · abc1234 · Release".
R_API std::string revere_build_summary();

}

#endif
