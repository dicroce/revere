#ifndef __revere_camera_stop_text_h
#define __revere_camera_stop_text_h

#include <cstdint>
#include <functional>
#include <string>

// What the desktop app says about a stopped camera (r_disco r_camera::stopped, stopped_by, stopped_at_ms), and what
// its Stop confirmation says: the same sentences as the web UI's and the apps'.

namespace revere
{

inline const char* STOP_CONFIRM_LINES[] = {
    "It stops recording until you start it again, even after Revere restarts.",
    "Its video is kept as long as you chose to keep it.",
};

// Who stopped it, in words: "desktop" is this app, on the recorder itself; a stop from the Revere app arrives
// through the cloud plugin.
inline std::string stopped_by_words(const std::string& by)
{
    if(by == "desktop")
        return "someone at this computer";
    if(by == "person")
        return "someone signed in to the web UI";
    if(by == "agent")
        return "this appliance's agent";
    if(by == "plugin")
        return "a plugin (such as Revere Cloud)";
    return std::string();
}

// "Stopped by <who> on <when>. Start it to record again." `time_text` turns ms since the epoch into the local time.
inline std::string stopped_notice(const std::string& by, int64_t at_ms, const std::function<std::string(int64_t)>& time_text)
{
    const auto who = stopped_by_words(by);
    const auto when = at_ms > 0 ? time_text(at_ms) : std::string();
    std::string line = "Stopped";
    if(!who.empty())
        line += " by " + who;
    if(!when.empty())
        line += " on " + when;
    return line + ". Start it to record again.";
}

}

#endif
