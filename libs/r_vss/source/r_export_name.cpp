#include "r_vss/r_export_name.h"

using namespace std;

bool r_vss::is_safe_export_filename(const string& name)
{
    if(name.empty() || name.size() > 255)
        return false;
    if(name == "." || name == "..")
        return false;
    for(unsigned char c : name)
    {
        // A " would end the quoted name in Content-Disposition, and what follows it would be read as more of the header.
        if(c == '/' || c == '\\' || c == ':' || c == '"' || c < 0x20 || c == 0x7f)
            return false;
    }
    return true;
}
