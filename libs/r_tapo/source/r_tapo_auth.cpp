#include "r_tapo/r_tapo_auth.h"
#include "r_utils/r_md5.h"
#include "r_utils/r_sha256.h"
#include "r_utils/r_string_utils.h"
#include <cctype>
#include <cstdio>

using namespace std;
using namespace r_utils;
using namespace r_tapo;

namespace
{

string upper(string s)
{
    for(auto& c : s)
        c = (char)toupper((unsigned char)c);
    return s;
}

string md5_hex(const string& s)
{
    r_md5 h;
    h.update((const uint8_t*)s.data(), s.size());
    h.finalize();
    return h.get_as_string();
}

string sha256_hex(const string& s)
{
    r_sha256 h;
    h.update((const uint8_t*)s.data(), s.size());
    h.finalize();
    uint8_t out[32];
    h.get(out);
    string hex;
    char b[3];
    for(auto v : out)
    {
        snprintf(b, sizeof(b), "%02x", v);
        hex += b;
    }
    return hex;
}

}

r_tapo_hashes r_tapo::tapo_hashes(const string& cloud_password)
{
    r_tapo_hashes h;
    h.sha256 = upper(sha256_hex(cloud_password));
    h.md5 = upper(md5_hex(cloud_password));
    return h;
}

bool r_tapo::is_tapo_hash(const string& s, size_t n)
{
    if(s.size() != n)
        return false;
    for(auto c : s)
        if(!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F')))
            return false;
    return true;
}

map<string, string> r_tapo::digest_params(const string& challenge)
{
    map<string, string> p;
    size_t i = challenge.find(' ');
    while(i != string::npos && i < challenge.size())
    {
        while(i < challenge.size() && (challenge[i] == ' ' || challenge[i] == ','))
            ++i;
        auto eq = challenge.find('=', i);
        if(eq == string::npos)
            break;
        auto name = r_string_utils::to_lower(r_string_utils::strip(challenge.substr(i, eq - i)));
        string value;
        i = eq + 1;
        if(i < challenge.size() && challenge[i] == '"')
        {
            auto close = challenge.find('"', i + 1);
            if(close == string::npos)
                close = challenge.size();
            value = challenge.substr(i + 1, close - i - 1);
            i = close + 1;
        }
        else
        {
            auto comma = challenge.find(',', i);
            if(comma == string::npos)
                comma = challenge.size();
            value = r_string_utils::strip(challenge.substr(i, comma - i));
            i = comma;
        }
        p[name] = value;
    }
    return p;
}

string r_tapo::tapo_digest_password(const r_tapo_hashes& hashes, const map<string, string>& challenge)
{
    auto et = challenge.find("encrypt_type");
    return (et != challenge.end() && et->second == "3") ? hashes.sha256 : hashes.md5;
}

string r_tapo::digest_authorization(const string& user,
                                    const string& password,
                                    const map<string, string>& challenge,
                                    const string& method,
                                    const string& uri,
                                    uint32_t nc,
                                    const string& cnonce)
{
    auto get = [&](const char* k) { auto f = challenge.find(k); return f == challenge.end() ? string() : f->second; };
    auto realm = get("realm"), nonce = get("nonce"), qop = get("qop"), opaque = get("opaque");
    auto ha1 = md5_hex(user + ":" + realm + ":" + password);
    auto ha2 = md5_hex(method + ":" + uri);
    string v = "Digest username=\"" + user + "\", realm=\"" + realm + "\", nonce=\"" + nonce + "\", uri=\"" + uri + "\"";
    if(qop.find("auth") != string::npos)
    {
        char ncs[9];
        snprintf(ncs, sizeof(ncs), "%08x", nc);
        auto response = md5_hex(ha1 + ":" + nonce + ":" + ncs + ":" + cnonce + ":auth:" + ha2);
        v += ", qop=auth, nc=" + string(ncs) + ", cnonce=\"" + cnonce + "\", response=\"" + response + "\"";
    }
    else v += ", response=\"" + md5_hex(ha1 + ":" + nonce + ":" + ha2) + "\"";
    if(!opaque.empty())
        v += ", opaque=\"" + opaque + "\", algorithm=MD5";
    return v;
}
