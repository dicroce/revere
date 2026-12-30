
#include "r_av/r_muxer.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_string_utils.h"

using namespace std;
using namespace r_av;
using namespace r_utils;
using namespace r_utils::r_std_utils;

AVCodecID r_av::encoding_to_av_codec_id(const string& codec_name)
{
    auto lower_codec_name = r_string_utils::to_lower(codec_name);
    if(lower_codec_name == "h264")
        return AV_CODEC_ID_H264;
    else if(lower_codec_name == "h265" || lower_codec_name == "hevc")
        return AV_CODEC_ID_HEVC;
    else if(lower_codec_name == "mp4a-latm")
        return AV_CODEC_ID_AAC_LATM;
    else if(lower_codec_name == "mpeg4-generic")
        return AV_CODEC_ID_AAC;
    else if(lower_codec_name == "pcmu")
        return AV_CODEC_ID_PCM_MULAW;
    else if(lower_codec_name == "pcma")
        return AV_CODEC_ID_PCM_ALAW;
    else if(lower_codec_name == "aac")
        return AV_CODEC_ID_AAC;

    R_THROW(("Unknown codec name."));
}

r_muxer::r_muxer(const std::string& path, bool output_to_buffer, const std::string& format_name) :
    _path(path),
    _output_to_buffer(output_to_buffer),
    _faststart(false),
    _fragmented(false),
    _format_name(format_name),
    _output_options(),
    _buffer(),
    _use_libsrt(false),
    _fc([](AVFormatContext* fc){avformat_free_context(fc);}),
    _video_stream(nullptr),
    _audio_stream(nullptr),
    _needs_finalize(false),
    _video_bsf([](AVBSFContext* bsf){av_bsf_free(&bsf);}),
    _audio_bsf([](AVBSFContext* bsf){av_bsf_free(&bsf);})

{
    const char* format = _format_name.empty() ? NULL : _format_name.c_str();
    avformat_alloc_output_context2(&_fc.raw(), NULL, format, _path.c_str());
    if(!_fc)
        R_THROW(("Unable to create libavformat output context"));

    if(_fc.get()->oformat->flags & AVFMT_GLOBALHEADER)
        _fc.get()->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    _fc.get()->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
}

r_muxer::~r_muxer()
{
    if(_needs_finalize)
    {
        try { finalize(); }
        catch(std::exception& ex) { R_LOG_ERROR("r_muxer finalize failed in destructor: %s", ex.what()); }
        catch(...) { R_LOG_ERROR("r_muxer finalize failed in destructor: unknown exception"); }
    }
    // An open() that failed after the SRT connection was made, or a finalize that threw before closing it.
    if(_srt)
        _close_libsrt();
}

void r_muxer::add_video_stream(AVRational frame_rate, AVCodecID codec_id, uint16_t w, uint16_t h, int profile, int level)
{
    auto codec = avcodec_find_encoder(codec_id);
    if(!codec)
        R_THROW(("Unable to find encoder stream."));

    _video_stream = avformat_new_stream(_fc.get(), codec);
    if(!_video_stream)
        R_THROW(("Unable to allocate AVStream."));

    _video_stream->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
    _video_stream->codecpar->codec_id = codec_id;
    _video_stream->codecpar->width = w;
    _video_stream->codecpar->height = h;
    _video_stream->codecpar->format = AV_PIX_FMT_YUV420P;
    _video_stream->codecpar->profile = profile;
    _video_stream->codecpar->level = level;
    
    _video_stream->time_base = {1, 90000};
    _video_stream->avg_frame_rate = frame_rate;
}

void r_muxer::add_audio_stream(AVCodecID codec_id, uint8_t channels, uint32_t sample_rate)
{
    auto codec = avcodec_find_encoder(codec_id);

    _audio_stream = avformat_new_stream(_fc.get(), codec);
    if(!_audio_stream)
        R_THROW(("Unable to allocate AVStream"));

    _audio_stream->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
    _audio_stream->codecpar->codec_id = codec_id;
#if LIBAVCODEC_VERSION_MAJOR >= 59
    _audio_stream->codecpar->ch_layout.order = AV_CHANNEL_ORDER_UNSPEC;
    _audio_stream->codecpar->ch_layout.nb_channels = channels;
#else
    _audio_stream->codecpar->channels = channels;
#endif
    _audio_stream->codecpar->sample_rate = sample_rate;
    _audio_stream->time_base.num = 1;
    _audio_stream->time_base.den = sample_rate;
}

