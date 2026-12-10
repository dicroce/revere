#ifndef r_vss_r_erase_check_h
#define r_vss_r_erase_check_h

#include "r_vss/r_ws_auth.h"
#include "r_vss/r_agent_token.h"
#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include <string>

namespace r_vss
{

// Who may change what runs or what is recorded, and who may delete recordings.
//
// A valid token is either a person's session (from /login) or the local token, which every system plugin and local
// helper holds. Routes that stop a camera recording, move its files, or turn a plugin on or off take a person's
// session only (from_a_person): one plugin must not be able to do these to the system or to another plugin.
//
// One exception: stopping and starting a camera (/stop_camera, /start_camera) also takes the local token, so the cloud
// plugin can carry a stop asked for in the app (where the cloud lets only an organization's admins ask, and records
// who did). A stop is shown on the camera wherever it is listed, is undone by a start, and deletes nothing; and every
// stop and start is logged with who asked (caller_kind), which the camera shows too (/cameras stopped_by). A system
// plugin runs inside the recorder's own process, so this rule guards against other holders of the token more than
// against a plugin.
//
// Deleting recordings takes more: the web password, typed again with the request. A session lasts a day and a browser
// left open has one, so "are you sure" as a flag the caller sends proved nothing about who was asking. Wrong
// passwords count against the same per-address limit as /login (r_ws_auth), so this is no extra way to guess it.

// Whether the token is a person's session and not the local token. The caller has already checked it is valid.
R_API bool from_a_person(const r_ws_auth& auth, const r_utils::r_nullable<std::string>& token);

// Who sent a request with a valid token: "person" (a signed-in person's session), "agent" (an appliance's own agent, as
// the route has found it: from_the_appliance_agent) or "plugin" (the local token otherwise: a system plugin or a local
// helper).
R_API std::string caller_kind(const r_ws_auth& auth, const r_utils::r_nullable<std::string>& token, bool from_the_agent);

// A caller_kind in words, for the log.
R_API std::string caller_kind_words(const std::string& kind);

// Whether the request comes from an appliance's own management agent: on an appliance, the local token over loopback.
// An appliance is run from the Revere app, and the app's requests reach the recorder through that agent, which also
// sets the web password this way (r_appliance.h). So there the local token already stands for the owner, and it
// removes a camera or resizes its recordings without a session or a typed password. Off an appliance this is never
// true, and no other route takes it in a person's place. agent: the request's agent token (r_agent_token.h); where the
// box has one set up, the local token stands for the agent only with it, or while local_token_enough.
R_API bool from_the_appliance_agent(const r_ws_auth& auth, const r_utils::r_nullable<std::string>& token, bool appliance, const std::string& address,
                                    agent_token agent, bool local_token_enough = AGENT_LOCAL_TOKEN_ENOUGH);

enum class erase_check
{
    allowed,
    not_a_person,       // the local token, or no token
    locked_out,         // too many wrong passwords from this address
    password_missing,   // no password came with the request
    password_wrong,
    no_password_set     // nothing to check it against
};

// Whether a request may delete recordings. token: the request's (valid) token. address: the client's, for the
// limit. typed: the password sent with the request. stored: the web password. appliance: compare as /login does on
// an appliance (r_appliance::login_password_matches). Records a wrong password against the address, and a right one
// clears its count.
R_API erase_check check_erase(r_ws_auth& auth, const r_utils::r_nullable<std::string>& token, const std::string& address,
                              const r_utils::r_nullable<std::string>& typed, const r_utils::r_nullable<std::string>& stored, bool appliance,
                              r_ws_auth::clock::time_point now = r_ws_auth::clock::now());

// The refusal in words for the person, and its HTTP status: 403, or 429 when locked out. Never 401: the web UI takes
// that to mean the session ended and signs the person out.
R_API std::string erase_check_message(erase_check c);
R_API int erase_check_status(erase_check c);

}

#endif
