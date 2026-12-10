#ifndef __r_vss_r_agent_token_h
#define __r_vss_r_agent_token_h

#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include <string>

namespace r_vss
{

// The appliance agent's own token, on a Revere box. Every system plugin runs in the recorder's process and holds the
// local API token, so on a box that token alone shouldn't stand for the owner. The agent keeps a secret of its own,
// sends it in AGENT_TOKEN_HEADER beside the local token, and writes its SHA-256 (64 lowercase hex digits) to
// AGENT_TOKEN_HASH_FILE, which root owns and the recorder may read but not write. The routes that take the agent in
// the owner's place check it: removing or forgetting a camera, resizing its recordings (from_the_appliance_agent())
// and setting the web password.
//
// This tells apart the HTTP credential only: plugins run in the recorder's process, so it can't limit what their code
// could do there.

constexpr const char* AGENT_TOKEN_HEADER = "X-Revere-Agent-Token";
constexpr const char* AGENT_TOKEN_HASH_FILE = "/etc/revere-appliance/agent_local_token.sha256";

// Whether, on a box with a hash file, the local token still stands for the agent without the agent token (none sent,
// or one that doesn't match). True while boxes' agents are updated to send theirs; a later release makes it false.
constexpr bool AGENT_LOCAL_TOKEN_ENOUGH = true;

// The hash in the file at path, in lower case: 64 hex digits, with white space around them allowed. Empty when the
// file isn't there, can't be read, or holds anything else: that counts as no agent token set up. A file that is there
// and can't be used is said in the log, at most once an hour, so a box whose check is off that way shows up; problem,
// when given, is set to why (empty when the file is fine or isn't there at all).
R_API std::string read_agent_token_hash(const std::string& path, std::string* problem = nullptr);

enum class agent_token
{
    not_set_up,   // no hash: not a box, a box whose agent doesn't make one yet, or a hash file that can't be used
    not_sent,     // a hash, and no agent token with the request
    wrong,        // a hash, and the request's agent token isn't the one
    matches
};

// What the request's agent token is against hash (as read_agent_token_hash() gives it). Hashes are compared in
// constant time.
R_API agent_token check_agent_token(const r_utils::r_nullable<std::string>& sent, const std::string& hash);

// Whether a request whose local token would make it the agent's still is, given its agent token: yes when no agent
// token is set up or it matches; otherwise only while local_token_enough.
R_API bool agent_token_enough(agent_token t, bool local_token_enough = AGENT_LOCAL_TOKEN_ENOUGH);

// Says in the log, at most once an hour, that a request on route came with the local token and the agent token was
// t (not_sent or wrong; nothing for the others), and whether it was let through anyway.
R_API void log_agent_token(agent_token t, const std::string& route, bool let_through);

}

#endif
