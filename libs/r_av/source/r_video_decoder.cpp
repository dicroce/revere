
#include "r_av/r_video_decoder.h"
#include "r_av/r_h264_frame_num.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_std_utils.h"
#include <atomic>
#include <chrono>
#include <cstring>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>

using namespace r_av;
using namespace r_utils;
using namespace r_utils::r_std_utils;
using namespace std;


static const char* _accel_name(r_hw_accel accel)
{
    switch(accel)
    {
        case r_hw_accel::cuda:         return "cuda";
        case r_hw_accel::qsv:          return "qsv";
        case r_hw_accel::d3d11va:      return "d3d11va";
        case r_hw_accel::vaapi:        return "vaapi";
        case r_hw_accel::videotoolbox: return "videotoolbox";
        default:                       return "software";
    }
}

static string _ff_rc_to_msg(int rc)
{
    char msg_buffer[1024];
    if(av_strerror(rc, msg_buffer, 1024) < 0)
        R_THROW(("Unknown ff return code."));
    return string(msg_buffer);
}

// Lost frames on VideoToolbox. VideoToolbox decodes H.264 with its own
// reference state; when frames are missing (a frame_num gap: RTP loss drops
// whole frames, keyframes included) it reports no error and predicts the
// pictures that follow from whatever surface it has, often one from seconds
// earlier, so old pictures come back mid-stream (and are re-encoded as such
// into clips and live video). Software decoding conceals a gap from the last
// picture instead: smeared, but never out of order.
//
// So after a gap: keep decoding, but output nothing until the next IDR. If
// none comes within GAP_FREEZE_SECONDS (long-GOP and "smart" cameras send one
// every 4-10 s or more), replay the GOP so far into a software decoder and
// output its pictures until the IDR, then go back to hardware alone.
static const double GAP_FREEZE_SECONDS = 2.0;
// The GOP is kept for that replay. Past this size (a long GOP at a high bitrate)
// it isn't, and a gap holds until the IDR instead: 16 MB covers 8 s at 16 Mbit/s.
static const size_t GAP_MAX_GOP_BYTES = 16 * 1024 * 1024;

struct r_video_decoder::gap_guard
{
    r_h264_frame_num_tracker tracker;
    std::string tag;
    r_decoder_gap_stats stats;

    // The current GOP, from its IDR, for a software replay (with read padding, which size leaves out).
    struct packet { vector<uint8_t> data; size_t size; int64_t pts; };
    vector<packet> gop;
    size_t gop_bytes {0};
    bool gop_ok {false};

    bool hiding {false};
    uint64_t pictures_since_gap {0};
    uint64_t episode_gaps {0};
    uint64_t episode_hidden {0};
    uint64_t episode_software {0};

    AVCodecContext* sw_ctx {nullptr};
    AVFrame* sw_out {nullptr};
    bool sw_out_ready {false};

    ~gap_guard()
    {
        end_episode();
    }

    void end_episode()
    {
        if(hiding)
            R_LOG_WARNING("video decode%s%s: frames lost before decode (%llu gap%s); held back %llu picture%s and decoded %llu in software until the next keyframe",
                          tag.empty() ? "" : " ", tag.c_str(),
                          (unsigned long long)episode_gaps, episode_gaps == 1 ? "" : "s",
                          (unsigned long long)episode_hidden, episode_hidden == 1 ? "" : "s",
                          (unsigned long long)episode_software);
        hiding = false;
        sw_out_ready = false;
        if(sw_out)
            av_frame_free(&sw_out);
        if(sw_ctx)
            avcodec_free_context(&sw_ctx);
    }

    // Another stretch of the video begins: nothing from before it counts.
    void restart()
    {
        end_episode();
        tracker.reset();
        gop_ok = false;
        gop.clear();
        gop_bytes = 0;
    }

    // Sends one packet to the software decoder; sw_out_ready says whether a
    // picture came out of it (the newest, in sw_out, with its packet's pts).
    void sw_decode(const uint8_t* data, size_t size, int64_t pts)
    {
        sw_out_ready = false;
        auto pkt = shared_ptr<AVPacket>(av_packet_alloc(), [](AVPacket* p) { av_packet_free(&p); });
        pkt->data = const_cast<uint8_t*>(data);
        pkt->size = (int)size;
        pkt->pts = pts;
        if(avcodec_send_packet(sw_ctx, pkt.get()) < 0)
            return;
        auto got = shared_ptr<AVFrame>(av_frame_alloc(), [](AVFrame* f) { av_frame_free(&f); });
        while(avcodec_receive_frame(sw_ctx, got.get()) >= 0)
        {
            av_frame_unref(sw_out);
            av_frame_move_ref(sw_out, got.get());
            sw_out_ready = true;
        }
    }
};

bool r_av::operator<(const r_scaler_state& lhs, const r_scaler_state& rhs)
{
    if((lhs.input_format < rhs.input_format) ||
       ((lhs.input_format == rhs.input_format) && lhs.input_width < rhs.input_width) ||
       ((lhs.input_format == rhs.input_format) && (lhs.input_width == rhs.input_width) && lhs.input_height < rhs.input_height) ||
       ((lhs.input_format == rhs.input_format) && (lhs.input_width == rhs.input_width) && (lhs.input_height == rhs.input_height) && lhs.output_format < rhs.output_format) ||
       ((lhs.input_format == rhs.input_format) && (lhs.input_width == rhs.input_width) && (lhs.input_height == rhs.input_height) && (lhs.output_format == rhs.output_format) && lhs.output_width < rhs.output_width) ||
       ((lhs.input_format == rhs.input_format) && (lhs.input_width == rhs.input_width) && (lhs.input_height == rhs.input_height) && (lhs.output_format == rhs.output_format) && (lhs.output_width == rhs.output_width) && lhs.output_height < rhs.output_height))
        return true;
    return false;
}

