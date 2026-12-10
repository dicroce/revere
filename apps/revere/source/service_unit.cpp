#include "service_unit.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <sstream>
#include <system_error>
#include <vector>

using namespace std;

namespace
{

bool _plain(const string& s, const string& also)
{
    return !s.empty() && all_of(s.begin(), s.end(), [&](char c) {
        return isalnum(static_cast<unsigned char>(c)) || also.find(c) != string::npos;
    });
}

bool _has_control(const string& s)
{
    return any_of(s.begin(), s.end(), [](char c) { auto u = static_cast<unsigned char>(c); return u < 0x20 || u == 0x7f; });
}

// The words of an ExecStart= line as systemd_quote writes them: "..." with \\ and \" in it, or a bare word; %% and $$
// stand for % and $ either way.
vector<string> _exec_words(const string& line)
{
    vector<string> words;
    size_t i = 0;
    while(i < line.size())
    {
        while(i < line.size() && isspace(static_cast<unsigned char>(line[i])))
            ++i;
        if(i >= line.size())
            break;
        string w;
        if(line[i] == '"')
        {
            for(++i; i < line.size() && line[i] != '"'; ++i)
            {
                if(line[i] == '\\' && i + 1 < line.size())
                    ++i;
                w += line[i];
            }
            ++i;
        }
        else
        {
            for(; i < line.size() && !isspace(static_cast<unsigned char>(line[i])); ++i)
            {
                if(line[i] == '\\' && i + 1 < line.size())
                    ++i;
                w += line[i];
            }
        }
        string undoubled;
        for(size_t j = 0; j < w.size(); ++j)
        {
            undoubled += w[j];
            if((w[j] == '%' || w[j] == '$') && j + 1 < w.size() && w[j + 1] == w[j])
                ++j;
        }
        words.push_back(undoubled);
    }
    return words;
}

}

static string _systemd_quote(const string& arg, bool double_dollar)
{
    if(_has_control(arg))
        return string();
    if(_plain(arg, "/._+-:@,="))
        return arg;
    string out = "\"";
    for(char c : arg)
    {
        if(c == '\\' || c == '"')
            out += '\\';
        else if(c == '%' || (c == '$' && double_dollar))
            out += c;   // %% and $$: a literal % (not a specifier) and $ (not a variable)
        out += c;
    }
    return out + "\"";
}

string revere::systemd_quote(const string& arg)
{
    return _systemd_quote(arg, true);
}

string revere::systemd_quote_program(const string& path)
{
    return _systemd_quote(path, false);
}

string revere::absolute_service_path(const string& path, const string& working_dir)
{
    if(path.empty())
        return path;
    auto p = filesystem::u8path(path);
    if(path[0] != '/')
        p = filesystem::u8path(working_dir) / p;
    auto s = p.lexically_normal().u8string();
    while(s.size() > 1 && s.back() == '/')
        s.pop_back();
    return s;
}

bool revere::service_path_under(const string& path, const string& dir)
{
    auto norm = [](const string& s) {
        auto n = filesystem::u8path(s).lexically_normal().u8string();
        while(n.size() > 1 && n.back() == '/')
            n.pop_back();
        return n;
    };
    const auto p = norm(path), d = norm(dir);
    if(p.empty() || d.empty())
        return false;
    if(p == d || d == "/")
        return true;
    return p.size() > d.size() && p.compare(0, d.size(), d) == 0 && p[d.size()] == '/';
}

vector<string> revere::service_paths_with_links_followed(const vector<string>& paths)
{
    vector<string> out;
    for(auto& path : paths)
    {
        out.push_back(path);
        // What exists of it is followed; the rest (a data directory not made yet) is kept as written.
        error_code ec;
        auto followed = filesystem::weakly_canonical(filesystem::u8path(path), ec);
        if(!ec && !followed.empty() && followed.u8string() != path)
            out.push_back(followed.u8string());
    }
    return out;
}

revere::service_places revere::service_places_of(const vector<string>& paths)
{
    const auto all = service_paths_with_links_followed(paths);
    auto under_one_of = [&](const vector<string>& dirs) {
        for(auto& dir : service_paths_with_links_followed(dirs))
            for(auto& path : all)
                if(service_path_under(path, dir))
                    return true;
        return false;
    };
    service_places places;
    places.in_a_home = under_one_of({"/home", "/root", "/run/user"});
    places.in_tmp = under_one_of({"/tmp", "/var/tmp"});
    return places;
}