void r_muxer::set_video_bitstream_filter(const std::string& filter_name)
{
    const AVBitStreamFilter *filter = av_bsf_get_by_name(filter_name.c_str());

    if(!filter)
        R_THROW(("Unable to find bitstream filter."));

    auto ret = av_bsf_alloc(filter, &_video_bsf.raw());
    if(ret < 0)
        R_STHROW(r_internal_exception, ("Unable to av_bsf_alloc()"));

    ret = avcodec_parameters_copy(_video_bsf.get()->par_in, _video_stream->codecpar);
    if (ret < 0)
        R_STHROW(r_internal_exception, ("Unable to avcodec_parameters_copy()"));

    ret = av_bsf_init(_video_bsf.get());
    if(ret < 0)
        R_STHROW(r_internal_exception, ("Unable to av_bsf_init()"));

    ret = avcodec_parameters_copy(_video_stream->codecpar, _video_bsf.get()->par_out);
    if (ret < 0)
        R_STHROW(r_internal_exception, ("Unable to avcodec_parameters_copy()"));
}

void r_muxer::set_audio_bitstream_filter(const std::string& filter_name)
{
    const AVBitStreamFilter *filter = av_bsf_get_by_name(filter_name.c_str());

    if(!filter)
        R_THROW(("Unable to find bitstream filter."));

    auto ret = av_bsf_alloc(filter, &_audio_bsf.raw());
    if(ret < 0)
        R_STHROW(r_internal_exception, ("Unable to av_bsf_alloc()"));

    ret = avcodec_parameters_copy(_audio_bsf.get()->par_in, _audio_stream->codecpar);
    if (ret < 0)
        R_STHROW(r_internal_exception, ("Unable to avcodec_parameters_copy()"));

    ret = av_bsf_init(_audio_bsf.get());
    if(ret < 0)
        R_STHROW(r_internal_exception, ("Unable to av_bsf_init()"));

    ret = avcodec_parameters_copy(_audio_stream->codecpar, _audio_bsf.get()->par_out);
    if (ret < 0)
        R_STHROW(r_internal_exception, ("Unable to avcodec_parameters_copy()"));
}

void r_muxer::set_video_extradata(const std::vector<uint8_t>& ed)
{
    if(!ed.empty())
    {
        if(_video_stream->codecpar->extradata)
            av_free(_video_stream->codecpar->extradata);

        _video_stream->codecpar->extradata = (uint8_t*)av_mallocz(ed.size() + AV_INPUT_BUFFER_PADDING_SIZE);
        memcpy(_video_stream->codecpar->extradata, &ed[0], ed.size());
        _video_stream->codecpar->extradata_size = (int)ed.size();
    }
}

void r_muxer::set_audio_extradata(const std::vector<uint8_t>& ed)
{
    if(!ed.empty())
    {
        if(_audio_stream->codecpar->extradata)
            av_free(_audio_stream->codecpar->extradata);

        _audio_stream->codecpar->extradata = (uint8_t*)av_mallocz(ed.size() + AV_INPUT_BUFFER_PADDING_SIZE);
        memcpy(_audio_stream->codecpar->extradata, &ed[0], ed.size());
        _audio_stream->codecpar->extradata_size = (int)ed.size();
    }
}

void r_muxer::set_max_interleave_delta(int64_t microseconds)
{
    _fc.get()->max_interleave_delta = microseconds;
}

void r_muxer::set_output_option(const std::string& key, const std::string& value)
{
    _output_options[key] = value;
}

void r_muxer::enable_faststart()
{
    if(_output_to_buffer)
        R_THROW(("enable_faststart() requires file output, not buffer output."));
    if(_fragmented)
        R_THROW(("enable_faststart() is incompatible with fragmented mp4."));
    _faststart = true;
}

