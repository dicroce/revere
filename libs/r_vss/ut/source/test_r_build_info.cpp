
#include "test_r_build_info.h"
#include "r_vss/r_build_info.h"
#include <cctype>
#include <cstdio>
#include <filesystem>
#include <regex>
#include <string>

using namespace r_vss;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_build_info);

#ifdef _WIN32
#define popen _popen
#define pclose _pclose
#endif

namespace
{
// git's answer in the source tree, its last newline cut; "" when there's no git or it fails.
string git(const string& args)
{
    string exe = REVERE_GIT_EXECUTABLE;
    if (exe.empty())
        return string();
    string cmd = "\"" + exe + "\" -C \"" + string(REVERE_SOURCE_DIR) + "\" " + args;
#ifdef _WIN32
    // _popen runs cmd /c, which takes off the first and last quote of a command with more than two: one more pair
    // around the whole of it keeps the quoted paths whole.
    cmd = "\"" + cmd + "\"";
#endif
    FILE* p = popen(cmd.c_str(), "r");
    if (!p)
        return string();
    string out;
    char buf[256];
    while (fgets(buf, sizeof(buf), p))
        out += buf;
    if (pclose(p) != 0)
        return string();
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r'))
        out.pop_back();
    return out;
}
}

void test_r_build_info::test_version_and_build_number()
{
    // Stamped on every build, so it's what git says of the tree now (as long as nothing was committed since the
    // build): the describe without its leading v, "-dirty" added for uncommitted changes.
    auto v = revere_version();
    auto release = revere_release_version();
    RTF_ASSERT(v == release || v == release + "-dirty");
    // A repo checkout with git known: git has to answer, so a command that fails (quoting, a moved git) fails the
    // test rather than skipping the checks. A source tree without .git (an archive), or no git: only the shapes.
    const bool checkout = string(REVERE_GIT_EXECUTABLE) != "" && filesystem::exists(filesystem::path(REVERE_SOURCE_DIR) / ".git");
    auto revision = git("rev-parse --short HEAD");
    if (!checkout)
    {
        RTF_ASSERT(!release.empty() && revere_build_number() >= 0 && !revere_git_revision().empty());
        return;
    }
    RTF_ASSERT(!revision.empty());
    RTF_ASSERT(revere_git_revision() == revision);
    RTF_ASSERT(revere_build_number() == stoll(git("rev-list --count HEAD")));
    auto describe = git("describe --tags --match \"v[0-9]*\" --always");
    RTF_ASSERT(revere_git_describe() == describe);
    auto want = describe.size() > 1 && describe[0] == 'v' && isdigit((unsigned char)describe[1]) ? describe.substr(1) : describe;
    RTF_ASSERT(release == want);
}

void test_r_build_info::test_build_time_is_utc()
{
    RTF_ASSERT(regex_match(revere_build_time(), regex(R"(\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}Z)")));
}

void test_r_build_info::test_summary()
{
    auto s = revere_build_summary();
    RTF_ASSERT(s.find("Revere " + revere_version() + " (build " + to_string(revere_build_number()) + ")") == 0);
    RTF_ASSERT(s.find(revere_build_time()) != string::npos);
    RTF_ASSERT(s.find(revere_git_revision()) != string::npos);
    // Built by the same CMake run as r_vss, so the configurations match.
    RTF_ASSERT(revere_build_type() == REVERE_UT_BUILD_TYPE);
    RTF_ASSERT(s.size() > revere_build_type().size() &&
               s.compare(s.size() - revere_build_type().size(), string::npos, revere_build_type()) == 0);
}
