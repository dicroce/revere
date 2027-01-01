#ifndef __r_storage_file_reader_h
#define __r_storage_file_reader_h

// First: on Windows it defines _WINSOCKAPI_ before <windows.h>, so nanots.h's <Windows.h> brings no winsock.h to clash
// with winsock2.h (r_socket.h) wherever this header comes first.
#include "r_utils/r_macro.h"
#include "r_storage/r_storage_file.h"
#include "r_utils/r_nullable.h"
#include "r_utils/r_blob_tree.h"
#include "nanots.h"
#include <string>
#include <vector>
#include <memory>
#include <climits>
#include <functional>
#include <stdexcept>

namespace r_storage
{

// Runs one stream's read for query(). A nanots error stops that stream's read only: it is logged with the stream's tag
// and window, and false is returned. Any other exception passes through.
R_API bool read_stream_or_warn(const char* stream_tag, int64_t start_ts, int64_t end_ts, const std::function<void()>& read);

// query(): the key frame the answer has to start from is further back than max_key_backup_bytes.
class r_storage_too_large_exception : public std::runtime_error
{
public:
    explicit r_storage_too_large_exception(const std::string& msg) : std::runtime_error(msg) {}
};

// query(): claim() refused the next frame.
class r_storage_busy_exception : public std::runtime_error
{
public:
    explicit r_storage_busy_exception(const std::string& msg) : std::runtime_error(msg) {}
};

// Which codec a stream of a recording has, followed frame by frame through one or more answers of query().
struct r_recorded_codec
{
    std::string name;
    std::string parameters;
};

// Whether the stream (video or audio) has another codec from here on than now says, which then says it. node is an
// answer of query(), for what it begins with, or one of its frames. A name that is the same with other parameters
// counts as another codec: the picture's size is in them.
R_API bool r_next_codec(r_utils::r_blob_tree& node, r_storage_media_type media_type, r_recorded_codec& now);

// The sound a clip that begins with this answer of query() has: the answer's own, or what comes later in the clip (see
// sound_until_ts). Its name is empty when there is none.
R_API r_recorded_codec r_sound_of_clip(r_utils::r_blob_tree& answer);

class r_storage_file_reader final
{
public:
    R_API r_storage_file_reader(const std::string& file_name);

    R_API r_storage_file_reader(const r_storage_file_reader&) = delete;
    R_API r_storage_file_reader(r_storage_file_reader&& other) noexcept = delete;

    R_API ~r_storage_file_reader() noexcept;

    R_API r_storage_file_reader& operator=(const r_storage_file_reader&) = delete;
    R_API r_storage_file_reader& operator=(r_storage_file_reader&& other) noexcept = delete;

    // query() returns an r_blob_tree populated with the query results (same format as original)
    //
    // The answer starts at the key frame before start_ts. A recording can begin without one (a stream joined midway, a
    // reused block): then at the first key frame before end_ts. With none there it is empty, as for a window with
    // nothing recorded: no audio alone, ahead of the first picture.
    //
    // newest_gop_past_end: a live view's first read. When start_ts is later than the newest stored video frame (the
    // recording's times trail the clock, so a window that starts a little before now holds nothing yet), the answer is
    // the newest GOP, from its key frame to the end of the video, instead of no frames. Only when that frame is at
    // most NEWEST_GOP_REACH_MS before start_ts: a camera that stopped recording earlier still answers with no frames.
    // Off, a start past the newest frame is empty, which callers that wait for new video (a live view's later chunks,
    // an export's end) rely on.
    //
    // max_key_backup_bytes: how much video the walk back from start_ts to its key frame may cover. 0 is no limit, as it
    // always was (an export needs the key frame wherever it is). The limit is in bytes, not time, because it is memory
    // that has to be bounded: a camera with a long GOP still answers. Over it, the answer starts at the first key frame
    // inside the window instead; with none there, r_storage_too_large_exception. A camera that records no key frames
    // made a live view load the recording since the start of the file.
    //
    // extend_to_ts: when the window [key frame, end_ts) holds no second key frame, read on past end_ts, up to
    // extend_to_ts, until it has one (a whole GOP). Bounded by max_key_backup_bytes too. 0 is no extension.
    //
    // claim: asked before each frame is loaded, with its size; false stops the query with r_storage_busy_exception
    // (a caller's limit on what all its queries hold at once).
    //
    // The codec can change inside the window: a camera set to record its other stream, or whose own settings changed,
    // goes on in a new piece of the recording. video_codec_name and the like at the top of the answer are those of its
    // first frame. The frame a change begins at (a key frame) has "codec_name" and "codec_parameters" of its own, which
    // hold from there on; see r_next_codec().
    //
    // An answer begins with a picture, and its sound with that picture. Where the first picture from end_ts on is a key
    // frame, the sound up to it is in this answer, a little past end_ts: a query from end_ts on begins there.
    //
    // sound_until_ts: for whoever reads a clip piece by piece and has to know with the first one what sound it will have.
    // When the answer has pictures but no sound, and sound begins after it and before sound_until_ts,
    // later_audio_codec_name and later_audio_codec_parameters say which. has_audio stays false. One search, however far
    // away the sound is. 0 doesn't look.
    R_API std::vector<uint8_t> query(r_storage_media_type media_type, int64_t start_ts, int64_t end_ts, bool newest_gop_past_end = false,
                                     int64_t max_key_backup_bytes = 0, int64_t extend_to_ts = 0,
                                     const std::function<bool(int64_t)>& claim = {}, int64_t sound_until_ts = 0);

