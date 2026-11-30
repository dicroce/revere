#ifndef r_vss_r_plugin_setup_request_h
#define r_vss_r_plugin_setup_request_h

#include "r_vss/r_system_plugin_host.h"
#include "r_vss/r_ws_auth.h"
#include "r_http/r_server_request.h"
#include "r_http/r_server_response.h"
#include "r_utils/r_macro.h"
#include <functional>
#include <string>

namespace r_vss
{

// What the /system_plugin_setup routes need of Revere's plugins; r_ws gives it the stream keeper's.
struct plugin_setup_host
{
    std::function<std::string(const std::string&)> setup;    // a plugin's setup and state (get_plugin_setup); empty if none
    std::function<r_plugin_setup_result(const std::string&, const std::string&)> change;   // from this recorder's screens
};

// GET /system_plugin_setup?name=<plugin>: what its screens draw, {"name", "setup_api", "understood", "setup", "state"}
// (r_system_plugin_host::get_plugin_setup). Needs a valid token (401); no name is 400; a plugin that isn't loaded, or
// declares no setup, is 404.
R_API r_http::r_server_response get_system_plugin_setup(const r_http::r_server_request& request, r_ws_auth& auth, const plugin_setup_host& host);

// POST /system_plugin_setup {"name": "<plugin>", "change": {"set"|"do"|"add"|"edit"|"remove": ...}}: a change made on
// this recorder's own screens, so a setting that says "remote": false may be changed here. Checked and queued by
// r_system_plugin_host::change_plugin_setup: answers {"name", "queued": true} once queued (the plugin hears it a
// moment later, on the UI thread), or {"error"} with its status: 400 refused, 404, 409 the plugin is off, 429 too many.
// Needs a valid token (401); a body that isn't {"name": string, "change": object} is 400.
R_API r_http::r_server_response post_system_plugin_setup(const r_http::r_server_request& request, r_ws_auth& auth, const plugin_setup_host& host);

}

#endif
