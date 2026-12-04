#ifndef r_utils_r_malloc_tuning_h
#define r_utils_r_malloc_tuning_h

#include "r_utils/r_macro.h"
#include <string>

namespace r_utils
{

namespace r_malloc_tuning
{

// glibc raises its mmap threshold to the size of the large blocks a process frees, so later pictures and recording
// reads come from its per-thread arenas, which keep that memory after it is freed: a recorder serving recorded video
// grew by hundreds of MB that were free but still resident. A fixed threshold sends large blocks to mmap, which
// returns them to the system when freed.
constexpr int DEFAULT_MMAP_THRESHOLD = 128 * 1024;
// A smaller size would send almost every allocation to mmap.
constexpr int MIN_MMAP_THRESHOLD = 4096;

// The threshold to set, or 0 to leave the allocator as it is.
//  - own: REVERE_MALLOC_MMAP_THRESHOLD. Unset or empty is the default, "0" turns this off, a number of bytes from
//    MIN_MMAP_THRESHOLD up is used. Anything else is the default.
//  - glibc_var, tunables: MALLOC_MMAP_THRESHOLD_ and GLIBC_TUNABLES. Whoever set glibc's threshold there keeps it.
// Any argument may be null.
R_API int choose_mmap_threshold(const char* own, const char* glibc_var, const char* tunables);

// Applies the choice from the environment to this process: call it first thing, before large allocations. The line
// to log; empty where the C library isn't glibc.
R_API std::string apply();

}

}

#endif
