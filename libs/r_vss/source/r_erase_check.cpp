#include "r_vss/r_erase_check.h"
#include "r_vss/r_appliance.h"
#include "r_utils/r_local_api_token.h"

using namespace r_vss;
using namespace r_utils;
using namespace std;

bool r_vss::from_a_person(const r_ws_auth& auth, const r_nullable<string>& token)
{
    return !token.is_null() && !auth.is_local_token(token.value());
}

bool r_vss::from_the_appliance_agent(const r_ws_auth& auth, const r_nullable<string>& token, bool appliance, const string& address,
                                     agent_token agent, bool local_token_enough)
{
    return appliance && !token.is_null() && auth.is_local_token(token.value()) && r_local_api_token::is_loopback_host(address) &&
           agent_token_enough(agent, local_token_enough);
}

string r_vss::caller_kind(const r_ws_auth& auth, const r_nullable<string>& token, bool from_the_agent)
{
    if(from_a_person(auth, token))
        return "person";
    if(from_the_agent)
        return "agent";
    return "plugin";
}

string r_vss::caller_kind_words(const string& kind)
{
    if(kind == "person")
        return "a signed-in person";
    if(kind == "agent")
        return "the appliance's agent";
    return "a plugin or local helper";
}

erase_check r_vss::check_erase(r_ws_auth& auth, const r_nullable<string>& token, const string& address, const r_nullable<string>& typed,
                               const r_nullable<string>& stored, bool appliance, r_ws_auth::clock::time_point now)
{
    if(!from_a_person(auth, token))
        return erase_check::not_a_person;
    // Before the password is looked at, so a locked-out address learns nothing from what it sends.
    if(auth.locked_out(address, now))
        return erase_check::locked_out;
    if(typed.is_null() || typed.value().empty())
        return erase_check::password_missing;
    if(stored.is_null())
        return erase_check::no_password_set;
    if(!r_appliance::login_password_matches(appliance, typed.value(), stored.value()))
    {
        auth.record_failure(address, now);
        return erase_check::password_wrong;
    }
    auth.record_success(address);
    return erase_check::allowed;
}

string r_vss::erase_check_message(erase_check c)
{
    switch(c)
    {
        case erase_check::allowed: return string();
        case erase_check::not_a_person: return "Only a signed-in person does this.";
        case erase_check::locked_out: return "Too many wrong passwords; try again in " + to_string(r_ws_auth::LOCKOUT.count()) + " seconds.";
        case erase_check::password_missing: return "This deletes recordings: enter the web password to go ahead.";
        case erase_check::password_wrong: return "That isn't the web password.";
        case erase_check::no_password_set: return "Set a web password first: deleting recordings asks for it.";
    }
    return "Refused.";
}

int r_vss::erase_check_status(erase_check c)
{
    if(c == erase_check::allowed)
        return 200;
    return c == erase_check::locked_out ? 429 : 403;
}
