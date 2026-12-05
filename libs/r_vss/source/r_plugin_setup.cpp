#include "r_vss/r_plugin_setup.h"
#include "r_vss/r_plugin_manifest.h"
#include "r_utils/r_exception.h"
#include "r_utils/3rdparty/json/json.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <regex>
#include <set>

using namespace r_vss;
using namespace r_utils;
using namespace std;
using json = nlohmann::json;

namespace
{

constexpr size_t MAX_ID = 64;
constexpr size_t MAX_NAME = 200;
constexpr size_t MAX_HELP = 1000;
constexpr size_t MAX_CONFIRM = 500;
constexpr size_t MAX_TEXT = 4096;
constexpr size_t MAX_GROUP_ITEMS = 64;
constexpr size_t MAX_OPTIONS = 256;
constexpr size_t MAX_PATTERN_TEXT = 256;

[[noreturn]] void _bad(const string& what)
{
    R_STHROW(r_invalid_argument_exception, ("Plugin setup: %s", what.c_str()));
}

bool _is_id(const string& s)
{
    if(s.empty() || s.size() > MAX_ID)
        return false;
    for(char c : s)
    {
        if(!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_'))
            return false;
    }
    return true;
}

// An item id, which the plugin makes: letters, digits, "_" and "-".
bool _is_item_id(const string& s)
{
    if(s.empty() || s.size() > MAX_ID)
        return false;
    for(char c : s)
    {
        if(!(isalnum((unsigned char)c) || c == '_' || c == '-'))
            return false;
    }
    return true;
}

// Code points in s, which is valid UTF-8 (json parsing checks that).
size_t _chars(const string& s)
{
    size_t n = 0;
    for(unsigned char c : s)
    {
        if((c & 0xC0) != 0x80)
            ++n;
    }
    return n;
}

bool _has_control(const string& s)
{
    for(unsigned char c : s)
    {
        if(c < 0x20 || c == 0x7F)
            return true;
    }
    return false;
}

// Sender text in a reason (an unknown key, or an id that isn't declared): at most 64 bytes, cut on a character, and
// without control characters, so a reason stays one short line whatever was sent.
string _echo(const string& s)
{
    string out;
    for(size_t i = 0; i < s.size(); ++i)
    {
        unsigned char c = (unsigned char)s[i];
        if(c < 0x20 || c == 0x7F)
            continue;
        if(out.size() >= 64 && (c & 0xC0) != 0x80)
            return out + "...";
        out += (char)c;
    }
    return out;
}

// %XX decoded, as a server reads a query, until nothing changes: %2574oken is "token" too.
string _percent_decode(string s)
{
    for(int round = 0; round < 4; ++round)
    {
        string out;
        for(size_t i = 0; i < s.size(); ++i)
        {
            if(s[i] == '%' && i + 2 < s.size() && isxdigit((unsigned char)s[i + 1]) && isxdigit((unsigned char)s[i + 2]))
            {
                out += (char)stoi(s.substr(i + 1, 2), nullptr, 16);
                i += 2;
            }
            else
                out += s[i];
        }
        if(out == s)
            break;
        s = out;
    }
    return s;
}

r_setup_type _type_of(const string& s)
{
    if(s == "switch") return r_setup_type::switch_value;
    if(s == "choice") return r_setup_type::choice;
    if(s == "text") return r_setup_type::text;
    if(s == "secret") return r_setup_type::secret;
    if(s == "number") return r_setup_type::number;
    if(s == "group") return r_setup_type::group;
    return r_setup_type::unknown;
}

// Reads one declaration object. strict: for this minor or an earlier one, where anything unknown is malformed.
struct reader
{
    bool strict;

    void keys(const json& o, const string& where, const set<string>& allowed) const
    {
        if(!strict)
            return;
        for(auto it = o.begin(); it != o.end(); ++it)
        {
            if(allowed.count(it.key()) == 0)
                _bad(where + " has a key this revere doesn't know: \"" + it.key() + "\"");
        }
    }

    string str(const json& o, const char* key, const string& where, size_t max, bool required) const
    {
        auto it = o.find(key);
        if(it == o.end())
        {
            if(required)
                _bad(where + " has no \"" + key + "\"");
            return string();
        }
        if(!it->is_string())
            _bad(where + "'s \"" + key + "\" isn't a string");
        auto s = it->get<string>();
        if((required && s.empty()) || s.size() > max)
            _bad(where + "'s \"" + key + "\" is empty or longer than " + to_string(max) + " bytes");
        if(_has_control(s))
            _bad(where + "'s \"" + key + "\" has a control character in it");
        return s;
    }

    bool boolean(const json& o, const char* key, const string& where, bool dflt) const
    {
        auto it = o.find(key);
        if(it == o.end())
            return dflt;
        if(!it->is_boolean())
            _bad(where + "'s \"" + key + "\" isn't true or false");
        return it->get<bool>();
    }

    size_t count(const json& o, const char* key, const string& where, size_t dflt, size_t lo, size_t hi) const
    {
        auto it = o.find(key);
        if(it == o.end())
            return dflt;
        if(!it->is_number_unsigned() || it->get<uint64_t>() < lo || it->get<uint64_t>() > hi)
            _bad(where + "'s \"" + key + "\" isn't a whole number from " + to_string(lo) + " to " + to_string(hi));
        return (size_t)it->get<uint64_t>();
    }

    bool number(const json& o, const char* key, const string& where, double& out) const
    {
        auto it = o.find(key);
        if(it == o.end())
            return false;
        if(!it->is_number() || !isfinite(it->get<double>()))
            _bad(where + "'s \"" + key + "\" isn't a number");
        out = it->get<double>();
        return true;
    }

    // The type and its limits. extra: the keys the caller reads itself.
    void value(const json& o, const string& where, r_setup_value& v, const set<string>& extra, bool in_group) const
    {
        v.type_name = str(o, "type", where, MAX_ID, true);
        v.type = _type_of(v.type_name);
        set<string> allowed = extra;
        allowed.insert("type");
        switch(v.type)
        {
            case r_setup_type::switch_value:
                break;
            case r_setup_type::choice:
            {
                allowed.insert({"options", "multiple", "max"});
                auto it = o.find("options");
                if(it == o.end())
                    _bad(where + " is a choice with no \"options\"");
                if(it->is_string() && it->get<string>() == "state")
                    v.options_from_state = true;
                else if(it->is_array() && !it->empty() && it->size() <= MAX_OPTIONS)
                {
                    set<string> seen;
                    for(auto& opt : *it)
                    {
                        if(!opt.is_object())
                            _bad(where + "'s options aren't objects");
                        keys(opt, where + "'s option", {"value", "name"});
                        r_setup_option ro;
                        ro.value = str(opt, "value", where + "'s option", MAX_NAME, true);
                        ro.name = str(opt, "name", where + "'s option", MAX_NAME, true);
                        if(!seen.insert(ro.value).second)
                            _bad(where + " has the option \"" + ro.value + "\" twice");
                        v.options.push_back(ro);
                    }
                }
                else
                    _bad(where + "'s \"options\" is neither \"state\" nor a list of 1 to " + to_string(MAX_OPTIONS) + " options");
                v.multiple = boolean(o, "multiple", where, false);
                if(o.contains("max") && !v.multiple)
                    _bad(where + " has a \"max\" but isn't \"multiple\"");
                v.max_choices = count(o, "max", where, 0, 1, MAX_OPTIONS);
                break;
            }
            case r_setup_type::text:
            case r_setup_type::secret:
            {
                allowed.insert({"max", "pattern", "format"});
                v.max_length = count(o, "max", where, 256, 1, MAX_TEXT);
                v.pattern = str(o, "pattern", where, MAX_HELP, false);
                if(!v.pattern.empty())
                {
                    // std::regex backtracks, and recurses on each character in some libraries: a value it matches is
                    // kept short.
                    if(v.max_length > MAX_PATTERN_TEXT)
                        _bad(where + " has a \"pattern\", so its \"max\" is at most " + to_string(MAX_PATTERN_TEXT));
                    try
                    {
                        regex re(v.pattern, regex::ECMAScript);
                    }
                    catch(const regex_error&)
                    {
                        _bad(where + "'s \"pattern\" isn't a regular expression");
                    }
                }
                auto format = str(o, "format", where, MAX_ID, false);
                if(format == "url") v.format = r_setup_format::url;
                else if(format == "host") v.format = r_setup_format::host;
                else if(format == "address") v.format = r_setup_format::address;
                else if(!format.empty())
                {
                    if(strict)
                        _bad(where + "'s \"format\" \"" + format + "\" isn't url, host or address");
                    v.type = r_setup_type::unknown;   // a later minor's format: this revere can't check it
                }
                break;
            }
            case r_setup_type::number:
                allowed.insert({"min", "max", "step"});
                v.has_min = number(o, "min", where, v.min);
                v.has_max = number(o, "max", where, v.max);
                v.has_step = number(o, "step", where, v.step);
                if(v.has_min && v.has_max && v.min > v.max)
                    _bad(where + "'s \"min\" is more than its \"max\"");
                if(v.has_step && !(v.step > 0))
                    _bad(where + "'s \"step\" isn't more than 0");
                break;
            case r_setup_type::group:
                if(in_group)
                    _bad(where + " is a group inside a group");
                break;   // the caller reads its fields
            default:
                if(strict)
                    _bad(where + "'s type \"" + v.type_name + "\" isn't one this revere knows");
                return;   // a later minor's type: its keys aren't this revere's to check
        }
        if(v.type != r_setup_type::group)
            keys(o, where, allowed);
    }

    r_setup_scope scope(const json& o, const string& where) const
    {
        auto s = str(o, "scope", where, MAX_ID, true);
        if(s == "plugin")
            return r_setup_scope::plugin;
        if(s == "camera")
            return r_setup_scope::camera;
        _bad(where + "'s \"scope\" is \"" + s + "\", not plugin or camera");
    }

    r_setup_setting setting(const json& o, const string& where, bool in_group) const
    {
        if(!o.is_object())
            _bad(where + " isn't an object");
        r_setup_setting s;
        s.id = str(o, "id", where, MAX_ID, true);
        if(!_is_id(s.id))
            _bad(where + "'s id \"" + s.id + "\" isn't lower-case letters, digits and _");
        string w = where + " \"" + s.id + "\"";
        if(!in_group)
            s.scope = scope(o, w);
        s.name = str(o, "name", w, MAX_NAME, true);
        s.help = str(o, "help", w, MAX_HELP, false);
        s.remote = boolean(o, "remote", w, true);
        set<string> common = {"id", "name", "help", "remote"};
        if(!in_group)
            common.insert("scope");
        value(o, w, s, common, in_group);
        if(s.type == r_setup_type::group)
        {
            keys(o, w, {"id", "scope", "type", "name", "help", "remote", "max", "fields"});
            s.max_items = count(o, "max", w, 16, 1, MAX_GROUP_ITEMS);
            auto it = o.find("fields");
            if(it == o.end() || !it->is_array() || it->empty())
                _bad(w + " is a group with no \"fields\"");
            set<string> ids;
            for(auto& f : *it)
            {
                auto field = setting(f, w + "'s field", true);
                if(!ids.insert(field.id).second)
                    _bad(w + " has the field \"" + field.id + "\" twice");
                s.fields.push_back(field);
            }
        }
        return s;
    }

    r_setup_action action(const json& o, const string& where) const
    {
        if(!o.is_object())
            _bad(where + " isn't an object");
        r_setup_action a;
        a.id = str(o, "id", where, MAX_ID, true);
        if(!_is_id(a.id))
            _bad(where + "'s id \"" + a.id + "\" isn't lower-case letters, digits and _");
        string w = where + " \"" + a.id + "\"";
        keys(o, w, {"id", "scope", "name", "confirm", "danger", "remote", "value"});
        a.scope = scope(o, w);
        a.name = str(o, "name", w, MAX_NAME, true);
        a.confirm = str(o, "confirm", w, MAX_CONFIRM, false);
        a.danger = boolean(o, "danger", w, false);
        a.remote = boolean(o, "remote", w, true);
        auto it = o.find("value");
        if(it != o.end())
        {
            if(!it->is_object())
                _bad(w + "'s \"value\" isn't an object");
            a.takes_value = true;
            value(*it, w + "'s value", a.value, {}, true);
            if(a.value.type == r_setup_type::group)
                _bad(w + "'s value is a group");
        }
        return a;
    }
};

// ---- Checking a change ----

struct refused
{
    string why;
};

[[noreturn]] void _refuse(const string& why)
{
    throw refused{why};
}

bool _url_query_key_is_secret(string key)
{
    transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return (char)tolower(c); });
    static const char* words[] = {"token", "key", "secret", "pass", "pwd", "auth", "sig", "credential", "session"};
    for(auto w : words)
    {
        if(key.find(w) != string::npos)
            return true;
    }
    return false;
}

