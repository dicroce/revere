#ifndef __r_vss_r_export_convert_h
#define __r_vss_r_export_convert_h

#include "r_vss/r_export_output.h"
#include "r_vss/r_transcode_session.h"
#include "r_av/r_muxer.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_utils/r_blob_tree.h"
#include "r_utils/r_macro.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace r_vss
{

// What an export that copies the camera's own frames can hold: a file has one video and one sound codec, each with one
// set of parameters, from start to end. A recording can go on with others: the camera was set to record its other stream,
// or its own settings were changed. Copied on, everything after that can't be watched.
class r_copied_format final
{
public:
    // Asked for each answer of r_storage_file_reader::query() and each frame in it, in order. False from where the
    // recording goes on with what the copy can't hold. Parameters that aren't in the recording count as the same.
    R_API bool holds(r_utils::r_blob_tree& node);

    // Of the largest picture seen so far, the one a change begins with included, and the highest frame rate; 0 if not
    // known. For an export that is converted instead.
    R_API uint16_t width() const { return _width; }
    R_API uint16_t height() const { return _height; }
    R_API float framerate() const { return _framerate; }

private:
    struct format
    {
        r_storage::r_recorded_codec codec;
        std::string name;
        std::vector<uint8_t> sets;
        bool goes_on_as(const std::string& next, const std::vector<uint8_t>& next_sets);
    };
    format _video, _audio;
    uint16_t _width {0};
    uint16_t _height {0};
    float _framerate {0.f};
};

// Bits per second for a converted export of this size and frame rate.
R_API uint32_t export_bitrate(uint16_t width, uint16_t height, float framerate);

// An export whose recording is converted into one stream, whatever codecs and picture sizes it has on the way. Each
// picture has the time it was recorded at; none is dropped or repeated.
class r_converted_export final
{
public:
    R_API r_converted_export(const std::string& exports_path, const std::string& file_name, uint16_t width, uint16_t height,
                             uint32_t bitrate, uint32_t framerate_num, uint32_t framerate_den, const std::string& codec);

    // The next piece of the recording, query()'s answer from start_ms on. Throws if it can't be converted: the pieces after it
    // still can. check is called before each frame, and may throw to stop.
    R_API void add(r_utils::r_blob_tree& piece, int64_t start_ms, const std::function<void()>& check);
    R_API void skipped(const std::string& why) { _output.skipped(why); }
    // Whether the file has been begun: from then on, its tracks are settled.
    R_API bool begun() const { return _output.is_open(); }

    // After the last piece. Throws when none was written, or most of the recording couldn't be decoded.
    R_API void finish();

private:
    void _write(r_utils::r_blob_tree& converted);
    void _open();

    r_export_output _output;   // before the muxer: see r_export_output
    r_av::r_muxer _muxer;
    r_transcode_session _session;
    bool _has_audio {false};
    int64_t _begins {0};
};

}

#endif