namespace
{
    int (*g_send_packet)(AVCodecContext*, const AVPacket*) = nullptr;
    int (*g_open)(AVCodecContext*, const AVCodec*, AVDictionary**) = nullptr;
}

void r_av::r_video_decoder_open_override(int (*open)(AVCodecContext*, const AVCodec*, AVDictionary**))
{
    g_open = open;
}

static std::atomic<int64_t> g_failure_window_ms {10000};

void r_av::r_video_decoder_failure_window_override(int ms)
{
    g_failure_window_ms = ms > 0 ? ms : 10000;
}

static std::atomic<int> g_hw_retry_first_ms {R_HW_DEVICE_RETRY_FIRST_MS};

void r_av::r_video_decoder_hw_retry_wait_override(int ms)
{
    g_hw_retry_first_ms = ms >= 0 ? ms : R_HW_DEVICE_RETRY_FIRST_MS;
}

static std::atomic<int64_t (*)()> g_hw_retry_now_ms {nullptr};

void r_av::r_video_decoder_hw_retry_clock_override(int64_t (*now_ms)())
{
    g_hw_retry_now_ms = now_ms;
}

static chrono::steady_clock::time_point hw_retry_now()
{
    auto now_ms = g_hw_retry_now_ms.load();
    return now_ms ? chrono::steady_clock::time_point(chrono::milliseconds(now_ms())) : chrono::steady_clock::now();
}

bool r_av::r_annexb_has_key_frame(AVCodecID codec_id, const uint8_t* data, size_t size)
{
    if(codec_id != AV_CODEC_ID_H264 && codec_id != AV_CODEC_ID_HEVC)
        return false;
    // Each NAL unit follows a 00 00 01 start code (a 4-byte 00 00 00 01 ends the same way).
    for(size_t i = 0; i + 3 < size; ++i)
    {
        if(data[i] != 0 || data[i + 1] != 0 || data[i + 2] != 1)
            continue;
        const uint8_t header = data[i + 3];
        if(codec_id == AV_CODEC_ID_H264 ? (header & 0x1f) == 5 : ((header >> 1) & 0x3f) >= 16 && ((header >> 1) & 0x3f) <= 21)
            return true;
        i += 2;
    }
    return false;
}

void r_av::r_video_decoder_send_override(int (*send)(AVCodecContext*, const AVPacket*))
{
    g_send_packet = send;
}

r_video_decoder::r_video_decoder() :
    _codec_id(AV_CODEC_ID_NONE),
    _hw_accel(r_hw_accel::none),
    _codec(nullptr),
    _context(nullptr),
    _parser(nullptr),
    _parse_input(false),
    _buffer(nullptr),
    _buffer_size(0),
    _pos(nullptr),
    _remaining_size(0),
    _frame(nullptr),
    _sw_frame(nullptr),
    _hw_device_ctx(nullptr),
    _hw_pix_fmt(AV_PIX_FMT_NONE),
    _scalers(),
    _codec_opened(false)
{
}

r_video_decoder::r_video_decoder(AVCodecID codec_id, r_hw_accel accel, bool parse_input) :
    _codec_id(codec_id),
    _hw_accel(accel),
    _codec(avcodec_find_decoder(_codec_id)),
    _context(avcodec_alloc_context3(_codec)),
    _parser(av_parser_init(_codec_id)),
    _parse_input(parse_input),
    _buffer(nullptr),
    _buffer_size(0),
    _pos(nullptr),
    _remaining_size(0),
    _frame(av_frame_alloc()),
    _sw_frame(nullptr),
    _hw_device_ctx(nullptr),
    _hw_pix_fmt(AV_PIX_FMT_NONE),
    _scalers(),
    _codec_opened(false)
{
    if(!_codec)
        R_THROW(("Failed to find codec"));
    if(!_context)
        R_THROW(("Failed to allocate context"));
    if(!_frame)
        R_THROW(("Failed to allocate frame"));

    _context->extradata = nullptr;
    _context->extradata_size = 0;

    if(_hw_accel != r_hw_accel::none)
    {
        auto device_type = r_hw_accel_to_device_type(_hw_accel);

        // The backend r_find_best_hw_accel probed once at startup can fail for
        // a decoder made later: a GPU out of memory or contexts, a driver
        // reset, a session without the GPU (RDP). Decode in software then,
        // with one warning saying why, rather than fail the caller's stream.
        string why;
        _hw_pix_fmt = r_hw_accel_get_pix_fmt(_codec, device_type);
        if(_hw_pix_fmt == AV_PIX_FMT_NONE)
            why = "the codec has no decoder for it";
        else
        {
            int ret = r_hw_device_create(&_hw_device_ctx, device_type, why);
            if(ret < 0)
                why = _ff_rc_to_msg(ret) + (why.empty() ? string() : ": " + why);
        }

        if(!_hw_device_ctx)
        {
            // The device can come free soon after (a GPU still held by a process that just exited): try it again at
            // a later key frame, for the streams that have them.
            const bool retry = _hw_pix_fmt != AV_PIX_FMT_NONE && (_codec_id == AV_CODEC_ID_H264 || _codec_id == AV_CODEC_ID_HEVC);
            R_LOG_WARNING("r_video_decoder: %s decode unavailable, decoding in software%s: %s",
                          _accel_name(_hw_accel), retry ? " (will try the hardware again)" : "", why.c_str());
            if(retry)
            {
                _hw_retry_accel = _hw_accel;
                _hw_retries_left = R_HW_DEVICE_RETRIES;
                _hw_retry_delay_ms = g_hw_retry_first_ms.load();
                _hw_retry_at = hw_retry_now() + chrono::milliseconds(_hw_retry_delay_ms);
            }
            _hw_accel = r_hw_accel::none;
            _hw_pix_fmt = AV_PIX_FMT_NONE;
        }
        else
        {
            _sw_frame = av_frame_alloc();
            if(!_sw_frame)
                R_THROW(("Failed to allocate sw frame"));

            _context->thread_count = 1;  // hw handles parallelism
        }
    }

    if(_hw_accel == r_hw_accel::none)
    {
        if(_codec->capabilities & AV_CODEC_CAP_FRAME_THREADS)
            _context->thread_type = FF_THREAD_FRAME;
        else if(_codec->capabilities & AV_CODEC_CAP_SLICE_THREADS)
            _context->thread_type = FF_THREAD_SLICE;
        else _context->thread_count = 1;
    }

    _context->flags |= AV_CODEC_FLAG_LOW_DELAY;
    _context->workaround_bugs = FF_BUG_AUTODETECT;

    if(_codec_id == AV_CODEC_ID_H264 && _hw_accel == r_hw_accel::videotoolbox)
        _gaps = make_unique<gap_guard>();
}

