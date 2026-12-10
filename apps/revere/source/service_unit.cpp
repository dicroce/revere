#include "service_unit.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <sstream>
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

string revere::service_unit_text(const string& exe_path, const string& data_dir, const string& secret_dir, const string& user)
{
    auto exe = systemd_quote_program(exe_path), data = systemd_quote(data_dir), secret = systemd_quote(secret_dir);
    if(exe.empty() || data.empty() || secret.empty())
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
        "Restart=always\n"
        "RestartSec=3\n"
        "\n"
        "[Install]\n"
        "WantedBy=multi-user.target\n";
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
