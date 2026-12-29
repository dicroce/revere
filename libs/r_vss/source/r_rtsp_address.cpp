#include "r_vss/r_rtsp_address.h"
#include "r_disco/r_url_login.h"
#include "r_utils/r_uuid.h"

using namespace std;

namespace r_vss
{

static const char* const EXAMPLE = "rtsp://192.168.0.20:554/stream";

static char _lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

string rtsp_address_as_saved(const string& typed)
{
    static const char* const AROUND = " \t\r\n";
    auto first = typed.find_first_not_of(AROUND);
    if(first == string::npos)
        return string();
    auto address = typed.substr(first, typed.find_last_not_of(AROUND) - first + 1);

    auto scheme_end = address.find("://");
    for(size_t i = 0; scheme_end != string::npos && i < scheme_end; ++i)
        address[i] = _lower(address[i]);
    return address;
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
        c = _lower(c);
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

static string _name_of(const r_disco::r_camera& c)
{
    if(!c.friendly_name.is_null() && !c.friendly_name.value().empty())
        return c.friendly_name.value();
    return c.camera_name.is_null() ? string() : c.camera_name.value();
}

camera_to_add camera_from_address(const vector<r_disco::r_camera>& cameras, const typed_camera& typed, const string& correcting)
{
    camera_to_add out;
    const auto address = rtsp_address_as_saved(typed.address);
    out.problem = rtsp_address_problem(address);
    if(!out.problem.empty())
        return out;

    // Saved with an address that is being corrected: found by its address alone, and not recording.
    const r_disco::r_camera* wrong = nullptr;
    for(const auto& c : cameras)
    {
        if(!correcting.empty() && c.id == correcting && c.state != "assigned" && c.xaddrs.is_null())
            wrong = &c;
    }

    const auto there = r_disco::camera_at_address(cameras, address);
    if(!there.is_null() && there.value().state == "assigned")
    {
        out.already_recording = true;
        out.camera = there.value();
        const auto name = _name_of(out.camera);
        out.problem = name.empty() ? string("Revere already records from this address.") :
                                     "Revere already records from this address, as \"" + name + "\".";
        return out;
    }

    if(!there.is_null())
    {
        out.camera = there.value();
        if(wrong && wrong->id != out.camera.id)
            out.replaced_id = wrong->id;
    }
    else if(wrong)
    {
        // Another address is another stream: what was read from the old one goes.
        out.camera.id = wrong->id;
    }
    else
    {
        out.camera.id = r_utils::r_uuid::generate();
    }

    auto& c = out.camera;
    c.state = "discovered";
    if(!c.xaddrs.is_null())
        return out;   // found over ONVIF too, which knows it better than what was typed

    c.camera_name.set_value(typed.name);
    c.ipv4.set_value(typed.ipv4);
    c.rtsp_url.set_value(address);
    if(!typed.transport.empty())
        c.rtsp_transport.set_value(typed.transport);
    if(!typed.username.empty())
    {
        c.rtsp_username.set_value(typed.username);
        c.rtsp_password.set_value(typed.password);
    }
    return out;
}

}