r_video_decoder::r_video_decoder(r_video_decoder&& obj) :
    _codec_id(std::move(obj._codec_id)),
    _hw_accel(std::move(obj._hw_accel)),
    _codec(std::move(obj._codec)),
    _context(std::move(obj._context)),
    _parser(std::move(obj._parser)),
    _parse_input(std::move(obj._parse_input)),
    _input(std::move(obj._input)),  // keeps its heap block: _buffer and _pos still point into it
    _buffer(std::move(obj._buffer)),
    _buffer_size(std::move(obj._buffer_size)),
    _pos(std::move(obj._pos)),
    _remaining_size(std::move(obj._remaining_size)),
    _pts(obj._pts),
    _frame(std::move(obj._frame)),
    _sw_frame(std::move(obj._sw_frame)),
    _hw_device_ctx(std::move(obj._hw_device_ctx)),
    _hw_pix_fmt(std::move(obj._hw_pix_fmt)),
    _scalers(std::move(obj._scalers)),
    _codec_opened(std::move(obj._codec_opened)),
    _hw_send_failures(obj._hw_send_failures),
    _send_failure_run(obj._send_failure_run),
    _hw_retry_accel(obj._hw_retry_accel),
    _hw_retry_at(obj._hw_retry_at),
    _hw_retries_left(obj._hw_retries_left),
    _hw_retry_delay_ms(obj._hw_retry_delay_ms),
    _gaps(std::move(obj._gaps))
{
    obj._codec_id = AV_CODEC_ID_NONE;
    obj._hw_accel = r_hw_accel::none;
    obj._codec = nullptr;
    obj._context = nullptr;
    obj._parser = nullptr;
    obj._buffer = nullptr;
    obj._buffer_size = 0;
    obj._pos = nullptr;
    obj._frame = nullptr;
    obj._sw_frame = nullptr;
    obj._hw_device_ctx = nullptr;
    obj._hw_pix_fmt = AV_PIX_FMT_NONE;
    obj._hw_retry_accel = r_hw_accel::none;

    // _context->opaque points into obj's _hw_pix_fmt — redirect to ours
    if(_context && _hw_accel != r_hw_accel::none)
        _context->opaque = &_hw_pix_fmt;
}

r_video_decoder::~r_video_decoder()
{
    _clear();
}

r_video_decoder& r_video_decoder::operator=(r_video_decoder&& obj)
{
    if(this != &obj)
    {
        _clear();

        _codec_id = std::move(obj._codec_id);
        obj._codec_id = AV_CODEC_ID_NONE;
        _hw_accel = std::move(obj._hw_accel);
        obj._hw_accel = r_hw_accel::none;
        _codec = std::move(obj._codec);
        obj._codec = nullptr;
        _context = std::move(obj._context);
        obj._context = nullptr;
        _parser = std::move(obj._parser);
        obj._parser = nullptr;
        _parse_input = std::move(obj._parse_input);
        _input = std::move(obj._input);  // keeps its heap block: _buffer and _pos still point into it
        _buffer = std::move(obj._buffer);
        obj._buffer = nullptr;
        _buffer_size = std::move(obj._buffer_size);
        obj._buffer_size = 0;
        _pos = std::move(obj._pos);
        obj._pos = nullptr;
        _remaining_size = std::move(obj._remaining_size);
        _pts = obj._pts;
        _frame = std::move(obj._frame);
        obj._frame = nullptr;
        _sw_frame = std::move(obj._sw_frame);
        obj._sw_frame = nullptr;
        _hw_device_ctx = std::move(obj._hw_device_ctx);
        obj._hw_device_ctx = nullptr;
        _hw_pix_fmt = std::move(obj._hw_pix_fmt);
        obj._hw_pix_fmt = AV_PIX_FMT_NONE;
        _scalers = std::move(obj._scalers);
        _codec_opened = std::move(obj._codec_opened);
        _hw_send_failures = obj._hw_send_failures;
        _send_failure_run = obj._send_failure_run;
        _hw_retry_accel = obj._hw_retry_accel;
        obj._hw_retry_accel = r_hw_accel::none;
        _hw_retry_at = obj._hw_retry_at;
        _hw_retries_left = obj._hw_retries_left;
        _hw_retry_delay_ms = obj._hw_retry_delay_ms;
        _gaps = std::move(obj._gaps);

        // _context->opaque points into obj's _hw_pix_fmt — redirect to ours
        if(_context && _hw_accel != r_hw_accel::none)
            _context->opaque = &_hw_pix_fmt;
    }

    return *this;
}

