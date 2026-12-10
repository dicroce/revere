#include "r_vss/r_agent_token.h"
#include "r_vss/r_ws_auth.h"
#include "r_utils/r_sha256.h"
#include "r_utils/r_logger.h"
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>

using namespace r_utils;
using namespace std;

// Why the hash file at path can't be used, when it's there: said in the log at most once an hour.
static string _unusable(const string& path, const string& why, string* problem)
{
    if(problem)
        *problem = why;
    static mutex m;
    static chrono::steady_clock::time_point last;
    {
        lock_guard<mutex> g(m);
        auto now = chrono::steady_clock::now();
        if(last != chrono::steady_clock::time_point() && now - last < chrono::hours(1))
            return string();
        last = now;
    }
    R_LOG_WARNING("The agent token's hash file %s %s, so the agent token isn't checked.", path.c_str(), why.c_str());
    return string();
}

string r_vss::read_agent_token_hash(const string& path, string* problem)
{
    if(problem)
        problem->clear();
    std::error_code ec;
    auto st = filesystem::status(path, ec);
    if(st.type() == filesystem::file_type::not_found)
        return string();   // not set up: no box, or an agent that doesn't make one yet
    // Anything else that stops the look is one that can't be read: a folder on the way the recorder may not search
    // (its type is then "none", not "not found").
    if(ec)
        return _unusable(path, "can't be read", problem);
    if(!filesystem::is_regular_file(st))
        return _unusable(path, "isn't a file", problem);

    ifstream f(path, ios::in | ios::binary);
    if(!f.is_open())
        return _unusable(path, "can't be read", problem);
    // A hash and a line end fit in far less: a file larger than this holds something else.
    char buf[256];
    f.read(buf, sizeof(buf));
    auto n = (size_t)f.gcount();
    if(f.bad())
        return _unusable(path, "can't be read", problem);

    const string not_a_hash = "doesn't hold one SHA-256 (64 hex digits)";
    if(n == sizeof(buf))
        return _unusable(path, not_a_hash, problem);
    string s(buf, n);
    auto first = s.find_first_not_of(" \t\r\n");
    if(first == string::npos)
        return _unusable(path, not_a_hash, problem);
    auto last = s.find_last_not_of(" \t\r\n");
    s = s.substr(first, last - first + 1);
    if(s.size() != 64)
        return _unusable(path, not_a_hash, problem);
    for(auto& c : s)
    {
        if(!isxdigit((unsigned char)c))
            return _unusable(path, not_a_hash, problem);
        c = (char)tolower((unsigned char)c);
    }
    return s;
}

r_vss::agent_token r_vss::check_agent_token(const r_nullable<string>& sent, const string& hash)
{
    if(hash.empty())
        return agent_token::not_set_up;
    if(sent.is_null() || sent.value().empty())
        return agent_token::not_sent;
    r_sha256 h;
    h.update((const uint8_t*)sent.value().data(), sent.value().size());
    h.finalize();
    return r_ws_auth::constant_time_equal(h.get_as_string(), hash) ? agent_token::matches : agent_token::wrong;
}

bool r_vss::agent_token_enough(agent_token t, bool local_token_enough)
{
    return t == agent_token::not_set_up || t == agent_token::matches || local_token_enough;
}

void r_vss::log_agent_token(agent_token t, const string& route, bool let_through)
{
    if(t != agent_token::not_sent && t != agent_token::wrong)
        return;
    static mutex m;
    static chrono::steady_clock::time_point last;
    {
        lock_guard<mutex> g(m);
        auto now = chrono::steady_clock::now();
        if(last != chrono::steady_clock::time_point() && now - last < chrono::hours(1))
            return;
        last = now;
    }
    R_LOG_WARNING("%s came with the local token and %s (%s). %s",
                  route.c_str(),
                  t == agent_token::not_sent ? "no agent token" : "an agent token that doesn't match this box's",
                  AGENT_TOKEN_HEADER,
                  let_through ? "Let through for now: a later release refuses it." : "Refused.");
}
