#ifndef __revere_streams_state_h
#define __revere_streams_state_h

#include "r_disco/r_camera.h"
#include "r_disco/r_substream.h"
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

namespace revere
{

// The Streams section of a camera's properties: what the camera uses now, the
// smaller streams it could use instead, and what Save will write. Worker
// threads (asking the camera) write it while the dialog draws it, so all of it
// is under `m`.
struct streams_state
{
    struct candidate
    {
        std::string token;
        std::string title;  // e.g. "H.264 \xC2\xB7 640 \xC3\x97 480"
    };

    std::mutex m;
    // Bumped each time the dialog opens; a worker started for an earlier one drops its result.
    uint64_t generation {0};
    // The camera can be asked over ONVIF (a camera added by its RTSP address can't).
    bool onvif {false};
    // The recording (main) stream, e.g. "H.264 \xC2\xB7 2560 \xC3\x97 1920"; empty until known.
    std::string recording;
    // The list of smaller streams is coming / a check of the camera is running.
    bool loading {false};
    bool working {false};
    std::vector<candidate> candidates;
    // The list couldn't be had, so an empty one doesn't mean the camera has no smaller stream.
    bool list_failed {false};
    // The substream fields as Save will write them.
    r_disco::r_camera sub;
    bool changed {false};
    // Why the smaller stream in use isn't recorded, or that it isn't (r_stream_status: sub_file_note, else
    // sub_missing_note); or "".
    std::string not_recorded_note;
    // A setup started by choosing "Record from: Smaller stream" (op "set_up"), and what was there before it, so that
    // choosing the main stream again undoes it (op "undo"). `attempt` is bumped to drop a check still running.
    bool set_up_for_record {false};
    r_disco::r_camera before;
    bool before_changed {false};
    uint64_t attempt {0};
};

// Before a click in the Streams section is acted on; the caller holds `m`.
inline void streams_note_click(streams_state& s, const std::string& op)
{
    if(op == "undo")
    {
        if(s.set_up_for_record)
        {
            ++s.attempt;
            r_disco::substream_copy(s.before, s.sub);
            s.changed = s.before_changed;
            s.working = false;
        }
        s.set_up_for_record = false;
        return;
    }
    // Where motion is found is a setting of the stream, not a choice of stream: it leaves the setup undoable.
    if(op == "analysis")
        return;
    s.set_up_for_record = op == "set_up";
    if(s.set_up_for_record)
    {
        r_disco::substream_copy(s.sub, s.before);
        s.before_changed = s.changed;
    }
}

}

#endif
