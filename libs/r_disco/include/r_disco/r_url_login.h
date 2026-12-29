#ifndef r_disco_r_url_login_h
#define r_disco_r_url_login_h

#include "r_disco/r_camera.h"
#include "r_utils/r_macro.h"
#include <string>
#include <vector>

namespace r_disco
{

// A camera URL's login ("rtsp://user:pass@host/..."), taken apart.
struct r_url_login
{
    // The URL without the login: unchanged when there was none.
    std::string url;
    bool had_login {false};
    // Percent-decoded, as the stream source reads them.
    std::string username;
    std::string password;
};

// The login is what lies between "://" and the last '@' before the first '/' or '?'. That's where the stream
// source finds it, so a login that worked moves as it was; a password with an '@' in it is kept whole. With no
// ':' in it, the whole login is the user name.
R_API r_url_login split_url_login(const std::string& url);

// Takes the login out of the camera's URLs (rtsp_url and sub_rtsp_url) and keeps it in the camera's credentials
// instead, when the camera has none, or when it has others and no ONVIF address: such a camera has only ever
// streamed with its URL's. An ONVIF camera keeps its own, which its ONVIF calls use. The main URL's login is used
// before the smaller stream's. True when anything changed.
R_API bool move_url_login(r_camera& camera);

// Whether two stream URLs lead to the same stream. The login doesn't count, nor do capitals in the scheme and host, the
// protocol's own port spelled out, or a lone '/' at the end. The path and the query do: a recorder with several
// cameras tells them apart by those.
R_API bool same_stream_address(const std::string& a, const std::string& b);

// The camera whose main stream is at this address, or null. One that records comes before one that is only discovered.
R_API r_utils::r_nullable<r_camera> camera_at_address(const std::vector<r_camera>& cameras, const std::string& url);

}

#endif
