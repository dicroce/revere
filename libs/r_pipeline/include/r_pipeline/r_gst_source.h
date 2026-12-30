
#ifndef r_pipeline_r_gst_source_h
#define r_pipeline_r_gst_source_h

#include "r_pipeline/r_arg.h"
#include "r_pipeline/r_stream_info.h"
#include "r_pipeline/r_sample_context.h"
#include "r_pipeline/r_g711_header.h"
#include "r_utils/r_nullable.h"
#include "r_utils/r_macro.h"
#include "r_gst_buffer.h"
R_THIRD_PARTY_HEADERS_BEGIN
#include <gst/gst.h>
#include <gst/rtsp/gstrtspmessage.h>
#include <gst/sdp/gstsdpmessage.h>
#include <gst/app/gstappsink.h>
#define GST_USE_UNSTABLE_API
#include <gst/codecparsers/gsth264parser.h>
#include <gst/codecparsers/gsth265parser.h>
R_THIRD_PARTY_HEADERS_END
#include <vector>
#include <string>
#include <functional>
#include <map>
#include <mutex>
#include <condition_variable>
#include <memory>
#include <chrono>
#include <random>

namespace r_pipeline
{

// RTSP lower transports for rtspsrc when the caller doesn't pass "protocols"
const char* const RTSP_DEFAULT_PROTOCOLS = "TCP";

// "TCP,UDP,TLS" style list -> GstRTSPLowerTrans flags (unknown names ignored)
R_API uint32_t rtsp_protocol_flags(const std::string& protocols);

// rtspsrc's jitterbuffer latency. Frames in sequence pass straight through
// (the appsinks don't sync), so this only matters when an RTP packet is
// missing: everything behind the gap waits up to this long for it. Lost UDP
// packets, and sequence gaps a camera leaves when it drops packets itself (over
// TCP too), each stalled the stream for up to GStreamer's 2 s default.
const int RTSP_JITTERBUFFER_LATENCY_MS = 200;
// How long stopping a pipeline gives rtspsrc to send its TEARDOWN: 2 s.
const uint64_t RTSP_TEARDOWN_TIMEOUT_NS = 2000000000ULL;

// The longest r_gst_source::stop() waits for the pipeline to reach NULL (the TEARDOWN included) before it lets go.
const std::chrono::seconds STOP_WAIT {5};

// For tests: stop() waits `wait` instead of STOP_WAIT (zero: STOP_WAIT), and `before_null` runs on the state-change thread
// before it takes the pipeline to NULL (a state change that blocks). Call again with 0 and {} to undo.
R_API void set_stop_for_tests(std::chrono::milliseconds wait, std::function<void()> before_null);

// Sets an rtspsrc's teardown-timeout to RTSP_TEARDOWN_TIMEOUT_NS.
R_API void rtsp_set_teardown_timeout(GstElement* rtspsrc);

// Sets an rtspsrc's latency to RTSP_JITTERBUFFER_LATENCY_MS.
R_API void rtsp_set_jitterbuffer_latency(GstElement* rtspsrc);

R_API void gstreamer_init();

// The folders in a search path such as GST_PLUGIN_PATH, split at `separator`, with empty entries left out.
// gstreamer_init splits at G_SEARCHPATH_SEPARATOR: ';' on Windows, whose paths hold a ':' after the drive, else ':'.
R_API std::vector<std::string> gst_search_path_dirs(const std::string& path, char separator);
R_API void gstreamer_deinit();

typedef std::function<void()> r_ready_cb;
typedef std::function<void(const sample_context& ctx, const r_gst_buffer& buffer, bool key, int64_t pts)> r_sample_cb;
typedef std::function<void(const std::map<std::string, r_sdp_media>& sdp_medias)> r_sdp_media_cb;
typedef std::function<void(r_media type, const r_pad_info& pad_info)> r_pad_added_cb;
// The stream ended on its own: the camera closed it (end of stream), or the pipeline failed (why says which). Called on
// the GStreamer thread that posted it, so it must only note it; never from or after stop().
typedef std::function<void(const std::string& why)> r_ended_cb;

struct r_camera_params
{
    int64_t bytes_per_second;
    std::map<std::string, r_sdp_media> sdp_medias;
    std::vector<uint8_t> video_key_frame;
    sample_context sample_ctx;
    std::string protocols; // the RTSP transport these were measured over ("TCP" or "UDP")
};

// Probes (fetch_camera_params, fetch_bytes_per_second) go over TCP first. True
// when a TCP probe should be repeated over UDP: the camera answered (its SDP
// arrived) but sent no video.
R_API bool rtsp_probe_retry_over_udp(bool answered, bool received_video);

R_API std::map<std::string, r_sdp_media> fetch_sdp_media(
    const std::string& rtsp_url,
    const r_utils::r_nullable<std::string>& username = r_utils::r_nullable<std::string>(),
    const r_utils::r_nullable<std::string>& password = r_utils::r_nullable<std::string>(),
    const std::function<bool()>& should_continue = {}   // polled while it waits; false ends the wait
);

R_API int64_t fetch_bytes_per_second(
    const std::string& rtsp_url,
    int measured_duration_seconds = 15,
    const r_utils::r_nullable<std::string>& username = r_utils::r_nullable<std::string>(),
    const r_utils::r_nullable<std::string>& password = r_utils::r_nullable<std::string>()
);

// protocols is the camera's RTSP transport setting: "TCP" (falls back to UDP
// when the camera answers but won't stream over TCP) or "UDP" (used as is).
R_API r_camera_params fetch_camera_params(
    const std::string& rtsp_url,
    const r_utils::r_nullable<std::string>& username = r_utils::r_nullable<std::string>(),
    const r_utils::r_nullable<std::string>& password = r_utils::r_nullable<std::string>(),
    const std::string& protocols = RTSP_DEFAULT_PROTOCOLS
);

class r_gst_caps final
{
public:
    R_API r_gst_caps() : _caps(nullptr) {}
    R_API r_gst_caps(GstCaps* caps) : _caps(caps) {}
    R_API r_gst_caps(const r_gst_caps& obj) = delete;
    R_API r_gst_caps(r_gst_caps&& obj) :
        _caps(std::move(obj._caps))
    {
        obj._caps = nullptr;
    }
    R_API r_gst_caps& operator=(const r_gst_caps&) = delete;
    R_API r_gst_caps& operator=(r_gst_caps&& obj)
    {
        _clear();

        _caps = std::move(obj._caps);
        obj._caps = nullptr;

        return *this;
    }
    R_API ~r_gst_caps() noexcept
    {
        _clear();
    }

