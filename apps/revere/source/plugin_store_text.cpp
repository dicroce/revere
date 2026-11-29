#include "plugin_store_text.h"
#include <algorithm>

using namespace r_vss;
using namespace std;

namespace revere
{

const char* const store_network_note = "Revere checks the plugin list only when this window is open, and when an installed plugin needs an update at start.";

string store_domain(const string& url)
{
    const string https = "https://";
    if(url.compare(0, https.size(), https) != 0)
        return string();
    auto rest = url.substr(https.size());
    return rest.substr(0, rest.find_first_of("/?#:"));
}

static string _installing_elsewhere(const r_store_entry& e, const vector<r_store_entry>& all)
{
    for(const auto& o : all)
        if(o.installing && o.entry.id != e.entry.id)
            return o.entry.name;
    return string();
}

store_line store_entry_status(const r_store_entry& e, const vector<r_store_entry>& all, const string& release_version)
{
    if(e.installing)
        return {"Installing...", store_tone::neutral};
    if(e.entry.type == r_catalog_entry_type::link)
    {
        auto domain = store_domain(e.entry.url);
        return {"Opens " + (domain.empty() ? string("a website") : domain), store_tone::neutral};
    }
    switch(e.state)
    {
        case r_plugin_state::installed:
            return {e.installed_version.empty() ? string("Installed") : "Installed " + e.installed_version, store_tone::ok};
        case r_plugin_state::needs_update:
        {
            string text = "Not running: needs an update";
            if(!release_version.empty())
                text += " to " + release_version;
            if(e.update_blocked == "terms")
                text += " (the terms changed)";
            else if(e.update_blocked == "more")
                text += " (the new version asks for more)";
            return {text, store_tone::warning};
        }
        case r_plugin_state::failed_check:
            return {"Not running: it didn't pass its check", store_tone::error};
        case r_plugin_state::removal_pending:
            return {"Removed when Revere restarts", store_tone::warning};
        case r_plugin_state::not_installed:
            break;
    }
    if(!e.error_kind.empty())
        return {store_error_text(e.error_kind), store_tone::error};
    auto other = _installing_elsewhere(e, all);
    if(!other.empty())
        return {"Waiting for " + other + " to finish", store_tone::neutral};
    return {"Not installed", store_tone::neutral};
}

vector<store_button> store_entry_buttons(const r_store_entry& e, const vector<r_store_entry>& all, bool can_open_settings, bool can_restart)
{
    vector<store_button> out;
    if(e.installing)
        return out;
    if(e.entry.type == r_catalog_entry_type::link)
    {
        out.push_back({store_action::open_site, "Open site", true});
        return out;
    }
    const bool waiting = !_installing_elsewhere(e, all).empty();
    if(e.can_install && !waiting)
    {
        const bool failed_check = e.state == r_plugin_state::failed_check;
        string label = e.needs_terms ? "Accept and install" : failed_check ? "Reinstall" : !e.error_kind.empty() ? "Try again" : "Install";
        out.push_back({store_action::install, label, true});
    }
    if(e.can_update && !waiting)
        out.push_back({store_action::update, e.needs_terms ? "Accept and update" : !e.error_kind.empty() ? "Try again" : "Update", true});
    if(e.can_undo)
    {
        out.push_back({store_action::undo, "Undo", true});
        if(can_restart)
            out.push_back({store_action::restart, "Restart now", false});
    }
    if(e.state == r_plugin_state::installed && can_open_settings)
        out.push_back({store_action::settings, "Settings", false});
    if(e.can_remove)
        out.push_back({store_action::remove, "Remove", false});
    return out;
}

string store_remove_note(const r_store_entry& e)
{
    return e.entry.data.empty() ? "Its settings are kept if you install it again."
                                : "Removing it deletes its settings and saved passwords when Revere restarts. Undo keeps them.";
}

string store_terms_note(const r_store_entry& e)
{
    if(!e.needs_terms)
        return string();
    if(e.can_update)
        return "The terms changed (version " + to_string(e.entry.terms_version) + ").";
    if(e.can_install)
        return "By installing it you agree to its terms (version " + to_string(e.entry.terms_version) + ").";
    return string();
}

string store_restart_note(bool can_restart)
{
    return can_restart ? "A removal is waiting for Revere to restart."
                       : "A removal is waiting for Revere to restart. Restart Revere yourself to finish.";
}

}
