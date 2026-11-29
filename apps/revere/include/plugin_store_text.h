#ifndef revere_plugin_store_text_h
#define revere_plugin_store_text_h

#include "r_vss/r_plugin_store.h"
#include <string>
#include <vector>

namespace revere
{

// The Plugins window's words and buttons for one entry, from r_vss::r_plugin_store: no window needed, so tested on
// their own. The web UI says the same (libs/r_vss/webui/src/utils/pluginStore.js).

enum class store_tone { neutral, ok, warning, error };

struct store_line
{
    std::string text;
    store_tone tone {store_tone::neutral};
};

enum class store_action { install, update, remove, undo, restart, open_site, view_terms, settings };

struct store_button
{
    store_action action {store_action::install};
    std::string label;
    bool primary {false};
};

// The site's domain, for a link entry ("" if the url has none).
std::string store_domain(const std::string& url);

// The line under the entry's name. release_version: the release the catalog is for.
store_line store_entry_status(const r_vss::r_store_entry& e, const std::vector<r_vss::r_store_entry>& all, const std::string& release_version);

// The buttons, in order. One step for terms: "Accept and install" is the install button itself.
std::vector<store_button> store_entry_buttons(const r_vss::r_store_entry& e, const std::vector<r_vss::r_store_entry>& all, bool can_open_settings, bool can_restart);

// What Remove does to the plugin's settings, said before it's pressed.
std::string store_remove_note(const r_vss::r_store_entry& e);

// What the network is used for, at the foot of the window.
extern const char* const store_network_note;

// The terms line under an entry that waits for them: what installing agrees to, or, for an update, that they changed.
// Empty when nothing is waiting.
std::string store_terms_note(const r_vss::r_store_entry& e);

// The notice for a removal that waits for a restart; says where to restart it when this run can't restart itself.
std::string store_restart_note(bool can_restart);

}

#endif