void r_muxer::enable_fragmented_mp4()
{
    if(_faststart)
        R_THROW(("enable_fragmented_mp4() is incompatible with faststart."));
    _fragmented = true;
}

// libavformat 61 (FFmpeg 7) made the write callback's buffer const.
#if LIBAVFORMAT_VERSION_MAJOR >= 61
#define R_AVIO_WRITE_BUF const uint8_t*
#else
#define R_AVIO_WRITE_BUF uint8_t*
#endif

static int _srt_avio_write(void* opaque, R_AVIO_WRITE_BUF buf, int size)
{
    int n = static_cast<r_srt_output*>(opaque)->write(buf, size);
    return n < 0 ? AVERROR(EIO) : n;
}

// A multiple of the SRT payload (seven TS packets): each write the muxer's buffer makes is whole payloads.
static const int SRT_AVIO_BUFFER = 1316 * 16;

static bool _is_srt_url(const std::string& path)
{
    return path.size() > 6 && (path[0] == 's' || path[0] == 'S') && (path[1] == 'r' || path[1] == 'R') && (path[2] == 't' || path[2] == 'T') && path.compare(3, 3, "://") == 0;
}

void r_muxer::use_libsrt()
{
    _use_libsrt = true;
}

std::optional<r_srt_stats> r_muxer::srt_stats() const
{
    std::shared_ptr<r_srt_output> srt;
    {
        std::lock_guard<std::mutex> g(_srt_mutex);
        srt = _srt;
    }
    return srt ? srt->stats() : std::nullopt;
}

// An srt:// output through libsrt, when asked for and possible: the connection is ours, so its stats can be read.
// Anything it can't take (a URL with options a caller doesn't need) is left to FFmpeg, as before. A connection that
// fails throws, as FFmpeg's would, so the caller's retry of a fresh live input still applies.
bool r_muxer::_open_libsrt()
{
    if(!_use_libsrt || !r_srt_output::available() || !_is_srt_url(_path))
        return false;

    r_srt_endpoint endpoint;
    try
    {
        endpoint = r_parse_srt_url(_path);
    }
    catch(const std::exception& ex)
    {
        R_LOG_WARNING("r_muxer: an SRT URL libsrt output can't take (%s); using FFmpeg's srt", ex.what());
        return false;
    }

    auto srt = std::make_shared<r_srt_output>(endpoint);

    auto* buffer = static_cast<uint8_t*>(av_malloc(SRT_AVIO_BUFFER));
    if(!buffer)
        R_THROW(("Unable to allocate the SRT output buffer."));
    auto* pb = avio_alloc_context(buffer, SRT_AVIO_BUFFER, 1, srt.get(), nullptr, _srt_avio_write, nullptr);
    if(!pb)
    {
        av_free(buffer);
        R_THROW(("Unable to allocate the SRT output context."));
    }
    _fc.get()->pb = pb;
    _fc.get()->flags |= AVFMT_FLAG_CUSTOM_IO;
    {
        std::lock_guard<std::mutex> g(_srt_mutex);
        _srt = srt;
    }
    return true;
}

// Flush and free the custom output (the connection closes with the last reference).
void r_muxer::_close_libsrt()
{
    auto* pb = _fc.get() ? _fc.get()->pb : nullptr;
    if(pb)
    {
        avio_flush(pb);
        av_freep(&pb->buffer);
        avio_context_free(&pb);
        _fc.get()->pb = nullptr;
    }
    std::shared_ptr<r_srt_output> srt;
    {
        std::lock_guard<std::mutex> g(_srt_mutex);
        srt = std::move(_srt);
    }
    if(srt)
        srt->close();
}

