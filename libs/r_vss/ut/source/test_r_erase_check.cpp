#include "test_r_erase_check.h"
#include "r_vss/r_erase_check.h"
#include <chrono>
#include <string>

using namespace r_vss;
using namespace r_utils;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_erase_check);

static const string LOCAL = string(64, 'a');
static const string LAN = "192.168.1.20";

static r_nullable<string> _n(const string& v) { r_nullable<string> n; n.set_value(v); return n; }
static const r_nullable<string> NONE;
static const auto NO_AGENT = agent_token::not_set_up;

void test_r_erase_check::test_only_a_person()
{
    r_ws_auth auth;
    auth.set_local_token(LOCAL);
    auto session = auth.issue_session();

    RTF_ASSERT(from_a_person(auth, _n(session)));
    // The local token is a plugin's or a helper's, and no token is nobody's.
    RTF_ASSERT(!from_a_person(auth, _n(LOCAL)));
    RTF_ASSERT(!from_a_person(auth, NONE));

    // The local token never deletes recordings, even with the right password.
    RTF_ASSERT(check_erase(auth, _n(LOCAL), "127.0.0.1", _n("hunter22"), _n("hunter22"), false) == erase_check::not_a_person);
    RTF_ASSERT(check_erase(auth, NONE, LAN, _n("hunter22"), _n("hunter22"), false) == erase_check::not_a_person);
    RTF_ASSERT(check_erase(auth, _n(session), LAN, _n("hunter22"), _n("hunter22"), false) == erase_check::allowed);
}

// An appliance's agent: the local token, over loopback, on an appliance. Nothing else.
void test_r_erase_check::test_appliance_agent()
{
    r_ws_auth auth;
    auth.set_local_token(LOCAL);
    auto session = auth.issue_session();

    RTF_ASSERT(from_the_appliance_agent(auth, _n(LOCAL), true, "127.0.0.1", NO_AGENT));
    RTF_ASSERT(from_the_appliance_agent(auth, _n(LOCAL), true, "::1", NO_AGENT));

    // Not on an ordinary install, where the local token is only a plugin's.
    RTF_ASSERT(!from_the_appliance_agent(auth, _n(LOCAL), false, "127.0.0.1", NO_AGENT));
    // Not from another machine, even with the token.
    RTF_ASSERT(!from_the_appliance_agent(auth, _n(LOCAL), true, LAN, NO_AGENT));
    RTF_ASSERT(!from_the_appliance_agent(auth, _n(LOCAL), true, "", NO_AGENT));
    // A person's session is a person, and no token or a wrong one is nobody.
    RTF_ASSERT(!from_the_appliance_agent(auth, _n(session), true, "127.0.0.1", NO_AGENT));
    RTF_ASSERT(!from_the_appliance_agent(auth, NONE, true, "127.0.0.1", NO_AGENT));
    RTF_ASSERT(!from_the_appliance_agent(auth, _n(string(64, 'b')), true, "127.0.0.1", NO_AGENT));

    // It is not a person: on an appliance too, the password check itself still refuses the local token.
    RTF_ASSERT(check_erase(auth, _n(LOCAL), "127.0.0.1", _n("hunter22"), _n("hunter22"), true) == erase_check::not_a_person);
}

// Who asked, kept with a stop and logged (/stop_camera takes the local token too).
void test_r_erase_check::test_caller_kind()
{
    r_ws_auth auth;
    auth.set_local_token(LOCAL);
    auto session = auth.issue_session();

    // A person's session is a person, whatever the route made of the agent.
    RTF_ASSERT(caller_kind(auth, _n(session), false) == "person");
    RTF_ASSERT(caller_kind(auth, _n(session), true) == "person");
    // The local token: the agent when the route found it is (from_the_appliance_agent), a plugin otherwise.
    RTF_ASSERT(caller_kind(auth, _n(LOCAL), from_the_appliance_agent(auth, _n(LOCAL), true, "127.0.0.1", agent_token::not_set_up)) == "agent");
    RTF_ASSERT(caller_kind(auth, _n(LOCAL), from_the_appliance_agent(auth, _n(LOCAL), false, "127.0.0.1", agent_token::not_set_up)) == "plugin");
    RTF_ASSERT(caller_kind(auth, _n(LOCAL), from_the_appliance_agent(auth, _n(LOCAL), true, LAN, agent_token::not_set_up)) == "plugin");

    RTF_ASSERT(caller_kind_words("person") == "a signed-in person");
    RTF_ASSERT(caller_kind_words("agent") == "the appliance's agent");
    RTF_ASSERT(caller_kind_words("plugin") == "a plugin or local helper");
    RTF_ASSERT(caller_kind_words("") == "a plugin or local helper");
}

