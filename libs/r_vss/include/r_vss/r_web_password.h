#ifndef r_vss_r_web_password_h
#define r_vss_r_web_password_h

#include "r_vss/r_ws_auth.h"
#include "r_http/r_server_request.h"
#include "r_http/r_server_response.h"
#include "r_utils/interfaces/r_socket_base.h"
#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace r_vss
{

// The local web password (stored encrypted as <top_dir>/system_password) and
// the two open routes that manage it, GET /auth_status and POST /set_password.
// r_ws registers these handlers as they are; they live here, apart from r_ws's
// servers, cameras and plugins, so tests can drive them with real requests.
//
// The appliance flag (r_vss/r_appliance.h: <top_dir>/appliance.json, or the
// image's marker) is read once, when this is constructed, and decides the
// /set_password rule.
class r_web_password final
{
public:
    R_API r_web_password(const std::string& top_dir, r_ws_auth& auth);
    r_web_password(const r_web_password&) = delete;
    r_web_password& operator=(const r_web_password&) = delete;

    // The key the password is encrypted with (from r_secure_store). Until it's
    // set no password can be stored or read, so nobody can sign in.
    R_API void set_master_key(const std::vector<uint8_t>& key);

    R_API bool appliance() const;

    R_API bool password_set() const;
    // Null if none is set or it can't be decrypted with the master key.
    R_API r_utils::r_nullable<std::string> load();
    // Throws if there's no master key. Removes the setup code.
    R_API void store(const std::string& password);
    // And writes a new setup code.
    R_API void clear();

    // The first-run setup code: on a normal install with no password yet, the
    // first one is set with this code (r_appliance::check_set_password), which
    // is kept in <top_dir>/setup_code, readable by the owner only. A program or
    // a web page on the same machine can't read it; the person installing can.
    // prepare_setup_code writes one when it's needed and there's none (and
    // removes it when it isn't), and returns whether one is there. Never throws.
    R_API bool prepare_setup_code();
    R_API std::string setup_code_path() const;
    // A new code: 12 letters and digits in groups of four ("K7QM-X2PR-9DTF"),
    // with none of 0, O, 1 or I. About 60 bits.
    R_API static std::string generate_setup_code();
    // Whether a typed code is the stored one, ignoring case, hyphens and spaces.
    R_API static bool setup_code_matches(const std::string& typed, const std::string& stored);

    // Whether a request is from someone at this machine: it comes from loopback, and no proxy said it passed it on. A
    // reverse proxy on this machine reaches Revere from loopback too, for whoever reached the proxy. Most proxies add
    // Forwarded, X-Forwarded-For (or -Host, -Proto), X-Real-IP or Via; nginx adds none unless configured to (the README
    // says how). A browser here, the desktop app, plugins, Vision and the agent send none of them. Through a proxy that
    // adds none, the first password still needs the setup code. The headers are only looked for, never trusted to name
    // anyone. headers is r_server_request::get_headers(), whose names are lower case (any case is taken).
    R_API static bool from_this_machine(const std::string& peer_ip, const std::map<std::string, std::string>& headers);

    // GET /auth_status: {password_set, appliance, local}, and on a normal
    // install with no password, setup_code: true (the first-run screen asks for
    // it) and, to a caller on this machine (from_this_machine()), setup_code_file.
    R_API r_http::r_server_response get_auth_status(r_utils::r_socket_base& conn, const r_http::r_server_request& request);
    // POST /set_password {new_password, current_password?}: the rule is
    // r_appliance::check_set_password. On success every session is revoked.
    R_API r_http::r_server_response post_set_password(r_utils::r_socket_base& conn, const r_http::r_server_request& request);

    // The bearer token or (for GET/HEAD) session cookie a request carries.
    R_API static r_utils::r_nullable<std::string> request_token(const r_http::r_server_request& request);
    // The client's address, or "" if it can't be read.
    R_API static std::string peer_ip(r_utils::r_socket_base& conn);
    // True when conn is an HTTPS connection.
    R_API static bool is_tls(r_utils::r_socket_base& conn);

private:
    std::string _path() const;
    void _remove_setup_code();
    r_utils::r_nullable<std::string> _read_setup_code() const;

    std::string _top_dir;
    r_ws_auth& _auth;
    bool _appliance {false};
    std::vector<uint8_t> _master_key;
};

}

#endif
