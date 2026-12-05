
#include "r_vss/r_build_info.h"

using namespace std;

// Defined in the revere_build_info.cpp generated on every build (build_info.cmake).
namespace r_vss { namespace build_stamp {
extern const char* const time_utc;
extern const bool dirty;
extern const char* const version;
extern const char* const describe;
extern const char* const revision;
extern const long long build_number;
} }

string r_vss::revere_release_version()
{
    return build_stamp::version;
}

string r_vss::revere_version()
{
    string v = build_stamp::version;
    return build_stamp::dirty ? v + "-dirty" : v;
}

int64_t r_vss::revere_build_number()
{
    return (int64_t)build_stamp::build_number;
}

string r_vss::revere_build_time()
{
    return build_stamp::time_utc;
}

string r_vss::revere_git_revision()
{
    return build_stamp::revision;
}

string r_vss::revere_git_describe()
{
    return build_stamp::describe;
}

string r_vss::revere_build_type()
{
    return R_BUILD_TYPE;
}

string r_vss::revere_build_summary()
{
    return "Revere " + revere_version() + " (build " + to_string(revere_build_number()) + ")" +
           " \xC2\xB7 built " + revere_build_time() + " \xC2\xB7 " + revere_git_revision() +
           " \xC2\xB7 " + revere_build_type();
}