void r_video_decoder::set_extradata(const vector<uint8_t>& ed)
{
    if(!_context)
        R_THROW(("Context is not initialized"));

    if(_context->extradata)
    {
        av_free(_context->extradata);
        _context->extradata = nullptr;
        _context->extradata_size = 0;
    }

    // Zeroed padding past the end, as FFmpeg requires of extradata too.
    _context->extradata = (uint8_t*)av_mallocz(ed.size() + AV_INPUT_BUFFER_PADDING_SIZE);
    if(!_context->extradata)
        R_THROW(("Unable to allocate extradata."));
    _context->extradata_size = (int)ed.size();
    memcpy(_context->extradata, ed.data(), ed.size());
}

AVPixelFormat r_video_decoder::_get_hw_format(AVCodecContext* ctx, const AVPixelFormat* pix_fmts)
{
    auto* target = static_cast<AVPixelFormat*>(ctx->opaque);

    // A format the hardware already failed on (FFmpeg has set the stream's profile and software format by now)
    // goes straight to software, without failing the same way again.
    bool failed_before = *target != AV_PIX_FMT_NONE && r_hw_accel_format_failed_before(*target, ctx->codec_id, ctx->profile, ctx->sw_pix_fmt);
    if(!failed_before)
        for(const AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p)
            if(*p == *target)
                return *p;

    // The hardware format isn't offered: FFmpeg calls again without it when the
    // hwaccel failed to set up (a VAAPI driver that opens but has no H.264, or
    // not this profile or chroma format). Take a software format so this stream
    // keeps decoding (get() handles software frames), and remember the format, so
    // later streams in it start in software. Other formats keep the hardware.
    if(*target != AV_PIX_FMT_NONE)
    {
        if(!failed_before)
            r_hw_accel_format_failed(*target, ctx->codec_id, ctx->profile, ctx->sw_pix_fmt);
        *target = AV_PIX_FMT_NONE;
    }
    for(const AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p)
    {
        auto desc = av_pix_fmt_desc_get(*p);
        if(desc && !(desc->flags & AV_PIX_FMT_FLAG_HWACCEL))
            return *p;
    }
    return AV_PIX_FMT_NONE;
}

void r_video_decoder::_open_codec()
{
    if(_codec_opened)
        return;

    if(_hw_accel != r_hw_accel::none)
    {
        _context->hw_device_ctx = av_buffer_ref(_hw_device_ctx);
        _context->get_format    = _get_hw_format;
        _context->opaque        = &_hw_pix_fmt;
    }

    int ret = _open_context();
    // The device was made, but the decoder won't open on it (a GPU fault: NVDEC can't start on a dead context).
    // Decode in software, as when the device can't be made at all.
    if(ret < 0 && _hw_accel != r_hw_accel::none)
    {
        R_LOG_WARNING("r_video_decoder: %s decode wouldn't open (%s); decoding in software",
                      _accel_name(_hw_accel), _ff_rc_to_msg(ret).c_str());
        _rebuild_in_software();
        ret = _open_context();
    }
    if(ret < 0)
        R_THROW(("Failed to open codec: %s", _ff_rc_to_msg(ret).c_str()));

    _codec_opened = true;
}

void r_video_decoder::attach_buffer(const uint8_t* data, size_t size, int64_t pts)
{
    _pts = pts;
    // FFmpeg reads up to AV_INPUT_BUFFER_PADDING_SIZE bytes past the end of
    // its input (the bitstream reader and the parser read ahead in words). A
    // caller's buffer usually ends exactly at its data: a stored key frame in
    // a vector, say. Reading past it reads someone else's heap, or faults at a
    // page boundary. So decode from our own copy, padded with zeros. It's
    // reused between calls, so a large key frame doesn't allocate each time.
    _input.resize(size + AV_INPUT_BUFFER_PADDING_SIZE);
    if(size > 0)
        memcpy(_input.data(), data, size);
    memset(_input.data() + size, 0, AV_INPUT_BUFFER_PADDING_SIZE);
    _buffer = _input.data();
    _buffer_size = size;
    _pos = _buffer;
    _remaining_size = (int)_buffer_size;
}