void r_muxer::open()
{
    if(_fc.get()->nb_streams < 1)
        R_THROW(("Please add a stream before opening this muxer."));

    if(_output_to_buffer)
    {
        int res = avio_open_dyn_buf(&_fc.get()->pb);
        if(res < 0)
            R_THROW(("Unable to allocate a memory IO object: %s", ff_rc_to_msg(res).c_str()));
    }
    else if(_open_libsrt())
    {
        // pb is the SRT connection.
    }
    else
    {
        AVDictionary* opts = nullptr;
        for(const auto& kv : _output_options)
            av_dict_set(&opts, kv.first.c_str(), kv.second.c_str(), 0);

        int res = avio_open2(&_fc.get()->pb, _path.c_str(), AVIO_FLAG_WRITE, nullptr, &opts);

        av_dict_free(&opts);

        if(res < 0)
            R_THROW(("Unable to open output io context: %s", ff_rc_to_msg(res).c_str()));
    }

    AVDictionary* fmt_opts = nullptr;
    if(_faststart)
        av_dict_set(&fmt_opts, "movflags", "+faststart", 0);
    else if(_fragmented)
        // empty_moov: the init segment (ftyp+moov) carries no samples.
        // frag_keyframe: start a new fragment at each keyframe.
        // default_base_moof: self-contained moof byte offsets, required by MSE.
        av_dict_set(&fmt_opts, "movflags", "+frag_keyframe+empty_moov+default_base_moof", 0);

    int res = avformat_write_header(_fc.get(), fmt_opts ? &fmt_opts : nullptr);
    av_dict_free(&fmt_opts);
    if(res < 0)
    {
        // The output was opened above but _needs_finalize is still false, so neither finalize() nor the destructor
        // closes it (and the format context's deleter doesn't): a failed header (a codec the container can't take)
        // would leak the file handle, which on Windows keeps the file from being deleted, or the memory buffer.
        // An SRT output is closed here too (not left to the destructor, where closing it after a failed header was seen
        // to crash).
        if(_output_to_buffer)
        {
            uint8_t* discarded = nullptr;
            avio_close_dyn_buf(_fc.get()->pb, &discarded);
            av_free(discarded);
            _fc.get()->pb = nullptr;
        }
        else if(!_srt)
        {
            avio_closep(&_fc.get()->pb);
        }
        else
        {
            _close_libsrt();
        }
        R_THROW(("Unable to write header to output file: %s", ff_rc_to_msg(res).c_str()));
    }

    _needs_finalize = true;
}

static void _get_packet_defaults(AVPacket* pkt)
{
    pkt->buf = nullptr;
    pkt->pts = AV_NOPTS_VALUE;
    pkt->dts = AV_NOPTS_VALUE;
    pkt->data = nullptr;
    pkt->size = 0;
    pkt->stream_index = 0;
    pkt->flags = 0;
    pkt->side_data = nullptr;
    pkt->side_data_elems = 0;
    pkt->duration = 0;
    pkt->pos = -1;
}

void r_muxer::write_video_frame(uint8_t* p, size_t size, int64_t input_pts, int64_t input_dts, AVRational input_time_base, bool key)
{
    if(_fc.get()->pb == nullptr)
        R_THROW(("Please call open() before writing frames."));

    raii_ptr<AVPacket> input_pkt(av_packet_alloc(), [](AVPacket* pkt){av_packet_free(&pkt);});
    _get_packet_defaults(input_pkt.get());

    input_pkt.get()->stream_index = _video_stream->index;
    input_pkt.get()->data = p;
    input_pkt.get()->size = (int)size;
    input_pkt.get()->pts = av_rescale_q(input_pts, input_time_base, _video_stream->time_base);
    input_pkt.get()->dts = av_rescale_q(input_dts, input_time_base, _video_stream->time_base);
    input_pkt.get()->flags |= (key)?AV_PKT_FLAG_KEY:0;

    if(_video_bsf)
    {
        int res = av_bsf_send_packet(_video_bsf.get(), input_pkt.get());

        if(res < 0)
            R_THROW(("Unable to send packet to bitstream filter: %s", ff_rc_to_msg(res).c_str()));

        while(res == 0)
        {
            raii_ptr<AVPacket> output_pkt(av_packet_alloc(), [](AVPacket* pkt){av_packet_free(&pkt);});
            _get_packet_defaults(output_pkt.get());

            res = av_bsf_receive_packet(_video_bsf.get(), output_pkt.get());

            if(res == 0)
            {
                res = av_interleaved_write_frame(_fc.get(), output_pkt.get());
                if(res < 0)
                    R_THROW(("Unable to write frame to output file: %s", ff_rc_to_msg(res).c_str()));
            }
            else if(res == AVERROR(EAGAIN))
            {
                // no output packet, needs more input
                break;
            }
            else R_THROW(("Unable to receive packet from bitstream filter: %s", ff_rc_to_msg(res).c_str()));
        }
    }
    else
    {
        int res = av_interleaved_write_frame(_fc.get(), input_pkt.get());
        if(res < 0)
            R_THROW(("Unable to write video frame to output file: %s", ff_rc_to_msg(res).c_str()));
    }
}

