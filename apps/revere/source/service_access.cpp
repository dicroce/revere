#include "service_access.h"

#include <algorithm>
#include <cstdio>

using namespace std;

namespace
{

// The absolute path's places from / down to it: "/", "/home", "/home/alice", ... "." and ".." are taken as written.
vector<string> _prefixes(const string& path)
{
    vector<string> parts;
    size_t i = 0;
    while(i < path.size())
    {
        size_t j = path.find('/', i);
        if(j == string::npos)
            j = path.size();
        string part = path.substr(i, j - i);
        if(part == "..")
        {
            if(!parts.empty())
                parts.pop_back();
        }
        else if(!part.empty() && part != ".")
            parts.push_back(part);
        i = j + 1;
    }

    vector<string> out{"/"};
    string cur;
    for(const auto& p : parts)
    {
        cur += "/" + p;
        out.push_back(cur);
    }
    return out;
}

string _who_owns(const revere::path_entry& e)
{
    char mode[8];
    snprintf(mode, sizeof(mode), "%04o", (unsigned)(e.mode & 07777));
    const string owner = e.owner.empty() ? ("uid " + to_string(e.uid)) : e.owner;
    return "(owner " + owner + ", mode " + mode + ")";
}

string _doing(unsigned want, bool is_dir)
{
    if(!is_dir)
        return (want & revere::want_search) ? "run" : ((want & revere::want_write) ? "write" : "read");
    if(want & revere::want_write)
        return "write in";
    if(want & revere::want_read)
        return "read";
    return "pass through";
}

}

namespace revere
{

bool service_may(const path_entry& e, const service_identity& who, unsigned want)
{
    unsigned bits;
    if(who.uid == e.uid)
        bits = (e.mode >> 6) & 7;
    else if(who.gid == e.gid || find(who.groups.begin(), who.groups.end(), e.gid) != who.groups.end())
        bits = (e.mode >> 3) & 7;
    else
        bits = e.mode & 7;
    return (bits & want) == want;
}

string service_access_blocker(const string& path,
                              unsigned want,
                              const service_identity& who,
                              const function<path_entry(const string&)>& stat_path)
{
    const auto places = _prefixes(path);
    path_entry above;
    for(size_t i = 0; i < places.size(); ++i)
    {
        const auto& place = places[i];
        const auto e = stat_path(place);
        const bool last = (i + 1 == places.size());

        if(!e.exists)
        {
            // The service makes the rest, in the deepest directory that is there.
            if(i == 0)
                return "/ isn't there";
            if(!service_may(above, who, want_write | want_search))
                return "it can't make " + place + " in " + places[i - 1] + " " + _who_owns(above);
            return string();
        }

        if(!last)
        {
            if(!e.is_dir)
                return place + " isn't a folder";
            if(!service_may(e, who, want_search))
                return "it can't pass through " + place + " " + _who_owns(e);
        }
        else if(!service_may(e, who, want))
            return "it can't " + _doing(want, e.is_dir) + " " + place + " " + _who_owns(e);

        above = e;
    }
    return string();
}

string service_access_refusal(const string& what, const string& path, const string& blocker, const string& user)
{
    string s = "The service runs as user '" + user + "', which can't use the " + what + " " + path + ": ";
    s += blocker.empty()
        ? "the system refuses it, though its permissions would allow it (an ACL, or a security module such as AppArmor or SELinux, may be why)."
        : blocker + ".";
    s += "\n";
    if(what == "program")
        s += "Put Revere where every user can run it, for example under /opt, and run --install-service from there.";
    else
        s += "Choose another folder: the default (leave out --" + string(what == "secret folder" ? "secret-dir" : "data-dir") +
             "), or one under /srv or /mnt. A folder inside someone's home usually can't be reached by a service.";
    s += "\nThe service was not installed.\n";
    return s;
}

}
