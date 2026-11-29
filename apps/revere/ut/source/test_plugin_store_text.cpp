#include "test_plugin_store_text.h"
#include "plugin_store_text.h"

using namespace revere;
using namespace r_vss;
using namespace std;

REGISTER_TEST_FIXTURE(test_plugin_store_text);

namespace
{

r_store_entry _entry(const string& id, r_plugin_state state)
{
    r_store_entry e;
    e.entry.id = id;
    e.entry.name = id;
    e.state = state;
    return e;
}

vector<string> _labels(const r_store_entry& e, const vector<r_store_entry>& all, bool settings = false, bool can_restart = true)
{
    vector<string> out;
    for(const auto& b : store_entry_buttons(e, all, settings, can_restart))
        out.push_back(b.label);
    return out;
}

}

void test_plugin_store_text::test_states_and_buttons()
{
    auto fresh = _entry("a", r_plugin_state::not_installed);
    fresh.can_install = true;
    RTF_ASSERT(store_entry_status(fresh, {fresh}, "0.0.42").text == "Not installed");
    RTF_ASSERT(_labels(fresh, {fresh}) == vector<string>({"Install"}));
    fresh.needs_terms = true;
    RTF_ASSERT(_labels(fresh, {fresh}) == vector<string>({"Accept and install"}));   // one step, not a separate dialog

    auto installed = _entry("b", r_plugin_state::installed);
    installed.can_remove = true;
    RTF_ASSERT(store_entry_status(installed, {installed}, "").tone == store_tone::ok);
    RTF_ASSERT(store_entry_status(installed, {installed}, "").text == "Installed");
    installed.installed_version = "0.0.41";
    RTF_ASSERT(store_entry_status(installed, {installed}, "").text == "Installed 0.0.41");   // the web tab says the same
    RTF_ASSERT(_labels(installed, {installed}) == vector<string>({"Remove"}));
    RTF_ASSERT(_labels(installed, {installed}, true) == vector<string>({"Settings", "Remove"}));

    auto needs = _entry("c", r_plugin_state::needs_update);
    needs.can_update = true;
    needs.can_remove = true;
    RTF_ASSERT(store_entry_status(needs, {needs}, "0.0.42").text == "Not running: needs an update to 0.0.42");
    RTF_ASSERT(_labels(needs, {needs}) == vector<string>({"Update", "Remove"}));
    needs.needs_terms = true;
    needs.update_blocked = "terms";
    RTF_ASSERT(store_entry_status(needs, {needs}, "0.0.42").text == "Not running: needs an update to 0.0.42 (the terms changed)");
    RTF_ASSERT(_labels(needs, {needs}) == vector<string>({"Accept and update", "Remove"}));
    needs.update_blocked = "more";
    RTF_ASSERT(store_entry_status(needs, {needs}, "").text == "Not running: needs an update (the new version asks for more)");

    auto bad = _entry("d", r_plugin_state::failed_check);
    bad.can_install = true;
    RTF_ASSERT(store_entry_status(bad, {bad}, "").tone == store_tone::error);
    RTF_ASSERT(_labels(bad, {bad}) == vector<string>({"Reinstall"}));

    auto pending = _entry("e", r_plugin_state::removal_pending);
    pending.can_undo = true;
    RTF_ASSERT(store_entry_status(pending, {pending}, "").text == "Removed when Revere restarts");
    RTF_ASSERT(_labels(pending, {pending}) == vector<string>({"Undo", "Restart now"}));
    // Where this run can't restart itself, Restart now would strand the person: not offered.
    RTF_ASSERT(_labels(pending, {pending}, false, false) == vector<string>({"Undo"}));
    RTF_ASSERT(store_restart_note(true) == "A removal is waiting for Revere to restart.");
    RTF_ASSERT(store_restart_note(false).find("Restart it from its service") != string::npos);
}

void test_plugin_store_text::test_waiting_and_failed()
{
    auto a = _entry("a", r_plugin_state::not_installed);
    a.can_install = true;
    auto b = _entry("b", r_plugin_state::not_installed);
    b.entry.name = "Beta";
    b.installing = true;
    RTF_ASSERT(store_entry_status(b, {a, b}, "").text == "Installing...");
    RTF_ASSERT(_labels(b, {a, b}).empty());
    RTF_ASSERT(store_entry_status(a, {a, b}, "").text == "Waiting for Beta to finish");   // not an error
    RTF_ASSERT(store_entry_status(a, {a, b}, "").tone == store_tone::neutral);
    RTF_ASSERT(_labels(a, {a, b}).empty());

    auto failed = _entry("f", r_plugin_state::not_installed);
    failed.can_install = true;
    failed.error_kind = "check_failed";
    RTF_ASSERT(store_entry_status(failed, {failed}, "").text == "Didn't pass verification, nothing was installed");
    RTF_ASSERT(_labels(failed, {failed}) == vector<string>({"Try again"}));
}

void test_plugin_store_text::test_links_and_notes()
{
    auto link = _entry("ha", r_plugin_state::not_installed);
    link.entry.type = r_catalog_entry_type::link;
    link.entry.url = "https://www.home-assistant.io/integrations/x?y=1";
    RTF_ASSERT(store_domain(link.entry.url) == "www.home-assistant.io");
    RTF_ASSERT(store_entry_status(link, {link}, "").text == "Opens www.home-assistant.io");
    RTF_ASSERT(_labels(link, {link}) == vector<string>({"Open site"}));
    RTF_ASSERT(store_domain("http://insecure.example") == "");

    auto with_data = _entry("p", r_plugin_state::installed);
    with_data.entry.data = {"homekit"};
    RTF_ASSERT(store_remove_note(with_data).find("deletes its settings and saved passwords") != string::npos);
    RTF_ASSERT(store_remove_note(_entry("q", r_plugin_state::installed)).find("kept") != string::npos);

    // The terms line: what installing agrees to, but for an update only that they changed.
    auto fresh = _entry("t", r_plugin_state::not_installed);
    fresh.can_install = true;
    fresh.needs_terms = true;
    fresh.entry.terms_version = 3;
    RTF_ASSERT(store_terms_note(fresh) == "By installing it you agree to its terms (version 3).");
    auto update = _entry("u", r_plugin_state::needs_update);
    update.can_update = true;
    update.needs_terms = true;
    update.entry.terms_version = 3;
    RTF_ASSERT(store_terms_note(update) == "The terms changed (version 3).");
    RTF_ASSERT(store_terms_note(_entry("v", r_plugin_state::installed)).empty());
}