    R_API operator GstCaps*() const {return _caps;}

private:
    void _clear() noexcept
    {
        if(_caps)
        {
            gst_caps_unref(_caps);
            _caps = nullptr;
        }
    }

    GstCaps* _caps;
};

enum class H264_NT : uint32_t 
{
    UNKNOWN      = 1,
    SLICE        = 2,
    SLICE_DPA    = 4,
    SLICE_DPB    = 8,
    SLICE_DPC    = 16,
    SLICE_IDR    = 32,
    SEI          = 64,
    SPS          = 128,
    PPS          = 256,
    AU_DELIMITER = 512,
    SEQ_END      = 1024,
    STREAM_END   = 2048,
    FILLER_DATA  = 4096,
    SPS_EXT      = 8192,
    PREFIX_UNIT  = 16384,
    SUBSET_SPS   = 32768,
    DEPTH_SPS    = 65536,
    SLICE_AUX    = 131072,
    SLICE_EXT    = 262144,
    SLICE_DEPTH  = 524288
};

enum class H265_NT : uint32_t 
{
    SLICE_TRAIL_N    = 1,
    SLICE_TRAIL_R    = 2,
    SLICE_TSA_N      = 4,
    SLICE_TSA_R      = 8,
    SLICE_STSA_N     = 16,
    SLICE_STSA_R     = 32,
    SLICE_RADL_N     = 64,
    SLICE_RADL_R     = 128,
    SLICE_RASL_N     = 256,
    SLICE_RASL_R     = 512,
    SLICE_BLA_W_LP   = 1024,
    SLICE_BLA_W_RADL = 2048,
    SLICE_BLA_N_LP   = 4096,
    SLICE_IDR_W_RADL = 8192,
    SLICE_IDR_N_LP   = 16384,
    SLICE_CRA_NUT    = 32768,
    VPS              = 65536,
    SPS              = 131072,
    PPS              = 262144,
    AUD              = 524288,
    EOS              = 1048576,
    EOB              = 2097152,
    FD               = 4194304,
    PREFIX_SEI       = 8388608,
    SUFFIX_SEI       = 16777216
};

class r_gst_source
{
public:
    R_API r_gst_source(const std::string& name_prefix = "revere_");
    R_API r_gst_source(const r_gst_source&) = delete;
    R_API r_gst_source(r_gst_source&&) = delete;
    R_API ~r_gst_source() noexcept;

