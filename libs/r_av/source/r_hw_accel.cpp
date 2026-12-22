
#include "r_av/r_hw_accel.h"
#include "r_utils/r_logger.h"

#include <cstdarg>
#include <map>
#include <mutex>
#include <set>
#include <tuple>

extern "C"
{
#include <libavutil/pixdesc.h>
}

using namespace r_av;

namespace
{
    // Both probe functions below answer a question about the MACHINE — which
    // hardware backends exist and work — and they answer it by actually
    // creating and then destroying a hardware device context per candidate.
    // That is expensive, and repeating it is genuinely dangerous.
    //
    // A crash dump (2026-08-03) caught it: every /jpg and /webp request routes
    // through _decode_single_frame, which called r_find_best_hw_accel() before
    // constructing its decoder. With the cloud plugin's ~22 snapshot workers
    // driving those endpoints, revere was creating and tearing down D3D11
    // devices continuously from many threads at once. Intel's user-mode driver
    // eventually fail-fasted inside the device destructor:
    //
    //   r_ws::_get_jpg -> query_get_jpg -> _decode_single_frame
    //     -> r_find_best_hw_accel -> av_buffer_unref
    //     -> d3d11!NDXGI::CDevice::~CDevice -> igd10umt64xe!... -> int 29h
    //
    // The answer cannot change while the process runs, so probe once per codec
    // and remember it. The lock is deliberately held ACROSS the probe, not just
    // around the cache: that way at most one hardware device probe is ever in
    // flight, instead of one per concurrent request.
    std::mutex g_probe_lok;
    std::map<AVCodecID, r_hw_accel> g_decoder_cache;
    std::map<AVCodecID, r_hw_accel> g_encoder_cache;

    // FFmpeg says why a device couldn't be created only in its log, which
    // otherwise goes to stderr (nowhere, on Windows). While r_hw_device_create
    // runs, this thread's error and warning lines are also kept for the caller.
    // Other threads, and other times, log as before.
    thread_local std::string* t_device_log = nullptr;
    std::once_flag g_log_callback_once;
    int (*g_device_create)(AVBufferRef**, AVHWDeviceType) = nullptr;
    int (*g_encoder_open)(AVCodecContext*, const AVCodec*, AVDictionary**) = nullptr;

    void _log_callback(void* avcl, int level, const char* fmt, va_list vl)
    {
        if(t_device_log && level <= AV_LOG_WARNING)
        {
            va_list copy;
            va_copy(copy, vl);
            char line[512];
            int print_prefix = 1;
            av_log_format_line(avcl, level, fmt, copy, line, sizeof(line), &print_prefix);
            va_end(copy);
            t_device_log->append(line);
        }
        av_log_default_callback(avcl, level, fmt, vl);
    }
}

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

AVHWDeviceType r_av::r_hw_accel_to_device_type(r_hw_accel accel)
{
    switch(accel)
    {
        case r_hw_accel::cuda:         return AV_HWDEVICE_TYPE_CUDA;
        case r_hw_accel::qsv:          return AV_HWDEVICE_TYPE_QSV;
        case r_hw_accel::d3d11va:      return AV_HWDEVICE_TYPE_D3D11VA;
        case r_hw_accel::vaapi:        return AV_HWDEVICE_TYPE_VAAPI;
        case r_hw_accel::videotoolbox: return AV_HWDEVICE_TYPE_VIDEOTOOLBOX;
        default:                       return AV_HWDEVICE_TYPE_NONE;
    }
}

namespace
{
    // Runs `call` with this thread's FFmpeg error and warning lines kept in `why`, as one line.
    template<typename F>
    int _with_logged_why(std::string& why, F call)
    {
        std::call_once(g_log_callback_once, [] { av_log_set_callback(_log_callback); });
        std::string logged;
        t_device_log = &logged;
        int ret = call();
        t_device_log = nullptr;
        // One line: FFmpeg's pieces end in newlines.
        why.clear();
        for(char c : logged)
        {
            if(c == '\n' || c == '\r')
            {
                if(!why.empty() && why.back() != ' ')
                    why += ' ';
            }
            else why += c;
        }
        while(!why.empty() && why.back() == ' ')
            why.pop_back();
        return ret;
    }
}

bool r_av::r_hw_device_failure_is_temporary(int ret, const std::string& why)
{
    return ret == AVERROR(ENOMEM) || why.find("OUT_OF_MEMORY") != std::string::npos ||
           why.find("DEVICE_UNAVAILABLE") != std::string::npos;
}

void r_av::r_hw_accel_probe_forget()
{
    std::lock_guard<std::mutex> probe_guard(g_probe_lok);
    g_decoder_cache.clear();
    g_encoder_cache.clear();
}

int r_av::r_hw_device_create(AVBufferRef** device_ctx, AVHWDeviceType device_type, std::string& why)
{
    return _with_logged_why(why, [&] {
        return g_device_create ? g_device_create(device_ctx, device_type)
                               : av_hwdevice_ctx_create(device_ctx, device_type, nullptr, nullptr, 0);
    });
}

