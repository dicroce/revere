#ifndef __r_vss_r_transcode_session_h
#define __r_vss_r_transcode_session_h

#include "r_av/r_video_decoder.h"
#include "r_av/r_video_encoder.h"
#include "r_av/r_audio_decoder.h"
#include "r_av/r_audio_encoder.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_utils/r_blob_tree.h"
#include "r_utils/r_macro.h"
#include <chrono>
#include <cstdint>
#include <deque>
#include <exception>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace r_vss
{

// A recording being transcoded over several GET /transcode requests, one window of it each. The decoder and encoder
// live as long as the session, so the windows join up.
struct r_transcode_session
{
    uint16_t output_width;
    uint16_t output_height;
    uint32_t bitrate;
    uint32_t framerate_num;
    uint32_t framerate_den;

    std::string output_codec_name;

    // For an export, whose windows are all asked for, one after the other: each picture once, at the time it was recorded
    // at, and finish() for the last ones. Decoder and encoder run on from window to window, so that pictures recorded in
    // another order than they're shown in stay in order where two windows meet.
    // Otherwise every window stands alone, with framerate_num / framerate_den pictures a second, some dropped or repeated.
    bool as_recorded = false;

    // What the recording has at the point the session has reached, and the decoder for it. Both change on the way when
    // the camera went on with its other stream, say; what comes out stays one stream.
    r_storage::r_recorded_codec video_codec;
    std::unique_ptr<r_av::r_video_decoder> decoder;
    std::unique_ptr<r_av::r_video_encoder> encoder;
    // Given to this encoder, and got from it: some hold their last pictures back.
    size_t encoder_pictures = 0;
    size_t encoder_packets = 0;
    std::vector<uint8_t> encoder_header; // its extradata when it opened
    // For libx264 alone, which would hold back about 40 pictures. (Tests take it away, for an encoder that does.)
    std::string encoder_tune = "zerolatency";
    bool codec_initialized = false;
    std::string output_video_codec_params;

    // Audio transcoding state
    r_storage::r_recorded_codec audio_codec;
    std::unique_ptr<r_av::r_audio_decoder> audio_decoder;
    std::unique_ptr<r_av::r_audio_encoder> audio_encoder;
    std::vector<std::vector<float>> audio_channel_buffers; // per-channel sample accumulation
    bool audio_initialized = false;      // settled by the first window that has a recording: with its sound, or without any
    bool sound_left_out = false;         // the log says so
    bool sound_given = false;            // any at all, in a window so far
    int audio_channels = 0;
    int audio_sample_rate = 0;
    int64_t audio_pts = 0;
    int64_t audio_first_ts = -1;  // abs ms timestamp of first audio input packet
    int64_t audio_last_ts = -1;   // and of the newest
    bool audio_too_much = false;  // sound is being left out until the clip is back in time
    std::string output_audio_codec_params;

    // Target output audio params (0 = use source values)
    int target_audio_sample_rate = 0;
    int target_audio_channels = 0;

    // Guarded by _sessions_mutex (eviction reads it), not by mtx.
    std::chrono::steady_clock::time_point last_used;

    // Framerate resampling state (persists across chunked transcode calls)
    int64_t next_pts = -1;        // current position in encoder timebase units
    int64_t first_ts = -1;        // ms timestamp of first video frame (for relative PTS)
    std::map<int64_t, int64_t> recorded_ts; // as_recorded: the times of the pictures the encoder has, by their place in the clip
    int64_t newest_ts = -1;       // as_recorded: of the newest picture given to the encoder
    int64_t newest_in = -1;       // as_recorded: of the newest video frame given to the decoder
    int64_t begins_ms = -1;       // as_recorded: where the first window begins
    bool partway = false;         // the last window failed: the next begins with a new decoder
    size_t video_in = 0;          // frames given to the decoder and pictures it gave, for transcode_mostly_failed():
    size_t video_decoded = 0;     // of the window, or as_recorded of all of them

    // Pictures the decoder gave, and the times they were recorded at: see transcode().
    std::deque<std::shared_ptr<std::vector<uint8_t>>> waiting;
    std::multiset<int64_t> waiting_times;

    // Converted and not given out yet. as_recorded: also from a window that failed partway, since the pictures after it are
    // built on those, and the first sound until the first picture is there, since what comes first may be the picture.
    struct out_frame { r_storage::r_storage_media_type type; int64_t ts; bool key; std::vector<uint8_t> data; };
    std::vector<out_frame> out_frames;
    bool picture_given = false;
    std::shared_ptr<std::vector<uint8_t>> last_decoded_frame; // last YUV frame for duplication

    // Held for a whole /transcode of this session, so its decoder and encoder
    // see one window at a time. Other sessions don't wait on it.
    std::mutex mtx;

    // Transcodes one window: in_bt is r_storage_file_reader::query()'s answer for it, which begins at the key frame at
    // or before start_ms. Returns the same kind of blob tree. check is called before each frame, and may throw to stop.
    // Every picture of the window is in it, with the sound, in the order of their times. The last sound, less than 0.1 s,
    // can come with the next window. as_recorded: so can the last few pictures, and after a window that failed what had
    // been converted of it.
    R_API r_utils::r_blob_tree transcode(r_utils::r_blob_tree& in_bt, int64_t start_ms, const std::function<void()>& check);

    // as_recorded: the pictures and the sound still held after the last window.
    R_API r_utils::r_blob_tree finish();

    std::unique_ptr<r_av::r_video_encoder> open_encoder() const;

    // For video_codec and audio_codec as they are now. A decoder that can't be opened leaves none, and throws: the next
    // window tries again, rather than going on with the one for the codec before.
    void open_video_decoder();
    void open_audio_decoder();

    // The same, but sound never costs the pictures: what can't be converted is left out, up to where the recording goes
    // on with other sound.
    void change_sound();
    void leave_sound_out(const std::exception& why);

    r_utils::r_blob_tree _transcode(r_utils::r_blob_tree& in_bt, int64_t start_ms, const std::function<void()>& check, bool last);
};

// The first NAL unit of a type in an Annex-B H.264 bitstream, with its start code. Empty if there is none.
R_API std::vector<uint8_t> extract_annexb_nalu(const uint8_t* data, size_t size, uint8_t target_type);

}

#endif