    R_API r_gst_source& operator=(const r_gst_source&) = delete;
    R_API r_gst_source& operator=(r_gst_source&&) = delete;

    R_API void set_args(const std::vector<r_arg>& args);
    R_API void play();
    R_API void stop();
    R_API bool running() const;

    // GstRTSPLowerTrans flags the last play() gave rtspsrc (0 before play())
    R_API uint32_t protocol_flags() const;

    // The teardown-timeout the last play() gave rtspsrc, in ns, read back from it (0 before play())
    R_API uint64_t teardown_timeout_ns() const;

    // Simulated failure for leak testing: stream silently stops delivering samples
    // after a random interval near mttf_seconds. 0 = disabled.
    R_API void set_sim_mttf_seconds(uint32_t mttf) { _sim_mttf_seconds = mttf; }

    R_API void set_video_sample_cb(r_sample_cb cb) {_video_sample_cb = cb;}
    R_API void set_audio_sample_cb(r_sample_cb cb) {_audio_sample_cb = cb;}
    R_API void set_ready_cb(r_ready_cb cb) {_ready_cb = cb;}
    R_API void set_sdp_media_cb(r_sdp_media_cb cb) {_sdp_media_cb = cb;}
    R_API void set_pad_added_cb(r_pad_added_cb cb) {_pad_added_cb = cb;}
    // Set before play(). It needs no GLib main loop: the bus's sync handler calls it.
    R_API void set_ended_cb(r_ended_cb cb) {_ended_cb = cb;}

    // valid after ready callback
    R_API r_utils::r_nullable<r_gst_caps> get_video_caps() const;
    R_API r_utils::r_nullable<r_gst_caps> get_audio_caps() const;

private:
    static GstFlowReturn _new_video_sample(GstElement* elt, r_gst_source* src);
    static GstFlowReturn _new_audio_sample(GstElement* elt, r_gst_source* src);

    static gboolean _select_stream_callbackS(GstElement* src, guint num, GstCaps* caps, r_gst_source* context);
    gboolean _select_stream_callback(GstElement* src, guint num, GstCaps* caps);

    static void _pad_added_callbackS(GstElement* src, GstPad* new_pad, r_gst_source* context);
    void _pad_added_callback(GstElement* src, GstPad* new_pad);

    void _attach_h264_video_pipeline(GstPad* new_pad);
    void _attach_h265_video_pipeline(GstPad* new_pad);
    void _attach_aac_audio_pipeline(GstPad* new_pad, r_encoding encoding);
    void _attach_mulaw_audio_pipeline(GstPad* new_pad);
    void _attach_alaw_audio_pipeline(GstPad* new_pad);

    static gboolean _bus_callbackS(GstBus* bus, GstMessage* message, gpointer data);
    gboolean _bus_callback(GstBus* bus, GstMessage* message);