r_codec_state r_video_decoder::decode()
{
    // The hardware device again, at the start of a key frame's buffer once its wait is over: the new decoder starts
    // at that key frame, so its pictures are whole (see R_HW_DEVICE_RETRIES).
    if(_hw_retry_accel != r_hw_accel::none && _remaining_size > 0 && _pos == _buffer &&
       hw_retry_now() >= _hw_retry_at && r_annexb_has_key_frame(_codec_id, _pos, (size_t)_remaining_size))
        _try_hw_again();

    _open_codec();

    // A frame get() never downloaded still holds a decoder surface. Give it
    // back before sending more input: some hardware pools (d3d11va) are fixed
    // size, and before get() did the download the surface was already free here.
    _release_hw_frame();

    // Direct mode with the attached buffer already sent (a caller draining with decode() until it stops giving
    // output): there's nothing to send. Take a frame the decoder still holds, if any. Sending an empty packet instead
    // is refused by FFmpeg (EINVAL), which logged an error for every frame drained this way.
    if(!_parse_input && _remaining_size == 0)
    {
        int recv_result = avcodec_receive_frame(_context, _frame);
        if(recv_result >= 0)
            return (_gaps && !_gap_take_output()) ? R_CODEC_STATE_HUNGRY : R_CODEC_STATE_HAS_OUTPUT;
        if(recv_result == AVERROR_EOF)
            return R_CODEC_STATE_EOF;
        if(recv_result != AVERROR(EAGAIN))
            R_LOG_ERROR("Failed to receive frame: %s", _ff_rc_to_msg(recv_result).c_str());
        return R_CODEC_STATE_HUNGRY;
    }

    auto packet = shared_ptr<AVPacket>(av_packet_alloc(), [](AVPacket* pkt) { av_packet_free(&pkt); });

    if(_parse_input && _parser)
    {
        // Use the parser to split Annex B stream into proper access units
        uint8_t* out_data = nullptr;
        int out_size = 0;

        int consumed = av_parser_parse2(
            _parser,
            _context,
            &out_data,
            &out_size,
            _pos,
            _remaining_size,
            _pts,
            AV_NOPTS_VALUE,
            0
        );

        if(consumed < 0)
        {
            R_LOG_ERROR("Parser error");
            return R_CODEC_STATE_HUNGRY;
        }

        _pos += consumed;
        _remaining_size -= consumed;

        if(out_size == 0)
        {
            // Parser needs more data or hasn't output a frame yet
            if(_remaining_size > 0)
                return decode(); // Recursively try to parse more
            return R_CODEC_STATE_HUNGRY;
        }

        packet->data = out_data;
        packet->size = out_size;
        packet->pts = _parser->pts;
    }
    else
    {
        // Direct mode - send buffer as-is
        packet->data = const_cast<uint8_t*>(_pos);
        packet->size = _remaining_size;
        packet->pts = _pts;
    }

    // Send the packet to the decoder
    int send_result = _send_packet(packet.get());

    if (send_result >= 0) {
        _hw_send_failures = 0;
        uint64_t run = 0;
        if(auto left_out = _send_failure_run.recovered(std::chrono::steady_clock::now(), &run))
            R_LOG_WARNING("video decode: packets are accepted again after %llu failed in a row (%llu not logged above)",
                          (unsigned long long)run, (unsigned long long)left_out);
        if(_gaps)
            _gap_after_send(packet->data, packet->size, packet->pts);

        if(!_parse_input)
        {
            // In direct mode, entire packet was consumed
            _pos += _remaining_size;
            _remaining_size = 0;
        }

        // Try to receive a frame
        int recv_result = avcodec_receive_frame(_context, _frame);

        if(recv_result >= 0)
        {
            // A hardware frame stays on the GPU until get() asks for it (#71).
            if(_gaps && !_gap_take_output())
                return (_parse_input && _remaining_size > 0) ? decode() : R_CODEC_STATE_HUNGRY;
            return R_CODEC_STATE_HAS_OUTPUT;
        }
        else if (recv_result == AVERROR_EOF)
            return R_CODEC_STATE_EOF;
        else if (recv_result == AVERROR(EAGAIN))
        {
            // Decoder needs more data - if parsing, try to feed more
            if(_parse_input && _remaining_size > 0)
                return decode();
            return R_CODEC_STATE_HUNGRY;
        }
        else {
            R_LOG_ERROR("Failed to receive frame: %s", _ff_rc_to_msg(recv_result).c_str());
            return R_CODEC_STATE_HUNGRY;
        }
    }
    else if (send_result == AVERROR(EAGAIN)) {
        // Decoder buffers full, try to get a frame first
        int recv_result = avcodec_receive_frame(_context, _frame);

        if (recv_result >= 0)
        {
            // The packet wasn't sent. Hiding this picture leaves the caller
            // nothing to take, so send it now rather than let the caller move
            // on: losing it would be a new gap (or the awaited IDR).
            if(_gaps && !_gap_take_output())
                return decode();
            return R_CODEC_STATE_AGAIN_HAS_OUTPUT;
        }
        else
            return R_CODEC_STATE_HUNGRY;
    }
    else if (send_result == AVERROR_EOF) {
        return R_CODEC_STATE_EOF;
    }
    else {
        // One line per run of failures, then one every few seconds: a decoder that refuses every packet until the
        // next key frame logged this tens of thousands of times in two hours.
        _send_failure_run.set_every(std::chrono::milliseconds(g_failure_window_ms.load()));
        if(_send_failure_run.failed(std::chrono::steady_clock::now()))
            R_LOG_ERROR("Failed to send packet: %s (%llu failed in a row)", _ff_rc_to_msg(send_result).c_str(),
                        (unsigned long long)_send_failure_run.count());
        // A GPU fault leaves a hardware decoder's device dead: every send fails like this from then on, and it never
        // recovers (new decoders fall back already, when they can't create the device).
        if(_hw_accel != r_hw_accel::none && send_result == AVERROR_EXTERNAL &&
           ++_hw_send_failures >= R_HW_DECODE_FAILURES_TO_FALL_BACK)
            _fall_back_to_software(send_result);
        return R_CODEC_STATE_HUNGRY;
    }
}

int r_video_decoder::_open_context()
{
    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "strict", "experimental", 0);
    int ret = g_open ? g_open(_context, _codec, &opts) : avcodec_open2(_context, _codec, &opts);
    av_dict_free(&opts);
    return ret;
}