    // How far before start_ts the newest frame may be for newest_gop_past_end to answer.
    static constexpr int64_t NEWEST_GOP_REACH_MS = 60000;

    // How far the key frame after an answer's last picture may be for the sound between them to be in it. Longer, and the
    // video has a gap there.
    static constexpr int64_t SOUND_TO_NEXT_KEY_MS = 2000;

    // The key frame of the GOP showing at ts: the key frame at or before ts.
    // Past the newest frame (by up to 5 minutes), the newest key frame; before
    // the first frame, the first frame if it is a key frame. When the recording
    // begins between two key frames, a ts in it before the first key frame gets
    // that one, if it comes within 5 minutes of ts. In a recording gap, the key frame
    // before it if the gap began at most 5 minutes before ts, else the first
    // key frame after it.
    R_API std::vector<uint8_t> query_key(r_storage_media_type media_type, int64_t ts);

    R_API std::vector<std::pair<int64_t, int64_t>> query_segments(int64_t start_ts = 0, int64_t end_ts = LLONG_MAX);

    R_API std::vector<std::pair<int64_t, int64_t>> query_blocks(int64_t start_ts = 0, int64_t end_ts = LLONG_MAX);

    // key_frame_start_times() returns an array of key frame timestamps
    R_API std::vector<int64_t> key_frame_start_times(r_storage_media_type media_type, int64_t start_ts = 0, int64_t end_ts = LLONG_MAX);

    R_API r_utils::r_nullable<int64_t> last_ts();
    // The oldest video frame's time: where what can be watched begins. A stream's blocks are reused only as that
    // stream fills new ones, and a block of audio lasts far longer than one of video (about 70 minutes), so a full
    // recording holds audio from well before its oldest video. Audio's oldest only when there's no video.
    R_API r_utils::r_nullable<int64_t> first_ts();

    // The oldest frame stored in either stream: for what frees space, which must reach the audio from before the
    // oldest video. Not where playback begins (first_ts()).
    R_API r_utils::r_nullable<int64_t> oldest_media_ts();

private:
    // Helper structure to hold frame data during merging
    struct frame_data {
        int64_t ts;
        uint8_t stream_id;
        uint32_t flags;
        std::vector<uint8_t> data;
        std::string codec_name;
        std::string codec_parameters;
    };

    // Helper method to merge video and audio frames in timestamp order
    std::vector<frame_data> _merge_frames(
        const std::vector<frame_data>& video_frames,
        const std::vector<frame_data>& audio_frames
    );

    // Helper method to find the closest previous key frame for a given timestamp
    int64_t _find_closest_key_frame(r_storage_media_type media_type, int64_t ts);

    // The codec of the piece of the recording this frame is in: into the frame, when it's not the one of the frame before.
    void _follow_codec(const std::string& metadata, r_storage_media_type media_type, std::string& last_metadata,
                       r_recorded_codec& now, frame_data& frame);

    // Helper method to extract codec information from nanots metadata
    void _extract_codec_info(const std::string& metadata, 
                           std::string& video_codec_name, std::string& video_codec_parameters,
                           std::string& audio_codec_name, std::string& audio_codec_parameters);

    std::string _file_name;
    std::unique_ptr<nanots_reader> _reader;
};

}

#endif