bool _is_ipv4(const string& s)
{
    static const regex re("^((25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])\\.){3}(25[0-5]|2[0-4][0-9]|1[0-9][0-9]|[1-9]?[0-9])$");
    return regex_match(s, re);
}

// Groups of 1 to 4 hex digits split by ":", none empty, the last of them possibly an IPv4 address (two
// groups' worth). How many there are, or -1 when that isn't what side is. An empty side has none.
int _ipv6_groups(const string& side, bool last)
{
    if(side.empty())
        return 0;
    int count = 0;
    size_t start = 0;
    while(true)
    {
        auto colon = side.find(':', start);
        auto g = side.substr(start, colon == string::npos ? string::npos : colon - start);
        if(last && colon == string::npos && g.find('.') != string::npos)
            return _is_ipv4(g) ? count + 2 : -1;
        if(g.empty() || g.size() > 4 || !all_of(g.begin(), g.end(), [](unsigned char c) { return isxdigit(c); }))
            return -1;
        ++count;
        if(colon == string::npos)
            return count;
        start = colon + 1;
    }
}

// Eight groups, or fewer with one "::" standing for the rest.
bool _is_ipv6(const string& s)
{
    if(s.size() < 2 || s.size() > 45)
        return false;
    auto gap = s.find("::");
    if(gap == string::npos)
        return _ipv6_groups(s, true) == 8;
    if(s.find("::", gap + 1) != string::npos)
        return false;
    int left = _ipv6_groups(s.substr(0, gap), false);
    int right = _ipv6_groups(s.substr(gap + 2), true);
    return left >= 0 && right >= 0 && left + right <= 7;
}