int r_video_decoder::_send_packet(const AVPacket* packet)
{
    return g_send_packet ? g_send_packet(_context, packet) : avcodec_send_packet(_context, packet);
}

// The same stream, decoded in software from here: a new context for the codec, with the extradata, and no device.
// The parser and the scalers are kept. Pictures until the next key frame may be damaged, as after any lost packets.
void r_video_decoder::_fall_back_to_software(int rc)
{
    R_LOG_WARNING("r_video_decoder: %s decode failed %d times in a row (%s); decoding this stream in software from here",
                  _accel_name(_hw_accel), _hw_send_failures, _ff_rc_to_msg(rc).c_str());
    _rebuild_in_software();
}

void r_video_decoder::_rebuild_in_software()
{
    _rebuild(r_hw_accel::none, nullptr);
}

void r_video_decoder::_try_hw_again()
{
    const auto accel = _hw_retry_accel;
    string why;
    AVBufferRef* device = nullptr;
    int ret = r_hw_device_create(&device, r_hw_accel_to_device_type(accel), why);
    if(ret >= 0 && device)
    {
        _hw_retry_accel = r_hw_accel::none;
        R_LOG_INFO("r_video_decoder: %s decode available now; decoding in hardware from this key frame", _accel_name(accel));
        _rebuild(accel, device);
        return;
    }
    if(device)
        av_buffer_unref(&device);
    if(--_hw_retries_left <= 0)
    {
        _hw_retry_accel = r_hw_accel::none;
        R_LOG_WARNING("r_video_decoder: %s decode still unavailable after %d more tries; decoding this stream in software: %s",
                      _accel_name(accel), R_HW_DEVICE_RETRIES, (_ff_rc_to_msg(ret) + (why.empty() ? string() : ": " + why)).c_str());
        return;
    }
    _hw_retry_delay_ms = (std::min)(_hw_retry_delay_ms * 2, R_HW_DEVICE_RETRY_MAX_MS);
    _hw_retry_at = hw_retry_now() + chrono::milliseconds(_hw_retry_delay_ms);
}

// A new context for the codec, with the extradata: in software (accel none), or on `device` (whose reference this
// takes). The parser and the scalers are kept.
void r_video_decoder::_rebuild(r_hw_accel accel, AVBufferRef* device)
{
    vector<uint8_t> extradata;
    if(_context && _context->extradata && _context->extradata_size > 0)
        extradata.assign(_context->extradata, _context->extradata + _context->extradata_size);

    av_frame_unref(_frame);
    if(_sw_frame)
        av_frame_free(&_sw_frame);
    _gaps.reset();
    avcodec_free_context(&_context);
    if(_hw_device_ctx)
        av_buffer_unref(&_hw_device_ctx);
    _hw_accel = r_hw_accel::none;
    _hw_pix_fmt = AV_PIX_FMT_NONE;
    _hw_send_failures = 0;
    _codec_opened = false;

    _context = avcodec_alloc_context3(_codec);
    if(!_context)
        R_THROW(("Failed to allocate context"));
    if(!extradata.empty())
    {
        _context->extradata = (uint8_t*)av_mallocz(extradata.size() + AV_INPUT_BUFFER_PADDING_SIZE);
        if(!_context->extradata)
            R_THROW(("Unable to allocate extradata."));
        memcpy(_context->extradata, extradata.data(), extradata.size());
        _context->extradata_size = (int)extradata.size();
    }
    if(accel != r_hw_accel::none)
    {
        _hw_accel = accel;
        _hw_device_ctx = device;
        _hw_pix_fmt = r_hw_accel_get_pix_fmt(_codec, r_hw_accel_to_device_type(accel));
        _sw_frame = av_frame_alloc();
        if(!_sw_frame)
            R_THROW(("Failed to allocate sw frame"));
        _context->thread_count = 1;  // hw handles parallelism
        if(_codec_id == AV_CODEC_ID_H264 && _hw_accel == r_hw_accel::videotoolbox)
            _gaps = make_unique<gap_guard>();
    }
    else if(_codec->capabilities & AV_CODEC_CAP_FRAME_THREADS)
        _context->thread_type = FF_THREAD_FRAME;
    else if(_codec->capabilities & AV_CODEC_CAP_SLICE_THREADS)
        _context->thread_type = FF_THREAD_SLICE;
    else _context->thread_count = 1;
    _context->flags |= AV_CODEC_FLAG_LOW_DELAY;
    _context->workaround_bugs = FF_BUG_AUTODETECT;
}

r_codec_state r_video_decoder::flush()
{
    _open_codec();

    _release_hw_frame();

    // AVERROR_EOF: an earlier call already said there is no more input. The decoder can hold more than the one picture that
    // call gave.
    int ret = avcodec_send_packet(_context, nullptr);
    if(ret == AVERROR(EAGAIN) || ret == AVERROR_EOF)
        return _flush_receive();
    else if(ret < 0)
        R_THROW(("Failed to flush decoder: %s", _ff_rc_to_msg(ret).c_str()));

    return _flush_receive();
}

void r_video_decoder::restart()
{
    _release_hw_frame();
    _remaining_size = 0;
    if(_codec_opened)
        avcodec_flush_buffers(_context);
    if(_gaps)
        _gaps->restart();
}

