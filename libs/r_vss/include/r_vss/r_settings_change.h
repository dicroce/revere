
#ifndef __r_vss_r_settings_change_h
#define __r_vss_r_settings_change_h

#include "r_disco/r_camera.h"
#include "r_utils/r_macro.h"
#include <map>
#include <string>

namespace r_vss
{

// Whether a camera's recording has to start again for the settings saved now, when it was started from `started_from`.
// Both as saved, never the recording's own copy: for a camera recorded from its smaller stream that copy has the smaller
// stream's address in it (recording_camera).
//
// No, only when nothing differs but what the recording never looks at: how long recordings are kept (the clean-up reads
// that afresh), and what revere notes about the camera by itself. Any other difference is a yes, also one in a field added
// later: the comparison names every field, so it stops compiling until somebody has decided about the new one.
R_API bool restart_for_settings(const r_disco::r_camera& started_from, const r_disco::r_camera& saved);

// What each camera's recording was last started from, or last tried to.
class r_started_from
{
public:
    void started(const r_disco::r_camera& saved) { _cameras[saved.id] = saved; }

    // True for a camera never started.
    bool differs(const r_disco::r_camera& saved) const
    {
        auto it = _cameras.find(saved.id);
        return it == _cameras.end() || restart_for_settings(it->second, saved);
    }

private:
    std::map<std::string, r_disco::r_camera> _cameras;
};

}

#endif
