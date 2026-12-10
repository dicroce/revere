#include "test_r_agent_token.h"
#include "r_vss/r_agent_token.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#ifndef IS_WINDOWS
#include <unistd.h>
#endif

using namespace r_vss;
using namespace r_utils;
using namespace std;
namespace fs = std::filesystem;

REGISTER_TEST_FIXTURE(test_r_agent_token);

static fs::path _root;

// The token "agent-secret", and its SHA-256 as the agent writes it.
static const string TOKEN = "agent-secret";
static const string HASH = "cc000e626ba67bed4834794d42288b228f012823877440d2bc5a3787cc6ffce9";

void test_r_agent_token::setup()
{
    _root = fs::temp_directory_path() / ("r_agent_token_ut_" + to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::remove_all(_root);
    fs::create_directories(_root);
}

void test_r_agent_token::teardown()
{
    std::error_code ec;
    fs::permissions(_root / "locked", fs::perms::owner_read | fs::perms::owner_write, ec);
    fs::permissions(_root / "sealed", fs::perms::owner_all, ec);
    fs::remove_all(_root, ec);
}

static string _write(const string& name, const string& contents)
{
    auto p = (_root / name).string();
    ofstream f(p, ios::out | ios::binary);
    f << contents;
    return p;
}

static r_nullable<string> _n(const string& v) { r_nullable<string> n; n.set_value(v); return n; }

// The hash, and that the file wasn't taken for an unusable one.
static string _read_fine(const string& path)
{
    string problem = "unset";
    auto h = read_agent_token_hash(path, &problem);
    return problem.empty() ? h : "problem: " + problem;
}

// No hash, for a file that's there and can't be used: why, which is also logged.
static bool _unusable(const string& path)
{
    string problem;
    return read_agent_token_hash(path, &problem).empty() && !problem.empty();
}

void test_r_agent_token::test_the_hash_file_is_read()
{
    const string h(64, 'c');
    RTF_ASSERT(_read_fine(_write("fine", h + "\n")) == h);
    RTF_ASSERT(read_agent_token_hash(_write("plain", h)) == h);
    RTF_ASSERT(read_agent_token_hash(_write("line", h + "\n")) == h);
    RTF_ASSERT(read_agent_token_hash(_write("crlf", "  " + h + "\r\n")) == h);
    // Upper case is read as lower, as the hash of a token is compared.
    RTF_ASSERT(read_agent_token_hash(_write("upper", string(64, 'C'))) == h);
}

void test_r_agent_token::test_a_hash_file_that_cant_be_used_is_none()
{
    // Not there: nothing set up, and nothing wrong.
    string problem = "unset";
    RTF_ASSERT(read_agent_token_hash((_root / "not-there").string(), &problem).empty());
    RTF_ASSERT(problem.empty());

    // There, and not usable: none too, and said why.
    RTF_ASSERT(_unusable(_write("empty", "")));
    RTF_ASSERT(_unusable(_write("blank", " \n")));
    RTF_ASSERT(_unusable(_write("short", string(63, 'c'))));
    RTF_ASSERT(_unusable(_write("long", string(65, 'c'))));
    RTF_ASSERT(_unusable(_write("not-hex", string(63, 'c') + "g")));
    RTF_ASSERT(_unusable(_write("two", string(64, 'c') + "\n" + string(64, 'd'))));
    RTF_ASSERT(_unusable(_write("big", string(64, 'c') + string(1000, ' '))));
    RTF_ASSERT(_unusable(_root.string()));
#ifndef IS_WINDOWS
    // One the recorder can't read (root reads it anyway: skip).
    if(geteuid() != 0)
    {
        auto locked = _write("locked", string(64, 'c'));
        fs::permissions(locked, fs::perms::none);
        RTF_ASSERT(_unusable(locked));

        // In a folder the recorder may not search (root's 0700 folder, say): unusable, not "not there".
        fs::create_directories(_root / "sealed");
        auto sealed = _write("sealed/hash", string(64, 'c'));
        fs::permissions(_root / "sealed", fs::perms::none);
        RTF_ASSERT(_unusable(sealed));
    }
#endif
}

void test_r_agent_token::test_the_token_is_checked_against_the_hash()
{
    RTF_ASSERT(check_agent_token(_n(TOKEN), HASH) == agent_token::matches);
    RTF_ASSERT(check_agent_token(_n(TOKEN + " "), HASH) == agent_token::wrong);
    RTF_ASSERT(check_agent_token(_n("Agent-secret"), HASH) == agent_token::wrong);
    // The hash itself sent as the token is not the token.
    RTF_ASSERT(check_agent_token(_n(HASH), HASH) == agent_token::wrong);
    RTF_ASSERT(check_agent_token(r_nullable<string>(), HASH) == agent_token::not_sent);
    RTF_ASSERT(check_agent_token(_n(""), HASH) == agent_token::not_sent);
    // No hash: nothing is set up, whatever is sent.
    RTF_ASSERT(check_agent_token(_n(TOKEN), "") == agent_token::not_set_up);
    RTF_ASSERT(check_agent_token(r_nullable<string>(), "") == agent_token::not_set_up);

    // Read from a file as the agent writes it.
    RTF_ASSERT(check_agent_token(_n(TOKEN), read_agent_token_hash(_write("agent", HASH + "\n"))) == agent_token::matches);
}

void test_r_agent_token::test_when_the_local_token_is_enough()
{
    for(bool enough : {true, false})
    {
        RTF_ASSERT(agent_token_enough(agent_token::not_set_up, enough));
        RTF_ASSERT(agent_token_enough(agent_token::matches, enough));
        RTF_ASSERT(agent_token_enough(agent_token::not_sent, enough) == enough);
        RTF_ASSERT(agent_token_enough(agent_token::wrong, enough) == enough);
    }
    RTF_ASSERT(agent_token_enough(agent_token::not_sent) == AGENT_LOCAL_TOKEN_ENOUGH);
}
