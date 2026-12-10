#include "r_vss/r_rtsp_address.h"

using namespace std;

namespace r_vss
{

static const char* const EXAMPLE = "rtsp://192.168.0.20:554/stream";

string rtsp_address_trimmed(const string& typed)
{
    static const char* const AROUND = " \t\r\n";
    auto first = typed.find_first_not_of(AROUND);
    if(first == string::npos)
        return string();
    return typed.substr(first, typed.find_last_not_of(AROUND) - first + 1);
}

string rtsp_address_problem(const string& address)
{
    if(address.empty())
        return string("Enter the camera's address, like ") + EXAMPLE + ".";

    for(unsigned char c : address)
    {
        if(c < 0x20 || c == 0x7f)
            return "The address has a character in it that an address can't have. Type it again instead of pasting it.";
    }

    auto scheme_end = address.find("://");
    string scheme = (scheme_end == string::npos) ? string() : address.substr(0, scheme_end);
    for(auto& c : scheme)
    {
        if(c >= 'A' && c <= 'Z')
            c = (char)(c - 'A' + 'a');
    }
    if(scheme != "rtsp" && scheme != "rtsps")
        return string("A camera's address starts with rtsp:// or rtsps://, like ") + EXAMPLE + ".";

    // [user[:password]@]host[:port], up to the path. A password may have an @ in it, so the host starts after the last.
    auto authority = address.substr(scheme_end + 3);
    authority = authority.substr(0, authority.find_first_of("/?#"));
    auto at = authority.rfind('@');
    auto host = (at == string::npos) ? authority : authority.substr(at + 1);
    if(host.empty() || host[0] == ':')
        return string("The address needs the camera's name or IP address after ") + scheme + "://, like " + EXAMPLE + ".";

    return string();
}

}