// On a box whose agent has a token of its own (r_agent_token.h), the local token stands for the agent with it; without
// it (none sent, or a wrong one) only while the local token alone is still enough, as it is for now.
void test_r_erase_check::test_appliance_agent_token()
{
    r_ws_auth auth;
    auth.set_local_token(LOCAL);
    auto session = auth.issue_session();

    RTF_ASSERT(AGENT_LOCAL_TOKEN_ENOUGH);
    for(bool enough : {true, false})
    {
        RTF_ASSERT(from_the_appliance_agent(auth, _n(LOCAL), true, "127.0.0.1", agent_token::matches, enough));
        RTF_ASSERT(from_the_appliance_agent(auth, _n(LOCAL), true, "127.0.0.1", agent_token::not_set_up, enough));
        RTF_ASSERT(from_the_appliance_agent(auth, _n(LOCAL), true, "127.0.0.1", agent_token::not_sent, enough) == enough);
        RTF_ASSERT(from_the_appliance_agent(auth, _n(LOCAL), true, "127.0.0.1", agent_token::wrong, enough) == enough);

        // The agent token adds to the rest, and stands in for none of it.
        RTF_ASSERT(!from_the_appliance_agent(auth, _n(LOCAL), false, "127.0.0.1", agent_token::matches, enough));
        RTF_ASSERT(!from_the_appliance_agent(auth, _n(LOCAL), true, LAN, agent_token::matches, enough));
        RTF_ASSERT(!from_the_appliance_agent(auth, _n(session), true, "127.0.0.1", agent_token::matches, enough));
        RTF_ASSERT(!from_the_appliance_agent(auth, NONE, true, "127.0.0.1", agent_token::matches, enough));
    }
    // By default, the local token alone is still enough.
    RTF_ASSERT(from_the_appliance_agent(auth, _n(LOCAL), true, "127.0.0.1", agent_token::not_sent));
}

void test_r_erase_check::test_password_is_asked_again()
{
    r_ws_auth auth;
    auth.set_local_token(LOCAL);
    auto session = _n(auth.issue_session());

    // A session alone isn't enough: the password has to come with the request.
    RTF_ASSERT(check_erase(auth, session, LAN, NONE, _n("hunter22"), false) == erase_check::password_missing);
    RTF_ASSERT(check_erase(auth, session, LAN, _n(""), _n("hunter22"), false) == erase_check::password_missing);
    RTF_ASSERT(check_erase(auth, session, LAN, _n("hunter2"), _n("hunter22"), false) == erase_check::password_wrong);
    RTF_ASSERT(check_erase(auth, session, LAN, _n("HUNTER22"), _n("hunter22"), false) == erase_check::password_wrong);
    RTF_ASSERT(check_erase(auth, session, LAN, _n("hunter22"), _n("hunter22"), false) == erase_check::allowed);
    // No stored password, nothing to check against: refused, never waved through.
    RTF_ASSERT(check_erase(auth, session, LAN, _n("hunter22"), NONE, false) == erase_check::no_password_set);
    // A missing password isn't a wrong guess: it doesn't count towards the limit.
    for(int i = 0; i < r_ws_auth::MAX_FAILED_LOGINS + 2; ++i)
        RTF_ASSERT(check_erase(auth, session, LAN, NONE, _n("hunter22"), false) == erase_check::password_missing);
    RTF_ASSERT(check_erase(auth, session, LAN, _n("hunter22"), _n("hunter22"), false) == erase_check::allowed);
}

