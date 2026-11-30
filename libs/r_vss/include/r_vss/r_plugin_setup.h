#ifndef _r_vss_r_plugin_setup_h
#define _r_vss_r_plugin_setup_h

#include "r_utils/r_macro.h"
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace r_vss
{

// A plugin's setup declaration: what can be set on it, the buttons it has and what it reports. It's in the
// plugin's signed manifest, under "setup", with
// "setup_api": "<major>.<minor>" beside it, so nothing but the release that signed the plugin decides what the
// plugin may be told to do. revere checks every change against it before the plugin hears of it
// (check_setup_change()), whether it came from the recorder's own screens or from the cloud.
//
//   {"setup_api": "1.0",
//    "setup": {
//      "settings": [
//        {"id": "broker", "scope": "plugin", "type": "text", "format": "url", "name": "Broker address",
//         "max": 300, "remote": false, "help": "..."},
//        {"id": "mode", "scope": "camera", "type": "choice", "name": "Apple Home", "options": "state"}],
//      "actions": [
//        {"id": "unpair", "scope": "camera", "name": "Remove from Apple Home", "confirm": "...", "danger": true}],
//      "status": {"rows": true, "summary": true}}}
//
// Settings: "id", "scope" ("plugin" or "camera"), "type", "name", and optionally "help" and "remote" (default
// true; false means only the recorder's own screens may change it, never the cloud). By type:
//   "switch": a bool.
//   "choice": "options", either a list [{"value", "name"}] or "state" (the plugin lists them in its state, below);
//             "multiple": true makes the value an array of option values (none, one or several, no repeats, at
//             most "max", which defaults to the number of options). An empty array means none.
//   "text":   "max" characters (default 256, at most 4096), an optional "pattern" (an ECMAScript regex the whole
//             value must match; keep it simple, as std::regex backtracks, and with one "max" is at most 256) and an
//             optional "format": "url" (scheme://host[:port][/...], refused with a login in it, or a key in its
//             query or after its # that looks like a token or a password, however it's percent-encoded; a token in
//             the path can't be told from a path, so an address that holds one is a secret), "host" (a name or an
//             IP address) or "address" (a host and an optional port).
//   "secret": as text, but write-only: the value is never shown, kept in state or logged. Its value in a change
//             is a string, or null to clear it.
//   "number": optional "min", "max" and "step" (a value is min, or 0 without one, plus a whole number of steps).
//   "group":  a repeatable set of "fields" (settings of the types above, without "scope": they take the group's),
//             at most "max" items (default 16, at most 64). A group can't hold a group.
// Actions: "id", "scope", "name", optionally "confirm" (the question asked first), "danger", "remote" (as a
// setting's) and "value" (the limits of the one value it takes: {"type", ...} as a setting has them).
// "status": {"rows", "summary"}, bools: whether the plugin's state has rows and a summary line.
//
// Ids are lower-case letters, digits and "_", 1 to 64 of them, and are for good: settings and actions share
// one set of ids, a group's fields have their own. Names are 1 to 200 bytes, help 1000, a question 500.
//
// Where the current values and options are, in the plugin's state (set_plugin_state, version 2):
//   {"v": 2, "values": {"<id>": ...}, "options": {"<id>": [{"value", "name", ...}]},
//    "cameras": {"<camera id>": {"values": {...}, "options": {...}}}}
// A camera setting's are under its camera. A group's items are its value, [{"id", "label", "summary", ...}],
// and a choice field of a group with options from state has them under "<group id>.<field id>".
//
// Versions: a declaration for a setup_api major revere doesn't know is kept but not understood: screens show the
// plugin's status only, and every change is refused. One for a later minor may have types and keys this revere
// doesn't know: an unknown type is kept as unknown (shown by name, never changed) and unknown keys are skipped.
// For this major and minor or an earlier one, anything unknown makes the declaration malformed.
//
// No declaration, no checks: a plugin with no manifest beside it, or one that can't be read or isn't a JSON object,
// loads with no setup (read_plugin_setup(), r_plugin_manifest.h). It has no settings screens, and what it's sent
// passes to it as it did before there were declarations, unchecked. A build that requires signed plugins has checked
// the manifest before loading, so this is only so where unsigned plugins load. A plugin that wants its changes
// checked has to ship its declaration.

#define R_PLUGIN_SETUP_API_MAJOR 1
#define R_PLUGIN_SETUP_API_MINOR 0
#define R_PLUGIN_SETUP_API_VERSION ((uint32_t)(R_PLUGIN_SETUP_API_MAJOR) << 16 | (uint32_t)(R_PLUGIN_SETUP_API_MINOR))

// The most a change may be, in bytes of its JSON text.
constexpr size_t R_SETUP_MAX_CHANGE_BYTES = 4096;

enum class r_setup_scope { plugin, camera };
enum class r_setup_type { switch_value, choice, text, secret, number, group, unknown };
enum class r_setup_format { none, url, host, address };

struct r_setup_option
{
    std::string value;
    std::string name;
};

// The limits of one value: a setting's, a group field's, or the one an action takes.
struct r_setup_value
{
    r_setup_type type {r_setup_type::unknown};
    std::string type_name;                 // as declared: "switch", "choice", ..., or a later minor's type

    // choice
    bool options_from_state {false};
    std::vector<r_setup_option> options;   // when not from state
    bool multiple {false};
    size_t max_choices {0};                // multiple: 0 for the number of options

    // text and secret
    size_t max_length {256};               // in characters (code points)
    std::string pattern;
    r_setup_format format {r_setup_format::none};

    // number
    bool has_min {false}, has_max {false}, has_step {false};
    double min {0}, max {0}, step {0};
};

struct r_setup_setting : r_setup_value
{
    std::string id;
    r_setup_scope scope {r_setup_scope::plugin};
    std::string name;
    std::string help;
    bool remote {true};

    // group
    size_t max_items {16};
    std::vector<r_setup_setting> fields;
};

struct r_setup_action
{
    std::string id;
    r_setup_scope scope {r_setup_scope::plugin};
    std::string name;
    std::string confirm;
    bool danger {false};
    bool remote {true};
    bool takes_value {false};
    r_setup_value value;
};

struct r_plugin_setup
{
    uint32_t api {0};               // setup_api, packed as R_PLUGIN_SETUP_API_VERSION packs it
    bool understood {false};        // its major is this revere's: its settings and actions are read
    std::vector<r_setup_setting> settings;
    std::vector<r_setup_action> actions;
    bool status_rows {false};
    bool status_summary {false};
    std::string json;               // the "setup" object as the manifest has it, compact, for screens to draw

    R_API const r_setup_setting* find_setting(const std::string& id) const;
    R_API const r_setup_action* find_action(const std::string& id) const;
};

// The manifest's "setup_api" (a "<major>.<minor>" string) and "setup" (an object). Throws
// r_invalid_argument_exception when the declaration is malformed (see above), naming what is wrong.
R_API r_plugin_setup parse_plugin_setup(const std::string& setup_api, const std::string& setup_json);

// What check_setup_change() is checked against.
struct r_setup_context
{
    std::string state_json;                                    // the plugin's current state; empty for none
    std::function<bool(const std::string&)> camera_exists;     // whether revere has this camera
    bool from_cloud {true};                                    // came through revere_cloud, not the recorder's own screens
};

// One change, as the recorder's screens and the cloud send it:
//   {"set": "<id>", "camera"?: "<camera id>", "value": <value>}     a setting
//   {"do": "<id>", "camera"?, "value"?}                             an action
//   {"add": "<group id>", "camera"?, "value": {<field>: ...}}       a group's new item: every field but secrets
//   {"edit": "<group id>", "camera"?, "item": "<item id>", "value": {<fields that changed>}}
//   {"remove": "<group id>", "camera"?, "item": "<item id>"}
struct r_setup_change
{
    bool ok {false};
    std::string error;      // why it was refused, for the person and the log; never holds a value
    std::string kind;       // "set", "do", "add", "edit" or "remove"
    std::string id;         // the setting's, action's or group's
    std::string camera;
    std::string item;
    std::vector<std::string> fields;   // add and edit: the fields it sets
    std::string message;    // when ok: what the plugin's system_plugin_action is given, the change written again
                            // with only the keys above
    // What a log may say of it: the kind, the id, the camera, the item and the fields' ids. Never a value.
    R_API std::string log_text() const;
};

// Whether a change may go to the plugin: it parses, is under R_SETUP_MAX_CHANGE_BYTES, has only the keys
// above; it names a declared setting, action or group whose type this revere knows; a camera id is given for
// a camera's and only then, and the camera is one revere has; it isn't from the cloud when the setting, action
// or field says "remote": false; and the value has the declared type and limits, and for a choice is among the
// options now (the declared ones, or the state's). An item to edit or remove is one the state lists, and an add
// doesn't take a group past its max. A remove from the cloud is checked against the group's "remote" only: taking
// an item away sends nothing anywhere new, and its fields' "remote": false still keeps the cloud from adding one or
// changing where one points. A reason may quote an undeclared key or id that was sent, cut to 64 bytes and without
// control characters.
R_API r_setup_change check_setup_change(const r_plugin_setup& setup, const std::string& change_json, const r_setup_context& context);

}

#endif