bool _is_hostname(const string& s)
{
    if(s.empty() || s.size() > 253)
        return false;
    static const regex label("^[A-Za-z0-9]([A-Za-z0-9-]{0,61}[A-Za-z0-9])?$");
    size_t start = 0;
    while(true)
    {
        auto dot = s.find('.', start);
        auto part = s.substr(start, dot == string::npos ? string::npos : dot - start);
        if(!regex_match(part, label))
            return false;
        if(dot == string::npos)
            return true;
        start = dot + 1;
        if(start == s.size())
            return true;   // a trailing dot
    }
}

bool _is_host(const string& s)
{
    if(s.size() > 2 && s.front() == '[' && s.back() == ']')
        return _is_ipv6(s.substr(1, s.size() - 2));
    return _is_ipv4(s) || _is_ipv6(s) || _is_hostname(s);
}

bool _is_port(const string& s)
{
    if(s.empty() || s.size() > 5 || !all_of(s.begin(), s.end(), [](unsigned char c) { return isdigit(c); }))
        return false;
    auto n = stoi(s);
    return n >= 1 && n <= 65535;
}

// A host, and an optional :port; an IPv6 address with a port is in brackets.
bool _is_address(const string& s)
{
    if(_is_host(s))
        return true;
    auto colon = s.rfind(':');
    if(colon == string::npos)
        return false;
    auto host = s.substr(0, colon);
    if(host.find(':') != string::npos && !(host.size() > 2 && host.front() == '['))
        return false;   // a bare IPv6 address, whose last group isn't a port
    return _is_host(host) && _is_port(s.substr(colon + 1));
}

