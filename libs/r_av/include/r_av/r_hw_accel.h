
#ifndef r_av_r_hw_accel_h
#define r_av_r_hw_accel_h

extern "C"
{
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
}

#include "r_utils/r_macro.h"

#include <cstdint>
#include <string>

namespace r_av
{

enum class r_hw_accel
{
    none,
    cuda,         // NVIDIA (Windows & Linux)
    qsv,          // Intel Quick Sync (Windows & Linux)
    d3d11va,      // Windows D3D11VA
    vaapi,        // Linux / AMD
    videotoolbox  // macOS
};

// Probes available hardware in platform-preferred order and returns the best
// backend that can decode codec_id, or r_hw_accel::none for software fallback.
// The answer is kept for the life of the process, but for one case: CUDA passed
// over for another backend because its GPU was busy at the probe. A call checks
// CUDA again then, R_CUDA_RECHECK_MS apart at least, and once it works it is the
// answer (the encoder's too).
R_API r_hw_accel r_find_best_hw_accel(AVCodecID codec_id);
constexpr int64_t R_CUDA_RECHECK_MS = 10 * 60 * 1000;

// A decoder found that its hardware can't decode its stream after all: the device
// opened, but the driver refused the stream's format (a VAAPI driver without H.264,
// or without this profile or chroma format). It is remembered for that format only
// (codec, profile and software pixel format) on that backend (its pixel format,
// r_hw_accel_get_pix_fmt): a later stream in the same format decodes in software
// from the start instead of failing the same way, while other formats, and so other
// cameras, keep the hardware. r_find_best_hw_accel is unchanged.
R_API void r_hw_accel_format_failed(AVPixelFormat hw_pix_fmt, AVCodecID codec_id, int profile, AVPixelFormat sw_pix_fmt);

// True once r_hw_accel_format_failed has been called for this format on this backend.
R_API bool r_hw_accel_format_failed_before(AVPixelFormat hw_pix_fmt, AVCodecID codec_id, int profile, AVPixelFormat sw_pix_fmt);

// Probes available hardware encoders and returns the best backend, or none.
// Note: D3D11VA is decode-only and is never returned by this function.
R_API r_hw_accel r_find_best_hw_accel_encoder(AVCodecID codec_id);

// Utilities used internally by decoder/encoder — not part of the public API
// but exposed here so both can share them without duplication (the second is
// exported for the codec tests).
AVHWDeviceType r_hw_accel_to_device_type(r_hw_accel accel);
R_API AVPixelFormat r_hw_accel_get_pix_fmt(const AVCodec* codec, AVHWDeviceType device_type);

// Creates a hardware device context (av_hwdevice_ctx_create) and returns its
// result. On failure `why` gets the lines FFmpeg logged during the attempt:
// for CUDA, the call that failed and its CUDA error, which the return code
// alone (AVERROR_EXTERNAL, "Generic error in an external library") doesn't say.
R_API int r_hw_device_create(AVBufferRef** device_ctx, AVHWDeviceType device_type, std::string& why);

// Tests only: r_hw_device_create calls `create` instead of
// av_hwdevice_ctx_create (nullptr restores it).
R_API void r_hw_device_create_override(int (*create)(AVBufferRef**, AVHWDeviceType));

// Whether a failed r_hw_device_create (its result and `why`) may work a moment
// later: the GPU short of memory (CUDA_ERROR_OUT_OF_MEMORY, ENOMEM) or its
// devices taken by another process (CUDA_ERROR_DEVICE_UNAVAILABLE). Anything
// else (no driver, no device, not supported) is taken to last.
R_API bool r_hw_device_failure_is_temporary(int ret, const std::string& why);

// Tests only: forget what r_find_best_hw_accel and r_find_best_hw_accel_encoder
// found, so their next call probes again.
R_API void r_hw_accel_probe_forget();

// Tests only: the clock CUDA's checks are timed by, in milliseconds (nullptr
// restores steady_clock).
R_API void r_hw_accel_probe_clock_override(int64_t (*now_ms)());

// Opens an encoder (avcodec_open2) and returns its result. On failure `why` gets
// the lines FFmpeg logged during the attempt, as for r_hw_device_create: a hardware
// encoder says why it refused (no session left, driver, memory) only there, the
// return code is AVERROR_EXTERNAL.
R_API int r_hw_encoder_open(AVCodecContext* context, const AVCodec* codec, AVDictionary** opts, std::string& why);

// Tests only: r_hw_encoder_open calls `open` instead of avcodec_open2
// (nullptr restores it).
R_API void r_hw_encoder_open_override(int (*open)(AVCodecContext*, const AVCodec*, AVDictionary**));

// Returns the FFmpeg encoder codec name for a given hw backend and codec id
// (e.g. qsv + H264 → "h264_qsv"). Returns nullptr for unsupported combinations
// (d3d11va, none, or unknown codec_id).
R_API const char* r_hw_accel_encoder_name(r_hw_accel accel, AVCodecID codec_id);

// Returns the pixel format the hw encoder expects as input. Used by
// r_video_encoder to decide whether a YUV420P→NV12 conversion is needed.
AVPixelFormat  r_hw_accel_encoder_pix_fmt(r_hw_accel accel);

}

#endif
