#ifndef _r_tapo_r_tapo_auth_h
#define _r_tapo_r_tapo_auth_h

#include "r_utils/r_macro.h"
#include <cstdint>
#include <map>
#include <string>

// Signing in to a TP-Link Tapo camera's own protocol (port 8800). The protocol is TP-Link's and undocumented; what's
// here follows the behaviour go2rtc documents and implements for it (https://github.com/AlexxIT/go2rtc, MIT licence,
// pkg/tapo), written anew for revere.
//
// The camera takes HTTP Digest (RFC 7616, MD5, qop=auth) with the user "admin" and, as the password, a hash of the
// person's Tapo cloud (TP-Link account) password: upper-case hex SHA-256 when its challenge says encrypt_type="3",
// else upper-case hex MD5. Revere keeps only those two hashes, never the password. They let whoever has them sign in to
// the camera, as the account can, so they're kept like the cameras' other credentials.

namespace r_tapo
{

struct r_tapo_hashes
{
    std::string sha256;     // 64 upper-case hex digits
    std::string md5;        // 32 upper-case hex digits
    bool empty() const { return sha256.empty() && md5.empty(); }
};

// The two hashes of a Tapo cloud password.
R_API r_tapo_hashes tapo_hashes(const std::string& cloud_password);

// Whether s is one of the hashes as kept: n upper-case hex digits.
R_API bool is_tapo_hash(const std::string& s, size_t n);

// The parameters of a Digest challenge (WWW-Authenticate), by lower-case name: name="value" or name=value.
R_API std::map<std::string, std::string> digest_params(const std::string& challenge);

// The password a camera's challenge asks for: the SHA-256 hash when it says encrypt_type="3", else the MD5 one.
R_API std::string tapo_digest_password(const r_tapo_hashes& hashes, const std::map<std::string, std::string>& challenge);

// The Authorization header's value for a Digest challenge (qop=auth when it offers it, its opaque when it has one).
R_API std::string digest_authorization(const std::string& user,
                                       const std::string& password,
                                       const std::map<std::string, std::string>& challenge,
                                       const std::string& method,
                                       const std::string& uri,
                                       uint32_t nc,
                                       const std::string& cnonce);

}

#endif
