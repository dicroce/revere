#include "r_vss/r_agent_token.h"
#include "r_vss/r_ws_auth.h"
#include "r_utils/r_sha256.h"
#include "r_utils/r_logger.h"
#include <cctype>
#include <chrono>
#include <fstream>
#include <mutex>

using namespace r_utils;
using namespace std;

string r_vss::read_agent_token_hash(const string& path)
{
    ifstream f(path, ios::in | ios::binary);
    if(!f.is_open())
        return string();
    // A hash and a line end fit in far less: a file larger than this holds something else.
    char buf[256];
    f.read(buf, sizeof(buf));
    auto n = (size_t)f.gcount();
    if(n == sizeof(buf) || f.bad())
        return string();

    string s(buf, n);
    auto first = s.find_first_not_of(" \t\r\n");
    if(first == string::npos)
        return string();
    auto last = s.find_last_not_of(" \t\r\n");
    s = s.substr(first, last - first + 1);
    if(s.size() != 64)
        return string();
    for(auto& c : s)
    {
        if(!isxdigit((unsigned char)c))
            return string();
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
