#include "r_vss/r_plugin_setup_request.h"
#include "r_vss/r_web_password.h"
#include "r_http/r_http_exception.h"
#include "r_utils/3rdparty/json/json.h"

using namespace r_vss;
using namespace r_http;
using namespace std;
using json = nlohmann::json;

namespace
{

r_server_response _reply(const string& body, status_code code = response_ok)
{
    r_server_response response;
    if(code != response_ok)
        response.set_status_code(code);
    response.set_content_type("text/json");
    response.set_body(body);
    return response;
}

r_server_response _error(status_code code, const string& message)
{
    return _reply(json{{"error", message}}.dump(), code);
}

void _require_token(const r_server_request& request, r_ws_auth& auth)
{
    auto token = r_web_password::request_token(request);
    if(token.is_null() || !auth.valid(token.value()))
        R_STHROW(r_http_401_exception, ("Unauthorized."));
}

status_code _code(int status)
{
    switch(status)
    {
    case 404: return response_not_found;
    case 409: return response_conflict;
    case 429: return response_too_many_requests;
    default: return response_bad_request;
    }
}

}

r_server_response r_vss::get_system_plugin_setup(const r_server_request& request, r_ws_auth& auth, const plugin_setup_host& host)
{
    _require_token(request, auth);
    auto args = request.get_uri().get_get_args();
    auto name = args.find("name");
    if(name == args.end() || name->second.empty())
        return _error(response_bad_request, "Expected ?name=<plugin>.");
    auto setup = host.setup(name->second);
    if(setup.empty())
        return _error(response_not_found, "No plugin with a setup by that name.");
    return _reply(setup);
}

r_server_response r_vss::post_system_plugin_setup(const r_server_request& request, r_ws_auth& auth, const plugin_setup_host& host)
{
    _require_token(request, auth);
    auto req = json::parse(request.get_body_as_string(), nullptr, false);
    if(!req.is_object() || !req.contains("name") || !req["name"].is_string() || !req.contains("change") || !req["change"].is_object())
        return _error(response_bad_request, "Expected {\"name\": ..., \"change\": {...}}.");
    auto name = req["name"].get<string>();
    auto r = host.change(name, req["change"].dump());
    if(!r.queued)
        return _error(_code(r.status), r.error);
    return _reply(json{{"name", name}, {"queued", true}}.dump());
}