string revere::service_unit_text(const string& exe_path, const string& data_dir, const string& secret_dir, const string& user,
                                 const service_places& places)
{
    auto exe = systemd_quote_program(exe_path), data = systemd_quote(data_dir), secret = systemd_quote(secret_dir);
    // In a path list a $ is itself, as in the program's path, and a leading - means "if it exists": the secret
    // directory is made on the first run.
    auto data_rw = systemd_quote_program("-" + data_dir), secret_rw = systemd_quote_program("-" + secret_dir);
    // Environment= doesn't expand a $ either, and takes the same quotes.
    auto cache_env = systemd_quote_program("XDG_CACHE_HOME=" + data_dir + "/.cache");
    if(exe.empty() || data.empty() || secret.empty() || data_rw.empty() || secret_rw.empty() || cache_env.empty())
        return string();
    return
        "[Unit]\n"
        "Description=Revere Video Surveillance System\n"
        "After=network-online.target\n"
        "Wants=network-online.target\n"
        "\n"
        "[Service]\n"
        "Type=simple\n"
        "ExecStart=" + exe + " --headless --data-dir " + data + " --secret-dir " + secret + "\n"
        "User=" + user + "\n"
        "Group=" + user + "\n"
        "# The libraries' caches (dconf's, say) go in the data directory: the service user has no home it can write.\n"
        "Environment=" + cache_env + "\n"
        "Restart=always\n"
        "RestartSec=3\n"
        "\n"
        "# Revere decodes camera video and loads plugins, so it runs with no more than it needs.\n"
        "NoNewPrivileges=yes\n"
        "CapabilityBoundingSet=\n"
        "AmbientCapabilities=\n"
        "ProtectSystem=full\n"
        "ReadWritePaths=" + data_rw + " " + secret_rw + "\n" +
        (places.in_a_home ? string("# ProtectHome= is left out: the program or its data is in a home directory.\n")
                          : string("ProtectHome=yes\n")) +
        (places.in_tmp ? string("# PrivateTmp= is left out: the program or its data is in /tmp or /var/tmp.\n")
                       : string("PrivateTmp=yes\n")) +
        "ProtectKernelTunables=yes\n"
        "ProtectKernelModules=yes\n"
        "ProtectKernelLogs=yes\n"
        "ProtectControlGroups=yes\n"
        "ProtectHostname=yes\n"
        "RestrictSUIDSGID=yes\n"
        "RestrictNamespaces=yes\n"
        "LockPersonality=yes\n"
        "SystemCallArchitectures=native\n"
        "RestrictAddressFamilies=AF_UNIX AF_INET AF_INET6 AF_NETLINK\n"
        "\n"
        "[Install]\n"
        "WantedBy=multi-user.target\n";
}

string revere::service_sandbox_notes(const service_places& places)
{
    string notes;
    if(places.in_a_home)
        notes += "Note: Revere or its data is in a home directory, so the service is not kept out of home directories.\n";
    if(places.in_tmp)
        notes += "Note: Revere or its data is in /tmp or /var/tmp, so the service shares the system's temporary files.\n";
    return notes;
}

string revere::service_unit_text(const string& exe_path, const string& data_dir, const string& secret_dir, const string& user)
{
    return service_unit_text(exe_path, data_dir, secret_dir, user, service_places_of({exe_path, data_dir, secret_dir}));
}

string revere::service_unit_option(const string& unit_text, const string& option)
{
    istringstream in(unit_text);
    string line;
    while(getline(in, line))
    {
        auto start = line.find_first_not_of(" \t");
        if(start == string::npos || line.compare(start, 10, "ExecStart=") != 0)
            continue;
        auto words = _exec_words(line.substr(start + 10));
        for(size_t i = 0; i + 1 < words.size(); ++i)
        {
            if(words[i] == option)
                return words[i + 1];
        }
        return string();
    }
    return string();
}

// Whether path is inside dir (not dir itself, and not a sibling whose name starts the same).
static bool _inside(const string& path, string dir)
{
    while(dir.size() > 1 && dir.back() == '/')
        dir.pop_back();
    return !dir.empty() && dir != "/" && path.size() > dir.size() + 1 && path.compare(0, dir.size() + 1, dir + "/") == 0;
}

string revere::service_install_refusal(const string& exe_path, const string& appdir, const string& snap)
{
    const string instead =
        " Build Revere and install it to /usr/local/revere (see \"Build from source\" in the README), then run:\n"
        "  sudo /usr/local/revere/revere --install-service";
    if(_inside(exe_path, appdir))
        return "Revere can't install its service from the AppImage: the service would run Revere from where the "
               "AppImage is mounted, and that is gone once the AppImage stops." + instead;
    if(_inside(exe_path, snap))
        return "Revere can't install its service from the Snap: a Snap can't add a system service of its own." + instead;
    return string();
}

string revere::shell_quote(const string& s)
{
    if(_plain(s, "/._+-:@,="))
        return s;
    string out = "'";
    for(char c : s)
    {
        if(c == '\'')
            out += "'\\''";
        else
            out += c;
    }
    return out + "'";
}