// The next picture still in the decoder, skipping any held back after lost frames.
r_codec_state r_video_decoder::_flush_receive()
{
    while(true)
    {
        auto rf_ret = avcodec_receive_frame(_context, _frame);
        if(rf_ret == AVERROR(EAGAIN) || rf_ret == AVERROR_EOF)
            return R_CODEC_STATE_EOF;
        else if(rf_ret < 0)
            R_THROW(("Failed to flush decoder: %s", _ff_rc_to_msg(rf_ret).c_str()));

        if(!_gaps || _gap_take_output())
            return R_CODEC_STATE_HAS_OUTPUT;
    }
}

int64_t r_video_decoder::output_pts() const
{
    return _frame ? _frame->pts : AV_NOPTS_VALUE;
}

shared_ptr<vector<uint8_t>> r_video_decoder::get(AVPixelFormat output_format, uint16_t output_width, uint16_t output_height, int alignment)
{
    // A hardware decoder's frame stays on the GPU until it is asked for: the
    // download is a full-resolution copy, and callers that decode every frame
    // but keep only some (a 30 fps camera at 15 fps out) skip it for the rest.
    // Doing it here also covers frames from flush() and the EAGAIN path.
    if(_hw_accel != r_hw_accel::none && _frame->format == _hw_pix_fmt)
    {
        int tr = av_hwframe_transfer_data(_sw_frame, _frame, 0);
        if(tr < 0)
            R_THROW(("Failed to transfer hw frame to cpu: %s", _ff_rc_to_msg(tr).c_str()));
        // The transfer copies only the picture: its pts (output_pts()) and the rest come across too.
        av_frame_copy_props(_sw_frame, _frame);
        av_frame_unref(_frame);
        av_frame_move_ref(_frame, _sw_frame);
    }

    // Use frame properties directly: in the hw path _context->pix_fmt is the
    // hw pixel format, but after transfer _frame holds the sw format.
    r_scaler_state state;
    state.input_format = (AVPixelFormat)_frame->format;
    state.input_width = (uint16_t)_frame->width;
    state.input_height = (uint16_t)_frame->height;
    state.output_format = output_format;
    state.output_width = output_width;
    state.output_height = output_height;

    // Reject bad output dimensions up front. Without this, output_width == 0
    // reaches av_image_get_buffer_size(), which returns AVERROR(EINVAL) — a
    // NEGATIVE int that then gets converted to vector's size_type below, asking
    // for ~18 exabytes and throwing length_error from deep inside a decode. The
    // dimensions are caller-supplied (ultimately HTTP query args), so this is
    // reachable from outside; fail with something that names the problem.
    if(output_width == 0 || output_height == 0)
        R_THROW(("Invalid output dimensions for decode: %ux%u.",
                 (unsigned)output_width, (unsigned)output_height));

    auto found = _scalers.find(state);

    if(found == end(_scalers))
    {
        _scalers[state] = sws_getContext(
            _frame->width,
            _frame->height,
            (AVPixelFormat)_frame->format,
            output_width,
            output_height,
            output_format,
            SWS_BILINEAR,
            NULL,
            NULL,
            NULL
        );
    }

    // sws_getContext() returns NULL for any conversion swscale won't do
    // (unsupported format pair, out-of-range dimensions). That NULL was being
    // cached in _scalers and handed straight to sws_scale() below, which
    // dereferences it — an access violation reported against r_av rather than
    // an error naming the actual conversion that isn't supported.
    if(!_scalers[state])
    {
        _scalers.erase(state);  // don't cache the failure
        R_THROW(("Failed to create scaler: %dx%d fmt %d -> %ux%u fmt %d.",
                 _frame->width, _frame->height, (int)_frame->format,
                 (unsigned)output_width, (unsigned)output_height, (int)output_format));
    }

    auto output_image_size = av_image_get_buffer_size(output_format, output_width, output_height, alignment);

    if(output_image_size < 0)
        R_THROW(("Failed to compute image buffer size for %ux%u: %s",
                 (unsigned)output_width, (unsigned)output_height,
                 _ff_rc_to_msg(output_image_size).c_str()));

    auto result = make_shared<vector<uint8_t>>((size_t)output_image_size);

    uint8_t* fields[AV_NUM_DATA_POINTERS];
    int linesizes[AV_NUM_DATA_POINTERS];

    auto ret = av_image_fill_arrays(fields, linesizes, result->data(), output_format, output_width, output_height, alignment);

    if(ret < 0)
        R_THROW(("Failed to fill arrays for picture: %s", _ff_rc_to_msg(ret).c_str()));

    ret = sws_scale(_scalers[state],
                    _frame->data,
                    _frame->linesize,
                    0,
                    _frame->height,
                    fields,
                    linesizes);

    if(ret < 0)
        R_THROW(("sws_scale() failed: %s", _ff_rc_to_msg(ret).c_str()));

    return result;
}

uint16_t r_video_decoder::input_width() const
{
    return (uint16_t)_context->width;
}

uint16_t r_video_decoder::input_height() const
{
    return (uint16_t)_context->height;
}

void r_video_decoder::set_low_latency()
{
    if(_codec_opened || _hw_accel != r_hw_accel::none || !_codec || !_context)
        return;
    if(_codec->capabilities & AV_CODEC_CAP_SLICE_THREADS)
        _context->thread_type = FF_THREAD_SLICE;
    else
        _context->thread_count = 1;
}

r_hw_accel r_video_decoder::hw_accel() const
{
    return _hw_accel;
}

void r_video_decoder::set_log_tag(const string& tag)
{
    if(_gaps)
        _gaps->tag = tag;
}