// Why a URL is refused, or empty if it isn't. Never the URL itself.
string _url_problem(const string& s)
{
    static const regex scheme("^[A-Za-z][A-Za-z0-9+.-]*$");
    auto sep = s.find("://");
    if(sep == string::npos || !regex_match(s.substr(0, sep), scheme))
        return "isn't an address that starts with a scheme, as https:// does";
    if(s.find_first_of(" \\") != string::npos)
        return "has a space or a backslash in it";
    auto rest = s.substr(sep + 3);
    auto end = rest.find_first_of("/?#");
    auto authority = rest.substr(0, end);
    if(authority.find('@') != string::npos)
        return "has a login in it; the login goes in its own setting";
    if(!_is_address(authority))
        return "doesn't name a host, or its port isn't one";
    // The query's keys, and the fragment's (an OAuth-style #access_token=), each decoded as a server reads it. A token
    // in the path itself (/hooks/<token>) can't be told from a path, so it isn't caught: a plugin whose address holds
    // one declares it a secret.
    auto secret_key_in = [](const string& part) {
        size_t start = 0;
        while(start <= part.size())
        {
            auto sep = part.find_first_of("&;", start);
            auto pair = part.substr(start, sep == string::npos ? string::npos : sep - start);
            if(_url_query_key_is_secret(_percent_decode(pair.substr(0, pair.find('=')))))
                return true;
            if(sep == string::npos)
                break;
            start = sep + 1;
        }
        return false;
    };
    auto hash = s.find('#');
    auto q = s.find('?');
    if(q != string::npos && (hash == string::npos || q < hash) &&
       secret_key_in(s.substr(q + 1, hash == string::npos ? string::npos : hash - q - 1)))
        return "has what looks like a token or a password in its query; that goes in its own setting";
    if(hash != string::npos && secret_key_in(s.substr(hash + 1)))
        return "has what looks like a token or a password after its #; that goes in its own setting";
    return string();
}

