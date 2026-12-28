
#ifndef r_codec_r_video_decoder_h
#define r_codec_r_video_decoder_h

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libswscale/swscale.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixfmt.h>
}

#include "r_av/r_codec_state.h"
#include "r_av/r_failure_run.h"
#include "r_av/r_hw_accel.h"
#include "r_utils/r_macro.h"
#include <vector>
#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>

namespace r_av
{

// Note: This model where we keep previously caches scaler states around and then clear
// them at the end might need to change. If an app resized constantly it would be effectively
// a memory leak (not technically one because at decoder cleanup they would be destroyed).
struct r_scaler_state
{
    AVPixelFormat input_format;
    uint16_t input_width;
    uint16_t input_height;
    AVPixelFormat output_format;
    uint16_t output_width;
    uint16_t output_height;
};

R_API bool operator<(const r_scaler_state& lhs, const r_scaler_state& rhs);

// Frames lost before they reached the decoder (see r_h264_frame_num_tracker).
struct r_decoder_gap_stats
{
    uint64_t gaps {0};              // times frame_num skipped
    uint64_t hidden_pictures {0};   // pictures not output while waiting for a keyframe
    uint64_t software_pictures {0}; // pictures decoded in software meanwhile
};

class r_video_decoder final
{
public:
    R_API r_video_decoder();
    R_API r_video_decoder(AVCodecID codec_id, r_hw_accel accel = r_hw_accel::none, bool parse_input = false);
    R_API r_video_decoder(const r_video_decoder&) = delete;
    R_API r_video_decoder(r_video_decoder&& obj);
    R_API ~r_video_decoder();

    R_API r_video_decoder& operator=(const r_video_decoder&) = delete;
    R_API r_video_decoder& operator=(r_video_decoder&& obj);

    R_API void set_extradata(const std::vector<uint8_t>& ed);

    // pts goes with the data to the picture decoded from it (output_pts()), in whatever units the caller likes. A
    // picture is matched to its own input this way even when the decoder drops one (a packet it can't decode, or a
    // picture held back after lost frames), where counting inputs would put every later picture one input early.
    R_API void attach_buffer(const uint8_t* data, size_t size, int64_t pts = AV_NOPTS_VALUE);

    R_API r_codec_state decode();
    R_API r_codec_state flush();

    // Forgets what it was decoding: ready for another stretch of the same video, which begins at a key frame. After
    // flush() it takes no more input without this.
    R_API void restart();

    R_API std::shared_ptr<std::vector<uint8_t>> get(AVPixelFormat output_format, uint16_t output_width, uint16_t output_height, int alignment = 32);

    // The pts attach_buffer was given with the input of the picture decode() or flush() last gave; AV_NOPTS_VALUE if
    // it was given none.
    R_API int64_t output_pts() const;

    R_API uint16_t input_width() const;
    R_API uint16_t input_height() const;

    // Names this stream in the gap log lines (a camera id, say).
    R_API void set_log_tag(const std::string& tag);

    // Before the first decode: each frame comes out as soon as it's decoded.
    // Software decode otherwise uses frame threads, which hold output back by
    // about a frame per thread; this uses slice threads (or one thread).
    R_API void set_low_latency();
    R_API r_decoder_gap_stats gap_stats() const;

    // The backend decoding now: the one asked for, or none (software) when it couldn't be had.
    R_API r_hw_accel hw_accel() const;

private:
    void _clear();
    void _release_hw_frame();
    int _send_packet(const AVPacket* packet);
    int _open_context();
    void _fall_back_to_software(int rc);
    void _rebuild_in_software();
    void _rebuild(r_hw_accel accel, AVBufferRef* device);
    void _try_hw_again();