int r_av::r_hw_encoder_open(AVCodecContext* context, const AVCodec* codec, AVDictionary** opts, std::string& why)
{
    return _with_logged_why(why, [&] {
        return g_encoder_open ? g_encoder_open(context, codec, opts) : avcodec_open2(context, codec, opts);
    });
}

void r_av::r_hw_encoder_open_override(int (*open)(AVCodecContext*, const AVCodec*, AVDictionary**))
{
    g_encoder_open = open;
}

void r_av::r_hw_device_create_override(int (*create)(AVBufferRef**, AVHWDeviceType))
{
    g_device_create = create;
}

AVPixelFormat r_av::r_hw_accel_get_pix_fmt(const AVCodec* codec, AVHWDeviceType device_type)
{
    for(int i = 0; ; ++i)
    {
        const AVCodecHWConfig* config = avcodec_get_hw_config(codec, i);
        if(!config)
            break;
        if((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
           config->device_type == device_type)
            return config->pix_fmt;
    }
    return AV_PIX_FMT_NONE;
}

const char* r_av::r_hw_accel_encoder_name(r_hw_accel accel, AVCodecID codec_id)
{
    bool h265 = (codec_id == AV_CODEC_ID_HEVC);
    switch(accel)
    {
        case r_hw_accel::cuda:         return h265 ? "hevc_nvenc"        : "h264_nvenc";
        case r_hw_accel::qsv:          return h265 ? "hevc_qsv"          : "h264_qsv";
        case r_hw_accel::vaapi:        return h265 ? "hevc_vaapi"        : "h264_vaapi";
        case r_hw_accel::videotoolbox: return h265 ? "hevc_videotoolbox" : "h264_videotoolbox";
        default:                       return nullptr;  // d3d11va is decode-only
    }
}

AVPixelFormat r_av::r_hw_accel_encoder_pix_fmt(r_hw_accel accel)
{
    switch(accel)
    {
        case r_hw_accel::qsv:
        case r_hw_accel::vaapi:  return AV_PIX_FMT_NV12;
        default:                 return AV_PIX_FMT_YUV420P;
    }
}

// For the probes below: makes and frees `accel`'s device. When it can't be made, logs one line saying why, and if the
// failure may pass (r_hw_device_failure_is_temporary), keeps the backend in `busy` unless an earlier one is there:
// the backend is here, its GPU just short of memory or held by another process (or a Revere that just exited).
static bool _device_works(r_hw_accel accel, AVCodecID codec_id, const char* use, r_hw_accel& busy)
{
    AVBufferRef* hw_device_ctx = nullptr;
    std::string why;
    int ret = r_hw_device_create(&hw_device_ctx, r_hw_accel_to_device_type(accel), why);
    if(ret >= 0)
    {
        av_buffer_unref(&hw_device_ctx);
        return true;
    }

    char errbuf[256];
    av_strerror(ret, errbuf, sizeof(errbuf));
    if(r_hw_device_failure_is_temporary(ret, why))
    {
        if(busy == r_hw_accel::none)
            busy = accel;
        R_LOG_WARNING("r_av: %s %s for codec %d couldn't make its device just now: %s%s%s", _accel_name(accel), use,
                      (int)codec_id, errbuf, why.empty() ? "" : ": ", why.c_str());
    }
    else
        R_LOG_INFO("r_av: %s %s for codec %d unavailable: %s%s%s", _accel_name(accel), use, (int)codec_id, errbuf,
                   why.empty() ? "" : ": ", why.c_str());
    return false;
}

r_hw_accel r_av::r_find_best_hw_accel_encoder(AVCodecID codec_id)
{
    // See the note on g_probe_lok: probe at most once per codec, and never
    // concurrently.
    std::lock_guard<std::mutex> probe_guard(g_probe_lok);

    auto cached = g_encoder_cache.find(codec_id);
    if(cached != g_encoder_cache.end())
        return cached->second;

#if defined(IS_WINDOWS)
    static const r_hw_accel candidates[] = {
        r_hw_accel::cuda,
        r_hw_accel::qsv,
        r_hw_accel::none
    };
#elif defined(IS_MACOS)
    static const r_hw_accel candidates[] = {
        r_hw_accel::videotoolbox,
        r_hw_accel::none
    };
#else  // Linux
    // Only cuda, so AMD and Intel GPUs encode in software. (Decoding with them isn't affected.)
    // vaapi: its encoders take only frames already on a VAAPI device, and r_video_encoder gives them NV12 in memory
    // and no device, so they never open; its device can be made all the same, so here it would be the answer.
    // qsv: not tested on Linux yet, and only an encoder that won't open falls back to software: one that fails later
    // throws.
    static const r_hw_accel candidates[] = {
        r_hw_accel::cuda,
        r_hw_accel::none
    };
#endif

    r_hw_accel busy = r_hw_accel::none;   // the first backend whose device couldn't be made just now
    for(auto accel : candidates)
    {
        if(accel == r_hw_accel::none)
            break;

        const char* enc_name = r_hw_accel_encoder_name(accel, codec_id);
        if(!enc_name)
            continue;

        if(!avcodec_find_encoder_by_name(enc_name))
        {
            continue;
        }

        if(r_hw_accel_to_device_type(accel) != AV_HWDEVICE_TYPE_NONE && !_device_works(accel, codec_id, "encode", busy))
            continue;

        g_encoder_cache[codec_id] = accel;
        R_LOG_INFO("r_av: hardware encoder for codec %d -> %s (probed once, cached)",
                   (int)codec_id, _accel_name(accel));
        return accel;
    }

    if(busy != r_hw_accel::none)
    {
        // Nothing else works, so the busy backend is the answer, kept like any other: each new encoder tries it and
        // encodes in software while it can't (r_video_encoder), where "none" would rule it out for the life of the
        // process.
        g_encoder_cache[codec_id] = busy;
        R_LOG_WARNING("r_av: hardware encoder for codec %d -> %s, though its device couldn't be made just now "
                      "(each new encoder tries it again)", (int)codec_id, _accel_name(busy));
        return busy;
    }

    g_encoder_cache[codec_id] = r_hw_accel::none;
    return r_hw_accel::none;
}

r_hw_accel r_av::r_find_best_hw_accel(AVCodecID codec_id)
{
    // See the note on g_probe_lok: probe at most once per codec, and never
    // concurrently. This is the path that was being hit per /jpg request.
    std::lock_guard<std::mutex> probe_guard(g_probe_lok);

    auto cached = g_decoder_cache.find(codec_id);
    if(cached != g_decoder_cache.end())
        return cached->second;

    const AVCodec* codec = avcodec_find_decoder(codec_id);
    if(!codec)
    {
        g_decoder_cache[codec_id] = r_hw_accel::none;
        return r_hw_accel::none;
    }

#if defined(IS_WINDOWS)
    static const r_hw_accel candidates[] = {
        r_hw_accel::cuda,
        r_hw_accel::qsv,
        r_hw_accel::d3d11va,
        r_hw_accel::none
    };
#elif defined(IS_MACOS)
    static const r_hw_accel candidates[] = {
        r_hw_accel::videotoolbox,
        r_hw_accel::none
    };
#else  // Linux
    static const r_hw_accel candidates[] = {
        r_hw_accel::cuda,
        r_hw_accel::vaapi,
        r_hw_accel::qsv,
        r_hw_accel::none
    };
#endif

    r_hw_accel busy = r_hw_accel::none;   // the first backend whose device couldn't be made just now
    for(auto accel : candidates)
    {
        if(accel == r_hw_accel::none)
            break;

        auto device_type = r_hw_accel_to_device_type(accel);

        if(r_hw_accel_get_pix_fmt(codec, device_type) == AV_PIX_FMT_NONE)
        {
            continue;
        }

        // A busy backend is passed for now: a later one that works is taken before it; failing that, it's the answer
        // below.
        if(!_device_works(accel, codec_id, "decode", busy))
            continue;

        g_decoder_cache[codec_id] = accel;
        R_LOG_INFO("r_av: hardware decoder for codec %d -> %s (probed once, cached)",
                   (int)codec_id, _accel_name(accel));
        return accel;
    }

    if(busy != r_hw_accel::none)
    {
        // Nothing else works, so the busy backend is the answer, kept like any other: a decoder that can't make its
        // device decodes in software and tries it again at later key frames (R_HW_DEVICE_RETRIES), which "none" would
        // rule out for the life of the process. (Probing again later instead would repeat the device creation the
        // note on g_probe_lok warns of.)
        g_decoder_cache[codec_id] = busy;
        R_LOG_WARNING("r_av: hardware decoder for codec %d -> %s, though its device couldn't be made just now "
                      "(decoders will try it again)", (int)codec_id, _accel_name(busy));
        return busy;
    }

    g_decoder_cache[codec_id] = r_hw_accel::none;
    return r_hw_accel::none;
}

namespace
{
    // The formats hardware decode failed on: codec, profile, software pixel format.
    std::mutex g_failed_formats_lok;
    std::set<std::tuple<int, int, int>> g_failed_formats;
}

void r_av::r_hw_accel_format_failed(AVCodecID codec_id, int profile, AVPixelFormat sw_pix_fmt)
{
    std::lock_guard<std::mutex> g(g_failed_formats_lok);
    if(!g_failed_formats.insert({(int)codec_id, profile, (int)sw_pix_fmt}).second)
        return;
    auto fmt = av_get_pix_fmt_name(sw_pix_fmt);
    R_LOG_WARNING("r_av: hardware decode for codec %d, profile %d, %s failed on this machine's driver; streams in that format decode in software from now on",
                  (int)codec_id, profile, fmt ? fmt : "unknown format");
}

bool r_av::r_hw_accel_format_failed_before(AVCodecID codec_id, int profile, AVPixelFormat sw_pix_fmt)
{
    std::lock_guard<std::mutex> g(g_failed_formats_lok);
    return g_failed_formats.count({(int)codec_id, profile, (int)sw_pix_fmt}) > 0;
}
