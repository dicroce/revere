#ifndef revere_plugin_setup_ui_h
#define revere_plugin_setup_ui_h

// What the plugin pane's settings (plugin_setup_pane.h) keep between frames, in main_window_state.

#include <map>
#include <memory>
#include <string>
#include <vector>

namespace revere
{

struct setup_pane_doc;

// What the pane keeps between frames: what is being typed, what each change came to, the question asked, the group
// form. Keyed "<camera>:<id>". A new plugin's selection starts afresh.
struct plugin_setup_ui
{
    std::string plugin;
    std::string doc_text;                              // the last setup read, and it parsed (parsed again only when it changes)
    std::shared_ptr<setup_pane_doc> doc;
    std::map<std::string, std::string> text;           // typed and not yet taken by the plugin; absent: its value shows
    std::map<std::string, std::vector<std::string>> picks;   // a multiple choice being picked
    std::map<std::string, double> sent_at;             // typed values sent: dropped once the plugin has had time to take them,
    std::map<std::string, std::string> sent_text;      // unless the field was typed in again since (then it's a new draft)
    std::map<std::string, std::string> note;           // "Sent." or revere's reason
    std::map<std::string, bool> note_bad;
    std::string asking;                                // the inline question showing: "<key>|<what>"
    std::string form;                                  // the group whose form is open, by key; empty for none
    std::string form_item;                             // the item it edits; empty for a new one
    std::map<std::string, std::string> form_text;      // its fields as typed
    std::map<std::string, bool> form_switch;
    std::map<std::string, std::vector<std::string>> form_picks;
    bool scroll_to {false};
    // Where each control was drawn in the last frame, "<key>|<label>" -> its centre, so a test can drive the pane
    // headless (ImGui 1.88 can't press an item by its id). It's filled every frame in the app too: a few dozen entries
    // for the selected plugin, starting afresh when another is selected.
    std::map<std::string, std::pair<float, float>> where;                            // open_plugin_settings: scroll the pane into view once
};

}

#endif