void test_r_erase_check::test_wrong_passwords_lock_the_address_out()
{
    r_ws_auth auth;
    auth.set_local_token(LOCAL);
    auto session = _n(auth.issue_session());
    auto now = r_ws_auth::clock::now();

    // The same limit as /login, and the same count: wrong passwords here lock /login out too.
    for(int i = 0; i < r_ws_auth::MAX_FAILED_LOGINS; ++i)
        RTF_ASSERT(check_erase(auth, session, LAN, _n("guess"), _n("hunter22"), false, now) == erase_check::password_wrong);
    RTF_ASSERT(auth.locked_out(LAN, now));
    // Locked out: refused whatever it sends, the right password included.
    RTF_ASSERT(check_erase(auth, session, LAN, _n("hunter22"), _n("hunter22"), false, now) == erase_check::locked_out);
    RTF_ASSERT(check_erase(auth, session, LAN, NONE, _n("hunter22"), false, now) == erase_check::locked_out);
    // Another address isn't.
    RTF_ASSERT(check_erase(auth, session, "192.168.1.21", _n("hunter22"), _n("hunter22"), false, now) == erase_check::allowed);
    // After the lockout the right password works again.
    auto later = now + r_ws_auth::LOCKOUT + chrono::seconds(1);
    RTF_ASSERT(check_erase(auth, session, LAN, _n("hunter22"), _n("hunter22"), false, later) == erase_check::allowed);

    // A right password clears the count: four wrong, one right, four wrong is not a lockout.
    r_ws_auth fresh;
    fresh.set_local_token(LOCAL);
    auto s2 = _n(fresh.issue_session());
    for(int round = 0; round < 2; ++round)
    {
        for(int i = 0; i < r_ws_auth::MAX_FAILED_LOGINS - 1; ++i)
            RTF_ASSERT(check_erase(fresh, s2, LAN, _n("guess"), _n("hunter22"), false, now) == erase_check::password_wrong);
        RTF_ASSERT(check_erase(fresh, s2, LAN, _n("hunter22"), _n("hunter22"), false, now) == erase_check::allowed);
    }
}

void test_r_erase_check::test_appliance_password()
{
    r_ws_auth auth;
    auth.set_local_token(LOCAL);
    auto session = _n(auth.issue_session());
    // On an appliance the password is compared as /login compares it: case, hyphens and spaces don't matter.
    RTF_ASSERT(check_erase(auth, session, LAN, _n("abcd efgh"), _n("ABCD-EFGH"), true) == erase_check::allowed);
    RTF_ASSERT(check_erase(auth, session, LAN, _n("abcd efgh"), _n("ABCD-EFGH"), false) == erase_check::password_wrong);
    RTF_ASSERT(check_erase(auth, session, LAN, _n("abcd efgx"), _n("ABCD-EFGH"), true) == erase_check::password_wrong);
}

void test_r_erase_check::test_refusals_in_words()
{
    RTF_ASSERT(erase_check_message(erase_check::allowed).empty());
    RTF_ASSERT_EQUAL(erase_check_status(erase_check::allowed), 200);
    // Never 401: the web UI signs the person out on that.
    for(auto c : {erase_check::not_a_person, erase_check::password_missing, erase_check::password_wrong, erase_check::no_password_set})
    {
        RTF_ASSERT_EQUAL(erase_check_status(c), 403);
        RTF_ASSERT(!erase_check_message(c).empty());
    }
    RTF_ASSERT_EQUAL(erase_check_status(erase_check::locked_out), 429);
    // The lockout says how long, and it is r_ws_auth's own.
    RTF_ASSERT_EQUAL(erase_check_message(erase_check::locked_out), string("Too many wrong passwords; try again in 30 seconds."));
    RTF_ASSERT_EQUAL((int)r_ws_auth::LOCKOUT.count(), 30);
    RTF_ASSERT(erase_check_message(erase_check::password_wrong) != erase_check_message(erase_check::password_missing));
}