// The options a choice may take now: its own, or the state's.
vector<string> _options(const r_setup_value& v, const json* options_in_state, const string& key)
{
    vector<string> out;
    if(!v.options_from_state)
    {
        for(auto& o : v.options)
            out.push_back(o.value);
        return out;
    }
    if(!options_in_state || !options_in_state->is_object())
        return out;
    auto it = options_in_state->find(key);
    if(it == options_in_state->end() || !it->is_array())
        return out;
    for(auto& o : *it)
    {
        if(o.is_object() && o.contains("value") && o["value"].is_string())
            out.push_back(o["value"].get<string>());
    }
    return out;
}

// Checks a value against its limits; name is the setting's, for the reason.
void _check_value(const r_setup_value& v, const json& value, const string& name,
                  const json* options_in_state, const string& options_key)
{
    switch(v.type)
    {
        case r_setup_type::switch_value:
            if(!value.is_boolean())
                _refuse(name + " is on or off (true or false)");
            return;
        case r_setup_type::number:
        {
            if(!value.is_number() || !isfinite(value.get<double>()))
                _refuse(name + " is a number");
            double n = value.get<double>();
            if((v.has_min && n < v.min) || (v.has_max && n > v.max))
                _refuse(name + " is out of its range");
            if(v.has_step)
            {
                double steps = (n - (v.has_min ? v.min : 0)) / v.step;
                if(fabs(steps - round(steps)) > 1e-9 * max(1.0, fabs(steps)))
                    _refuse(name + " isn't a whole number of steps");
            }
            return;
        }
        case r_setup_type::choice:
        {
            auto options = _options(v, options_in_state, options_key);
            auto is_option = [&](const json& x) {
                return x.is_string() && find(options.begin(), options.end(), x.get<string>()) != options.end();
            };
            if(!v.multiple)
            {
                if(!is_option(value))
                    _refuse(name + " isn't set to one of its options now");
                return;
            }
            if(!value.is_array())
                _refuse(name + " is a list of its options");
            size_t limit = v.max_choices ? v.max_choices : options.size();
            if(value.size() > limit)
                _refuse(name + " has more choices than it takes");
            set<string> seen;
            for(auto& x : value)
            {
                if(!is_option(x))
                    _refuse(name + " has a choice that isn't one of its options now");
                if(!seen.insert(x.get<string>()).second)
                    _refuse(name + " has the same choice twice");
            }
            return;
        }
        case r_setup_type::text:
        case r_setup_type::secret:
        {
            if(v.type == r_setup_type::secret && value.is_null())
                return;   // cleared
            if(!value.is_string())
                _refuse(name + " is text");
            auto s = value.get<string>();
            if(v.type == r_setup_type::secret && s.empty())
                _refuse(name + " is empty; to clear it, send null");
            if(_chars(s) > v.max_length)
                _refuse(name + " is longer than " + to_string(v.max_length) + " characters");
            if(_has_control(s))
                _refuse(name + " has a control character in it");
            if(!v.pattern.empty() && !s.empty())
            {
                bool match = false;
                try
                {
                    match = regex_match(s, regex(v.pattern, regex::ECMAScript));
                }
                catch(const regex_error&)
                {
                    match = false;   // too complex to match: refused
                }
                if(!match)
                    _refuse(name + " isn't in the form it takes");
            }
            if(s.empty())
                return;   // a text setting may be emptied
            if(v.format == r_setup_format::url)
            {
                auto why = _url_problem(s);
                if(!why.empty())
                    _refuse(name + " " + why);
            }
            else if(v.format == r_setup_format::host && !_is_host(s))
                _refuse(name + " isn't a host name or an IP address");
            else if(v.format == r_setup_format::address && !_is_address(s))
                _refuse(name + " isn't a host and port");
            return;
        }
        default:
            _refuse(name + " can't be changed by this revere; update it");
    }
}