void r_muxer::write_audio_frame(uint8_t* p, size_t size, int64_t input_pts, AVRational input_time_base)
{
    if(_fc.get()->pb == nullptr)
        R_THROW(("Please call open() before writing frames."));

    if(_fc.get()->pb == nullptr)
        R_THROW(("Please call open() before writing frames."));

    raii_ptr<AVPacket> input_pkt(av_packet_alloc(), [](AVPacket* pkt){av_packet_free(&pkt);});
    _get_packet_defaults(input_pkt.get());

    input_pkt.get()->stream_index = _audio_stream->index;
    input_pkt.get()->data = p;
    input_pkt.get()->size = (int)size;
    input_pkt.get()->pts = av_rescale_q(input_pts, input_time_base, _audio_stream->time_base);
    input_pkt.get()->dts = input_pkt.get()->pts;
    input_pkt.get()->flags = AV_PKT_FLAG_KEY;

    if(_audio_bsf)
    {
        int res = av_bsf_send_packet(_audio_bsf.get(), input_pkt.get());

        if(res < 0)
            R_THROW(("Unable to send packet to bitstream filter: %s", ff_rc_to_msg(res).c_str()));

        while(res == 0)
        {
            raii_ptr<AVPacket> output_pkt(av_packet_alloc(), [](AVPacket* pkt){av_packet_free(&pkt);});
            _get_packet_defaults(output_pkt.get());

            res = av_bsf_receive_packet(_audio_bsf.get(), output_pkt.get());

            if(res == 0)
            {
                res = av_interleaved_write_frame(_fc.get(), output_pkt.get());
                if(res < 0)
                    R_THROW(("Unable to write frame to output file: %s", ff_rc_to_msg(res).c_str()));
            }
            else if(res == AVERROR(EAGAIN))
            {
                // no output packet, needs more input
                break;
            }
            else R_THROW(("Unable to receive packet from bitstream filter: %s", ff_rc_to_msg(res).c_str()));
        }
    }
    else
    {
        int res = av_interleaved_write_frame(_fc.get(), input_pkt.get());
        if(res < 0)
            R_THROW(("Unable to write audio frame to output file: %s", ff_rc_to_msg(res).c_str()));
    }
}

void r_muxer::finalize()
{
    if(_needs_finalize)
    {
        _needs_finalize = false;
        int res = av_write_trailer(_fc.get());
        if(res < 0)
            R_THROW(("Unable to write trailer to output file: %s", ff_rc_to_msg(res).c_str()));

        if(_output_to_buffer)
        {
            // avio_close_dyn_buf hands back an av_malloc'd buffer; free it with
            // av_free (NOT av_freep, which expects a uint8_t** and would treat the
            // buffer's first bytes as a pointer to free).
            raii_ptr<uint8_t> fileBytes([](uint8_t* p){av_free(p);});
            int fileSize = avio_close_dyn_buf(_fc.get()->pb, &fileBytes.raw());
            _buffer.resize(fileSize);
            if(fileSize > 0)
                memcpy(&_buffer[0], fileBytes.get(), fileSize);
        }
        else if(_srt)
        {
            _close_libsrt();
        }
        else
        {
            res = avio_close(_fc.get()->pb);
            if(res < 0)
                R_THROW(("Unable to close output io context: %s", ff_rc_to_msg(res).c_str()));
        }
    }
}

const uint8_t* r_muxer::buffer() const
{
    if(!_output_to_buffer)
        R_THROW(("Please only call buffer() on muxers configured to output to buffer."));

    return &_buffer[0];
}

size_t r_muxer::buffer_size() const
{
    if(!_output_to_buffer)
        R_THROW(("Please only call buffer_size() on muxers configured to output to buffer."));

    return _buffer.size();
}