    AVCodecID _codec_id;
    r_hw_accel _hw_accel;
    const AVCodec* _codec;
    AVCodecContext* _context;
    AVCodecParserContext* _parser;
    bool _parse_input;
    std::vector<uint8_t> _input;  // the attached data plus zeroed AV_INPUT_BUFFER_PADDING_SIZE
    const uint8_t* _buffer;       // into _input
    size_t _buffer_size;
    const uint8_t* _pos;
    int _remaining_size;
    int64_t _pts {AV_NOPTS_VALUE};   // attach_buffer's, for the packet sent from it
    AVFrame* _frame;
    AVFrame* _sw_frame;        // staging frame for hw->cpu transfer
    AVBufferRef* _hw_device_ctx;
    AVPixelFormat _hw_pix_fmt; // hw pixel format expected from decoder
    std::map<r_scaler_state, SwsContext*> _scalers;
    bool _codec_opened;
    // Hardware sends that failed with AVERROR_EXTERNAL in a row (see _fall_back_to_software).
    int _hw_send_failures {0};
    // Sends that failed in a burst of any kind (successes in it don't end it): logged once, then every few seconds with a count.
    r_failure_run _send_failure_run;
    // The hardware device couldn't be made when the decoder was (see R_HW_DEVICE_RETRIES): the backend to try again,
    // when, and how many tries are left. none when there's nothing to try.
    r_hw_accel _hw_retry_accel {r_hw_accel::none};
    std::chrono::steady_clock::time_point _hw_retry_at {};
    int _hw_retries_left {0};
    int _hw_retry_delay_ms {0};

    void _open_codec();
    static AVPixelFormat _get_hw_format(AVCodecContext* ctx, const AVPixelFormat* pix_fmts);

    // H.264 on VideoToolbox: after lost frames, hide output until the next
    // IDR (or decode in software if none comes soon). See r_video_decoder.cpp.
    struct gap_guard;
    std::unique_ptr<gap_guard> _gaps;
    void _gap_after_send(const uint8_t* data, size_t size, int64_t pts);
    bool _gap_take_output();
    r_codec_state _flush_receive();
};


// A hardware decoder falls back to software after this many sends in a row fail with AVERROR_EXTERNAL.
constexpr int R_HW_DECODE_FAILURES_TO_FALL_BACK = 5;

// An H.264 or H.265 decoder whose hardware device couldn't be made (a GPU whose memory a process that just exited
// still holds: the recorder restarting) decodes in software, and tries the device again this many times, at the first
// key frame R_HW_DEVICE_RETRY_FIRST_MS after it was made, then at twice the wait each time, up to
// R_HW_DEVICE_RETRY_MAX_MS: about 5, 15, 35 and 75 s after it was made, then each minute to about 5 minutes (a GPU
// has been seen to come free about a minute after a restart). Each try makes a device on the stream's decode thread
// (a fraction of a second for CUDA), so they are at most a minute apart once the first few have failed. Moving to the
// hardware at a key frame needs nothing from before it; only pictures the software decoder still held back (a frame
// per thread) are dropped, once.
constexpr int R_HW_DEVICE_RETRIES = 8;
constexpr int R_HW_DEVICE_RETRY_FIRST_MS = 5000;
constexpr int R_HW_DEVICE_RETRY_MAX_MS = 60000;

// Tests only: the first wait before trying the hardware device again, in milliseconds (less than 0 restores
// R_HW_DEVICE_RETRY_FIRST_MS).
R_API void r_video_decoder_hw_retry_wait_override(int ms);

// Tests only: the clock the hardware device's tries are timed by, in milliseconds (nullptr restores steady_clock).
R_API void r_video_decoder_hw_retry_clock_override(int64_t (*now_ms)());

// Whether an Annex B access unit holds a key frame: an IDR for H.264, an IRAP picture for H.265. Other codecs: false.
R_API bool r_annexb_has_key_frame(AVCodecID codec_id, const uint8_t* data, size_t size);

// Tests only: decode() sends packets through `send` instead of avcodec_send_packet (nullptr restores it).
R_API void r_video_decoder_send_override(int (*send)(AVCodecContext*, const AVPacket*));

// Tests only: the quiet time that ends a burst of send failures, in milliseconds (0 or less restores 10 seconds).
R_API void r_video_decoder_failure_window_override(int ms);

// Tests only: the decoder opens through `open` instead of avcodec_open2 (nullptr restores it).
R_API void r_video_decoder_open_override(int (*open)(AVCodecContext*, const AVCodec*, AVDictionary**));

}

#endif