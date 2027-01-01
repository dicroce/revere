#ifndef r_disco_r_url_login_h
#define r_disco_r_url_login_h

#include "r_disco/r_camera.h"
#include "r_utils/r_macro.h"
#include <string>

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

// The host a URL names, without its login and port ("rtsp://user:pass@host:port/path" is "host"); empty when it has none.
R_API std::string url_host(const std::string& url);
// The URL with that host in place of its own; everything else stays as it was. Unchanged when it names no host.
R_API std::string url_with_host(const std::string& url, const std::string& host);

// Takes the login out of the camera's URLs (rtsp_url and sub_rtsp_url) and keeps it in the camera's credentials
// instead, when the camera has none, or when it has others and no ONVIF address: such a camera has only ever
// streamed with its URL's. An ONVIF camera keeps its own, which its ONVIF calls use. The main URL's login is used
// before the smaller stream's. True when anything changed.
R_API bool move_url_login(r_camera& camera);

}

#endif