string _str_key(const json& j, const char* key, bool required)
{
    auto it = j.find(key);
    if(it == j.end())
    {
        if(required)
            _refuse(string("the change has no \"") + key + "\"");
        return string();
    }
    if(!it->is_string() || it->get<string>().empty())
        _refuse(string("the change's \"") + key + "\" isn't a string");
    return it->get<string>();
}

}

const r_setup_setting* r_plugin_setup::find_setting(const string& id) const
{
    for(auto& s : settings)
    {
        if(s.id == id)
            return &s;
    }
    return nullptr;
}

const r_setup_action* r_plugin_setup::find_action(const string& id) const
{
    for(auto& a : actions)
    {
        if(a.id == id)
            return &a;
    }
    return nullptr;
}

r_plugin_setup r_vss::parse_plugin_setup(const string& setup_api, const string& setup_json)
{
    r_plugin_setup setup;
    if(!parse_plugin_api(setup_api, setup.api))
        _bad("setup_api \"" + setup_api + "\" isn't \"<major>.<minor>\"");

    json j;
    try
    {
        j = json::parse(setup_json);
    }
    catch(const exception&)
    {
        _bad("setup isn't json");
    }
    if(!j.is_object())
        _bad("setup isn't an object");
    setup.json = j.dump();

    if((setup.api >> 16) != R_PLUGIN_SETUP_API_MAJOR)
        return setup;   // another major: kept, not understood
    setup.understood = true;

    reader r {(setup.api & 0xFFFF) <= R_PLUGIN_SETUP_API_MINOR};
    r.keys(j, "setup", {"settings", "actions", "status"});

    set<string> ids;
    auto list = [&](const char* key) -> const json* {
        auto it = j.find(key);
        if(it == j.end())
            return nullptr;
        if(!it->is_array())
            _bad(string("setup's \"") + key + "\" isn't a list");
        return &*it;
    };
    if(auto settings = list("settings"))
    {
        for(auto& s : *settings)
        {
            auto setting = r.setting(s, "setting", false);
            if(!ids.insert(setting.id).second)
                _bad("the id \"" + setting.id + "\" is used twice");
            setup.settings.push_back(setting);
        }
    }
    if(auto actions = list("actions"))
    {
        for(auto& a : *actions)
        {
            auto action = r.action(a, "action");
            if(!ids.insert(action.id).second)
                _bad("the id \"" + action.id + "\" is used twice");
            setup.actions.push_back(action);
        }
    }
    auto status = j.find("status");
    if(status != j.end())
    {
        if(!status->is_object())
            _bad("setup's \"status\" isn't an object");
        r.keys(*status, "status", {"rows", "summary"});
        setup.status_rows = r.boolean(*status, "rows", "status", false);
        setup.status_summary = r.boolean(*status, "summary", "status", false);
    }
    return setup;
}