r_decoder_gap_stats r_video_decoder::gap_stats() const
{
    return _gaps ? _gaps->stats : r_decoder_gap_stats();
}

// Called with each packet the hardware decoder accepted.
void r_video_decoder::_gap_after_send(const uint8_t* data, size_t size, int64_t pts)
{
    auto& g = *_gaps;
    auto r = g.tracker.feed(data, size);

    if(r == r_h264_frame_num_tracker::IDR)
    {
        g.end_episode();
        g.gop.clear();
        g.gop_bytes = 0;
        g.gop_ok = true;
    }

    if(g.gop_ok)
    {
        vector<uint8_t> copy(size + AV_INPUT_BUFFER_PADDING_SIZE, 0);
        memcpy(copy.data(), data, size);
        g.gop.push_back({std::move(copy), size, pts});
        g.gop_bytes += size;
        if(g.gop_bytes > GAP_MAX_GOP_BYTES)
        {
            g.gop_ok = false;
            g.gop.clear();
            g.gop_bytes = 0;
        }
    }

    if(r == r_h264_frame_num_tracker::GAP)
    {
        ++g.stats.gaps;
        if(!g.hiding)
        {
            g.hiding = true;
            g.pictures_since_gap = 0;
            g.episode_gaps = 0;
            g.episode_hidden = 0;
            g.episode_software = 0;
        }
        ++g.episode_gaps;
    }

    if(!g.hiding)
        return;

    if(g.sw_ctx)
    {
        g.sw_decode(data, size, pts);
        return;
    }

    if(r != r_h264_frame_num_tracker::NO_PICTURE)
        ++g.pictures_since_gap;

    double fps = (_context->framerate.num > 0 && _context->framerate.den > 0) ? av_q2d(_context->framerate) : 0.0;
    if(fps < 1.0 || fps > 120.0)
        fps = 30.0;
    if(!g.gop_ok || (double)g.pictures_since_gap < GAP_FREEZE_SECONDS * fps)
        return;

    // No keyframe yet: decode the rest of this GOP in software, starting from its IDR.
    g.sw_ctx = avcodec_alloc_context3(_codec);
    g.sw_out = av_frame_alloc();
    if(g.sw_ctx && g.sw_out && _context->extradata && _context->extradata_size > 0)
    {
        g.sw_ctx->extradata = (uint8_t*)av_mallocz(_context->extradata_size + AV_INPUT_BUFFER_PADDING_SIZE);
        if(g.sw_ctx->extradata)
        {
            memcpy(g.sw_ctx->extradata, _context->extradata, _context->extradata_size);
            g.sw_ctx->extradata_size = _context->extradata_size;
        }
    }
    if(g.sw_ctx)
    {
        g.sw_ctx->thread_type = FF_THREAD_SLICE;  // frame threads would delay output
        g.sw_ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
    }
    if(!g.sw_ctx || !g.sw_out || avcodec_open2(g.sw_ctx, _codec, nullptr) < 0)
    {
        R_LOG_ERROR("video decode%s%s: could not open a software decoder for the rest of the GOP; holding until the next keyframe",
                    g.tag.empty() ? "" : " ", g.tag.c_str());
        if(g.sw_out)
            av_frame_free(&g.sw_out);
        if(g.sw_ctx)
            avcodec_free_context(&g.sw_ctx);
        g.gop_ok = false;  // don't retry every packet
        return;
    }
    // The last SPS/PPS seen, in case this GOP doesn't carry its own.
    auto ps = g.tracker.parameter_sets();
    if(!ps.empty())
    {
        ps.resize(ps.size() + AV_INPUT_BUFFER_PADDING_SIZE, 0);
        g.sw_decode(ps.data(), ps.size() - AV_INPUT_BUFFER_PADDING_SIZE, AV_NOPTS_VALUE);
    }
    for(auto& p : g.gop)
        g.sw_decode(p.data.data(), p.size, p.pts);
}

// Called with each picture the hardware decoder put out (in _frame): false
// to hide it; with a software picture to show instead, that replaces it.
bool r_video_decoder::_gap_take_output()
{
    auto& g = *_gaps;
    if(!g.hiding)
        return true;

    av_frame_unref(_frame);
    if(g.sw_ctx && g.sw_out_ready)
    {
        av_frame_move_ref(_frame, g.sw_out);
        g.sw_out_ready = false;
        ++g.stats.software_pictures;
        ++g.episode_software;
        return true;
    }
    ++g.stats.hidden_pictures;
    ++g.episode_hidden;
    return false;
}

void r_video_decoder::_release_hw_frame()
{
    if(_frame && _hw_accel != r_hw_accel::none && _frame->format == _hw_pix_fmt)
        av_frame_unref(_frame);
}

void r_video_decoder::_clear()
{
    _gaps.reset();

    for(auto s : _scalers)
        sws_freeContext(s.second);
    _scalers.clear();

    if(_sw_frame)
    {
        av_frame_free(&_sw_frame);
        _sw_frame = nullptr;
    }
    if(_frame)
    {
        av_frame_free(&_frame);
        _frame = nullptr;
    }
    if(_parser)
    {
        av_parser_close(_parser);
        _parser = nullptr;
    }
    if(_context)
    {
        if(_context->extradata)
        {
            av_free(_context->extradata);
            _context->extradata = nullptr;
            _context->extradata_size = 0;
        }
        avcodec_free_context(&_context);
        _context = nullptr;
    }
    if(_hw_device_ctx)
    {
        av_buffer_unref(&_hw_device_ctx);
        _hw_device_ctx = nullptr;
    }
}