    static void _on_sdp_callbackS(GstElement* src, GstSDPMessage* sdp, gpointer data);
    void _on_sdp_callback(GstElement* src, GstSDPMessage* sdp);

    uint32_t _parse_h264(GstH264NalParser* parser, const uint8_t* p, size_t size);
    uint32_t _parse_h265(GstH265Parser* parser, const uint8_t* p, size_t size);

    bool _is_h264_picture(uint32_t ft);
    bool _is_h265_picture(uint32_t ft);

    void _parse_audio_sink_caps();

    void _sei_ts_hack(GstBuffer* buffer, bool& has_pts, bool is_picture, uint64_t& sample_pts);

    void _clear() noexcept;

    std::string _name_prefix;

    std::mutex _sample_cb_lock;
    r_utils::r_nullable<r_sample_cb> _video_sample_cb;
    r_utils::r_nullable<r_sample_cb> _audio_sample_cb;
    r_utils::r_nullable<r_ready_cb> _ready_cb;
    r_utils::r_nullable<r_sdp_media_cb> _sdp_media_cb;
    r_utils::r_nullable<r_pad_added_cb> _pad_added_cb;
    r_ended_cb _ended_cb;

    // What the bus's sync handler reaches: the ended callback, switched off by stop() before the pipeline goes. Shared
    // with the bus (freed when the bus lets go of the handler), so a message posted while stop()'s state change runs
    // on after it, or after this source is gone, finds it switched off rather than a freed source.
    struct _ended_state
    {
        std::mutex m;
        bool on {false};
        bool reported {false};
        r_ended_cb cb;
    };
    std::shared_ptr<_ended_state> _ended;
    static GstBusSyncReply _bus_sync_handlerS(GstBus* bus, GstMessage* message, gpointer data);
    void _switch_off_ended();

    std::map<std::string, r_utils::r_nullable<std::string>> _args;

    /// required arguments
    r_utils::r_nullable<std::string> _url;
    r_utils::r_nullable<std::string> _username;
    r_utils::r_nullable<std::string> _password;

    /// optional arguments
    r_utils::r_nullable<std::string> _protocols;
    uint32_t _protocol_flags {0};
    uint64_t _teardown_timeout_ns {0};
    // Whether this stream's G.711 carries a camera's frame header, and removing it (r_g711_header_filter).
    r_g711_header_filter _g711_filter;
    r_utils::r_nullable<std::string> _buffer_mode; // rtspsrc buffer-mode enum value
                                                   // (0=none,1=slave,2=buffer,3=auto,4=synced);
                                                   // overrides the protocols-implied default

    // The state change to NULL that stop() waits for (a bounded wait; see stop()).
    struct _null_change
    {
        std::mutex m;
        std::condition_variable cv;
        bool done {false};
        GstStateChangeReturn result {GST_STATE_CHANGE_FAILURE};
    };

    GstElement* _pipeline;
    guint _bus_watch_id;
    GstBus* _bus;
    GstElement* _v_appsink;
    GstElement* _a_appsink;

    mutable std::mutex _state_lok;
    bool _running;

    // retry mechanism for short-header property
    bool _retry_attempted;
    bool _use_short_header;

    GstH264NalParser* _h264_nal_parser;
    GstH265Parser* _h265_nal_parser;

    sample_context _sample_context;
    bool _sample_sent;
    bool _video_sample_sent;
    bool _audio_sample_sent;

    // for _sei_ts_hack()
    bool _buffered_ts;
    uint64_t _buffered_ts_value;

    bool _last_valid_v_sample_pts_set;
    uint64_t _last_valid_v_sample_pts;
    uint64_t _v_pts_interval_est; // ns between consecutive picture pts; used to
                                  // interpolate a pts for pictures that arrive
                                  // without one

    bool _last_valid_a_sample_pts_set;
    uint64_t _last_valid_a_sample_pts;

    uint32_t _sim_mttf_seconds;
    std::chrono::steady_clock::time_point _sim_fail_at;
};

}

#endif