string r_setup_change::log_text() const
{
    string s = kind + " " + id;
    if(!camera.empty())
        s += " camera " + camera;
    if(!item.empty())
        s += " item " + item;
    if(!fields.empty())
    {
        s += " (";
        for(size_t i = 0; i < fields.size(); ++i)
            s += (i ? ", " : "") + fields[i];
        s += ")";
    }
    return s;
}

r_setup_change r_vss::check_setup_change(const r_plugin_setup& setup, const string& change_json, const r_setup_context& context)
{
    r_setup_change c;
    try
    {
        if(change_json.size() > R_SETUP_MAX_CHANGE_BYTES)
            _refuse("the change is more than " + to_string(R_SETUP_MAX_CHANGE_BYTES) + " bytes");
        if(!setup.understood)
            _refuse("this revere doesn't know this plugin's setup version; update revere");

        json j;
        try
        {
            j = json::parse(change_json);
        }
        catch(const exception&)
        {
            _refuse("the change isn't json");
        }
        if(!j.is_object())
            _refuse("the change isn't an object");

        for(auto k : {"set", "do", "add", "edit", "remove"})
        {
            if(j.contains(k))
            {
                if(!c.kind.empty())
                    _refuse("the change is both " + c.kind + " and " + k);
                c.kind = k;
            }
        }
        if(c.kind.empty())
            _refuse("the change isn't set, do, add, edit or remove");
        c.id = _str_key(j, c.kind.c_str(), true);

        set<string> allowed = {c.kind, "camera"};
        if(c.kind == "set" || c.kind == "add" || c.kind == "edit")
            allowed.insert("value");
        if(c.kind == "do")
            allowed.insert("value");
        if(c.kind == "edit" || c.kind == "remove")
            allowed.insert("item");
        for(auto it = j.begin(); it != j.end(); ++it)
        {
            if(allowed.count(it.key()) == 0)
                _refuse("the change has a key it can't have: \"" + _echo(it.key()) + "\"");
        }

        // What it names.
        r_setup_scope scope;
        bool remote;
        string name;
        const r_setup_setting* setting = nullptr;
        const r_setup_action* action = nullptr;
        if(c.kind == "do")
        {
            action = setup.find_action(c.id);
            if(!action)
                _refuse("the plugin has no action \"" + _echo(c.id) + "\"");
            scope = action->scope;
            remote = action->remote;
            name = action->name;
        }
        else
        {
            setting = setup.find_setting(c.id);
            if(!setting)
                _refuse("the plugin has no setting \"" + _echo(c.id) + "\"");
            bool is_group = setting->type == r_setup_type::group;
            if(c.kind == "set" ? is_group : !is_group)
                _refuse(setting->name + (is_group ? " is a group: add, edit or remove its items" : " isn't a group"));
            scope = setting->scope;
            remote = setting->remote;
            name = setting->name;
        }
        if(context.from_cloud && !remote)
            _refuse(name + " is changed on the recorder only");

        // The camera.
        auto cam = j.find("camera");
        if(scope == r_setup_scope::camera)
        {
            c.camera = _str_key(j, "camera", true);
            if(!context.camera_exists || !context.camera_exists(c.camera))
                _refuse("revere has no such camera");
        }
        else if(cam != j.end())
            _refuse(name + " is the plugin's, not a camera's");

        // Where its values and options are in the state.
        json state;
        if(!context.state_json.empty())
        {
            try
            {
                state = json::parse(context.state_json);
            }
            catch(const exception&)
            {
                state = json();
            }
        }
        const json* where = state.is_object() ? &state : nullptr;
        if(where && !c.camera.empty())
        {
            const json* found = nullptr;
            auto cams = where->find("cameras");
            if(cams != where->end() && cams->is_object())
            {
                auto it = cams->find(c.camera);
                if(it != cams->end() && it->is_object())
                    found = &*it;
            }
            where = found;
        }
        const json* options_in_state = nullptr;
        const json* values_in_state = nullptr;
        if(where)
        {
            auto o = where->find("options");
            if(o != where->end())
                options_in_state = &*o;
            auto v = where->find("values");
            if(v != where->end())
                values_in_state = &*v;
        }

        json out;
        out[c.kind] = c.id;
        if(!c.camera.empty())
            out["camera"] = c.camera;

        if(c.kind == "set")
        {
            if(!j.contains("value"))
                _refuse("the change has no \"value\"");
            _check_value(*setting, j["value"], setting->name, options_in_state, setting->id);
            out["value"] = j["value"];
        }
        else if(c.kind == "do")
        {
            if(action->takes_value)
            {
                if(!j.contains("value"))
                    _refuse(action->name + " needs a value");
                _check_value(action->value, j["value"], action->name, nullptr, string());
                out["value"] = j["value"];
            }
            else if(j.contains("value"))
                _refuse(action->name + " takes no value");
        }
        else
        {
            // A group: add, edit or remove an item.
            const json* items = nullptr;
            if(values_in_state && values_in_state->is_object())
            {
                auto it = values_in_state->find(setting->id);
                if(it != values_in_state->end() && it->is_array())
                    items = &*it;
            }
            auto item_listed = [&](const string& id) {
                if(!items)
                    return false;
                for(auto& i : *items)
                {
                    if(i.is_object() && i.contains("id") && i["id"].is_string() && i["id"].get<string>() == id)
                        return true;
                }
                return false;
            };

            if(c.kind == "edit" || c.kind == "remove")
            {
                c.item = _str_key(j, "item", true);
                if(!_is_item_id(c.item) || !item_listed(c.item))
                    _refuse(setting->name + " has no such item");
                out["item"] = c.item;
            }
            else if(items && items->size() >= setting->max_items)
                _refuse(setting->name + " has as many as it can (" + to_string(setting->max_items) + ")");

            if(c.kind != "remove")
            {
                auto v = j.find("value");
                if(v == j.end() || !v->is_object())
                    _refuse("the change's \"value\" isn't an object of fields");
                for(auto it = v->begin(); it != v->end(); ++it)
                {
                    const r_setup_setting* field = nullptr;
                    for(auto& f : setting->fields)
                    {
                        if(f.id == it.key())
                            field = &f;
                    }
                    if(!field)
                        _refuse(setting->name + " has no field \"" + _echo(it.key()) + "\"");
                    if(context.from_cloud && !field->remote)
                        _refuse(setting->name + ": " + field->name + " is changed on the recorder only");
                    _check_value(*field, it.value(), setting->name + ": " + field->name, options_in_state, setting->id + "." + field->id);
                    c.fields.push_back(field->id);
                }
                if(c.kind == "add")
                {
                    for(auto& f : setting->fields)
                    {
                        if(f.type != r_setup_type::secret && !v->contains(f.id))
                            _refuse(setting->name + ": a new one needs " + f.name);
                    }
                }
                else if(v->empty())
                    _refuse("the change edits no field");
                out["value"] = *v;
            }
        }

        c.message = out.dump();
        c.ok = true;
    }
    catch(const refused& r)
    {
        c.ok = false;
        c.error = r.why;
        c.message.clear();
    }
    return c;
}
