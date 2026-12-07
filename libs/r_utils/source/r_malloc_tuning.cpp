#include "r_utils/r_malloc_tuning.h"
#include <cerrno>
#include <climits>
#include <cstdlib>
#include <cstring>
#ifdef __GLIBC__
#include <malloc.h>
#endif

using namespace std;

int r_utils::r_malloc_tuning::choose_mmap_threshold(const char* own, const char* glibc_var, const char* tunables)
{
    if(own && *own)
    {
        char* end = nullptr;
        errno = 0;
        long long bytes = strtoll(own, &end, 10);
        if(errno == 0 && *end == '\0' && (bytes == 0 || bytes >= MIN_MMAP_THRESHOLD) && bytes <= INT_MAX)
            return static_cast<int>(bytes);
        return DEFAULT_MMAP_THRESHOLD;
    }
    if((glibc_var && *glibc_var) || (tunables && strstr(tunables, "glibc.malloc.mmap_threshold=")))
        return 0;
    return DEFAULT_MMAP_THRESHOLD;
}

string r_utils::r_malloc_tuning::apply()
{
#ifdef __GLIBC__
    const int bytes = choose_mmap_threshold(getenv("REVERE_MALLOC_MMAP_THRESHOLD"),
                                            getenv("MALLOC_MMAP_THRESHOLD_"),
                                            getenv("GLIBC_TUNABLES"));
    if(bytes == 0)
        return "malloc: mmap threshold left to glibc or the environment";
    if(mallopt(M_MMAP_THRESHOLD, bytes) != 1)
        return "malloc: could not set the mmap threshold to " + to_string(bytes) + " bytes";
    return "malloc: mmap threshold fixed at " + to_string(bytes) + " bytes";
#else
    return string();
#endif
}
