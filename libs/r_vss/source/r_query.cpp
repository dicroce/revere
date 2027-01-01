#include "r_vss/r_query.h"
#include "r_vss/r_substream_recorder.h"
#include "r_vss/r_motion_engine.h"
#include "r_vss/r_snapshot_cache.h"
#include "r_vss/r_recap.h"
#include "r_vss/r_storage_ops.h"
#include "r_utils/r_time_utils.h"
#include "r_utils/r_file.h"
#include "r_utils/r_blob_tree.h"
#include "r_utils/3rdparty/json/json.h"
#include "r_disco/r_camera.h"
#include "r_disco/r_record_file.h"
#include "r_storage/r_storage_file.h"
#include "r_http/r_http_exception.h"
#include "r_http/r_status_codes.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_storage/r_ring.h"
#include "r_storage/r_md_storage_file.h"
#include "r_pipeline/r_stream_info.h"
#include "r_pipeline/r_gst_source.h"
#include "r_av/r_video_decoder.h"
#include "r_av/r_video_encoder.h"
#include "r_av/r_muxer.h"
#include "r_storage/r_thumb_storage_file.h"
#include <algorithm>
#include <cstdint>
#include <functional>
#include <iterator>
#include <regex>
#include <array>
#include <thread>
#include <tuple>

using namespace r_utils;
using namespace r_disco;
using namespace r_storage;
using namespace r_av;
using namespace r_vss;
using namespace std;
using namespace std::chrono;

// Helper to get storage file path - handles both legacy (filename only) and new (full path) formats
static string _get_storage_path(const string& record_file_path, const string& top_dir)
{
    return storage_path(top_dir, record_file_path);
}

// Helper: check if frame data has inline SPS (H.264 NAL type 7)
static bool _has_inline_sps(const vector<uint8_t>& frame)
{
    for(size_t i = 0; i + 4 < frame.size() && i < 500; ++i)
    {
        if(frame[i] == 0x00 && frame[i+1] == 0x00 &&
           frame[i+2] == 0x00 && frame[i+3] == 0x01)
        {
            uint8_t nal_type = frame[i+4] & 0x1F;
            if(nal_type == 7) // SPS
                return true;
        }
    }
    return false;
}

// Helper: scale (src_w x src_h) to fit *inside* the (w x h) box while preserving
// aspect ratio, writing the fitted dimensions back into w/h. The result never
// exceeds the box on either axis and is never upscaled past the source's native
// resolution. Dimensions are rounded to even (4:2:0 encoders require it) and
// clamped to a sane minimum. A zero source or box dimension leaves w/h untouched.
static void _fit_inside(uint16_t src_w, uint16_t src_h, uint16_t& w, uint16_t& h)
{
    if(src_w == 0 || src_h == 0 || w == 0 || h == 0)
        return;

    double sx = (double)w / (double)src_w;
    double sy = (double)h / (double)src_h;
    double scale = (sx < sy) ? sx : sy;
    if(scale > 1.0) scale = 1.0;  // never upscale beyond native resolution

    int ow = (int)((double)src_w * scale + 0.5);
    int oh = (int)((double)src_h * scale + 0.5);
    ow &= ~1; oh &= ~1;           // even dimensions for 4:2:0 encoders
    if(ow < 2) ow = 2;
    if(oh < 2) oh = 2;

    w = (uint16_t)ow;
    h = (uint16_t)oh;
}

// Helper: decode a single frame with proper parser and flush support.
// When preserve_aspect is true, w/h are treated as a bounding box: the frame is
// scaled to fit inside while preserving aspect ratio, and w/h are overwritten
// with the actual output dimensions (so callers can size their encoder to match).
// When false, the frame is scaled to exactly w x h (legacy stretch behavior).
// The one picture in `frame`, from a decoder that is ready for it: scaled to w x h (a bounding box with
// preserve_aspect, which rewrites them with the size given). Null when it gives none.
static shared_ptr<vector<uint8_t>> _decode_one(
    r_video_decoder& decoder,
    const vector<uint8_t>& frame,
    AVPixelFormat output_format,
    uint16_t& w,
    uint16_t& h,
    bool preserve_aspect,
    uint16_t* source_w = nullptr,
    uint16_t* source_h = nullptr)
{
    decoder.attach_buffer(frame.data(), frame.size());

    int attempts = 0;
    auto ds = decoder.decode();
    while(ds != R_CODEC_STATE_HAS_OUTPUT && ds != R_CODEC_STATE_AGAIN_HAS_OUTPUT && attempts < 10)
    {
        ds = decoder.decode();
        ++attempts;
    }

    // If decoder accepted data but hasn't produced output yet, flush to force output
    if(ds == R_CODEC_STATE_HUNGRY)
    {
        while(ds != R_CODEC_STATE_HAS_OUTPUT && ds != R_CODEC_STATE_AGAIN_HAS_OUTPUT && attempts < 20)
        {
            ds = decoder.flush();
            ++attempts;
        }
    }

    if(ds == R_CODEC_STATE_HAS_OUTPUT || ds == R_CODEC_STATE_AGAIN_HAS_OUTPUT)
    {
        if(source_w)
            *source_w = decoder.input_width();
        if(source_h)
            *source_h = decoder.input_height();
        if(preserve_aspect)
            _fit_inside(decoder.input_width(), decoder.input_height(), w, h);
        return decoder.get(output_format, w, h, 1);
    }

    return nullptr;
}

static shared_ptr<vector<uint8_t>> _decode_single_frame(
    const string& video_codec_name,
    const string& video_codec_parameters,
    const vector<uint8_t>& frame,
    AVPixelFormat output_format,
    uint16_t& w,
    uint16_t& h,
    bool preserve_aspect = false,
    uint16_t* source_w = nullptr,
    uint16_t* source_h = nullptr)
{
    // Enable parsing to properly handle Annex B streams with multiple NAL units
    auto codec_id = r_av::encoding_to_av_codec_id(video_codec_name);

    // Software decode, deliberately — do NOT use r_find_best_hw_accel() here.
    //
    // This helper decodes exactly ONE frame per call, and it is on the hottest
    // path in the process: every /jpg and /webp request routes through it, and
    // the cloud plugin drives those with ~22 snapshot workers.
    //
    // Hardware accel is a bad fit and was actively dangerous:
    //   - r_video_decoder's ctor calls av_hwdevice_ctx_create(), so each request
    //     created and destroyed a real D3D11 device. Doing that continuously
    //     from many threads fail-fasted inside Intel's user-mode driver
    //     (crash dump 2026-08-03: ~CDevice -> igd10umt64xe -> int 29h).
    //   - The decoded frame then has to come back over the bus via
    //     av_hwframe_transfer_data() before sws_scale/encode can touch it, so
    //     the GPU round trip is mandatory rather than avoidable.
    //   - The hw path also pins thread_count = 1, giving up the frame/slice
    //     threading software decode gets for free.
    //
    // Setup plus readback dominate for a single frame, so this should also be
    // faster. Correctness is the reason it's not negotiable: nothing here is
    // worth creating and tearing down a graphics device thousands of times a day
    // in a process meant to run unattended for months.
    r_video_decoder decoder(codec_id, r_av::r_hw_accel::none, true);

    // Only set extradata if stream doesn't have inline SPS/PPS
    if(!_has_inline_sps(frame))
        decoder.set_extradata(r_pipeline::get_video_codec_extradata(video_codec_name, video_codec_parameters));

    return _decode_one(decoder, frame, output_format, w, h, preserve_aspect, source_w, source_h);
}

namespace
{

struct key_frame
{
    int64_t ts {0};
    string codec_name;
    string codec_parameters;
    vector<uint8_t> data;
};

// The recording file of camera_id.
string _recording_path(const string& top_dir, r_devices& devices, const string& camera_id)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);

    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));

    return _get_storage_path(maybe_camera.value().record_file_path.value(), top_dir);
}

key_frame _find_key_frame(r_storage_file_reader& sf, int64_t ts_ms);

// The key frame query_key picks for ts (the one at or before it).
key_frame _find_key_frame(const string& top_dir, r_devices& devices, const string& camera_id, system_clock::time_point ts)
{
    r_storage_file_reader sf(_recording_path(top_dir, devices, camera_id));
    return _find_key_frame(sf, r_time_utils::tp_to_epoch_millis(ts));
}

key_frame _find_key_frame(r_storage_file_reader& sf, int64_t ts_ms)
{
    auto key_bt = sf.query_key(R_STORAGE_MEDIA_TYPE_VIDEO, ts_ms);

    uint32_t version = 0;
    auto bt = r_blob_tree::deserialize(&key_bt[0], key_bt.size(), version);

    // None stored at or near ts (an offline camera, or nothing recorded yet): a
    // 404 for the caller, not a logged error.
    if(bt["frames"].size() == 0)
        R_STHROW(r_not_found_exception, ("No key frame stored near that time."));
    if(bt["frames"].size() != 1)
        R_THROW(("Expected exactly one frame in blob tree."));

    if(!bt["frames"][0].has_key("data"))
        R_THROW(("Expected frame to have data."));

    key_frame kf;
    kf.ts = r_string_utils::s_to_int64(bt["frames"][0]["ts"].get_string());
    kf.codec_name = bt["video_codec_name"].get_string();
    kf.codec_parameters = bt["video_codec_parameters"].get_string();
    kf.data = bt["frames"][0]["data"].get_blob();
    return kf;
}

// Snapshots are built from a key frame, so requests for the same camera, key
// frame and size get the same image: concurrent ones (several clients polling
// "now", or a client retrying an event frame) share one decode and encode, and
// a built one is reused for a few seconds.
r_snapshot_cache& _snapshots()
{
    static r_snapshot_cache cache(seconds(5));
    return cache;
}

string _snapshot_key(const char* format, const string& camera_id, int64_t key_ts, uint16_t w, uint16_t h)
{
    return r_string_utils::format("%s|%s|%lld|%u|%u", format, camera_id.c_str(), (long long)key_ts, (unsigned)w, (unsigned)h);
}

}

vector<uint8_t> r_vss::encode_key_frame_jpg(const string& codec_name, const string& codec_parameters, const vector<uint8_t>& data, uint16_t w, uint16_t h)
{
    // Treat w/h as a bounding box; _decode_single_frame rewrites them with the
    // aspect-preserved output dimensions, which the encoder must then match.
    uint16_t ow = w, oh = h;
    auto decoded = _decode_single_frame(codec_name, codec_parameters, data, AV_PIX_FMT_YUVJ420P, ow, oh, true);

    if(decoded)
    {
        r_video_encoder encoder(AV_CODEC_ID_MJPEG, 0 /* MJPEG is constant-quality; bitrate unused */, ow, oh, {1,1}, AV_PIX_FMT_YUVJ420P, 0, 1, 0, 0);
        encoder.attach_buffer(decoded->data(), decoded->size(), 0);
        auto es = encoder.encode();
        if(es == R_CODEC_STATE_HAS_OUTPUT)
        {
            auto pi = encoder.get();

            vector<uint8_t> result(pi.size);
            memcpy(result.data(), pi.data, pi.size);
            return result;
        }
    }

    R_THROW(("Unable to JPG fail."));
}

vector<uint8_t> r_vss::yuv420_to_webp(const uint8_t* yuv, size_t bytes, uint16_t w, uint16_t h, int quality, int effort)
{
    if(yuv == nullptr || w == 0 || h == 0 || (w & 1) || (h & 1) || bytes < (size_t)w * h * 3 / 2)
        return {};
    // Opened here and not through r_video_encoder: the WebP encoder has no rate control (a bit rate means nothing to
    // it), and takes its quality and its effort as it is opened.
    const AVCodec* codec = avcodec_find_encoder(AV_CODEC_ID_WEBP);
    if(codec == nullptr)
        return {};
    AVCodecContext* context = avcodec_alloc_context3(codec);
    AVFrame* frame = av_frame_alloc();
    AVPacket* packet = av_packet_alloc();
    vector<uint8_t> webp;
    if(context != nullptr && frame != nullptr && packet != nullptr)
    {
        context->width = w;
        context->height = h;
        context->pix_fmt = AV_PIX_FMT_YUV420P;
        context->time_base.num = 1;
        context->time_base.den = 1;
        if(quality >= 0)
        {
            context->flags |= AV_CODEC_FLAG_QSCALE;
            context->global_quality = (quality > 100 ? 100 : quality) * FF_QP2LAMBDA;
        }
        if(effort >= 0)
            context->compression_level = effort > 6 ? 6 : effort;
        if(avcodec_open2(context, codec, nullptr) == 0)
        {
            // The caller's planes, not copied here: the encoder takes its own copy of a frame it doesn't own.
            uint8_t* planes = const_cast<uint8_t*>(yuv);
            frame->format = AV_PIX_FMT_YUV420P;
            frame->width = w;
            frame->height = h;
            frame->pts = 0;
            frame->data[0] = planes;
            frame->linesize[0] = w;
            frame->data[1] = planes + (size_t)w * h;
            frame->linesize[1] = w / 2;
            frame->data[2] = frame->data[1] + (size_t)(w / 2) * (h / 2);
            frame->linesize[2] = w / 2;
            if(avcodec_send_frame(context, frame) == 0)
            {
                int rc = avcodec_receive_packet(context, packet);
                if(rc == AVERROR(EAGAIN))
                {
                    avcodec_send_frame(context, nullptr);
                    rc = avcodec_receive_packet(context, packet);
                }
                if(rc == 0 && packet->data != nullptr && packet->size > 0)
                    webp.assign(packet->data, packet->data + packet->size);
            }
        }
    }
    av_packet_free(&packet);
    av_frame_free(&frame);
    avcodec_free_context(&context);
    return webp;
}

vector<uint8_t> r_vss::encode_key_frame_webp(const string& codec_name, const string& codec_parameters, const vector<uint8_t>& data, uint16_t w, uint16_t h, int quality, int effort)
{
    // Treat w/h as a bounding box; _decode_single_frame rewrites them with the
    // aspect-preserved output dimensions, which the encoder must then match.
    uint16_t ow = w, oh = h;
    auto decoded = _decode_single_frame(codec_name, codec_parameters, data, AV_PIX_FMT_YUV420P, ow, oh, true);
    if(decoded)
    {
        auto webp = yuv420_to_webp(decoded->data(), decoded->size(), ow, oh, quality, effort);
        if(!webp.empty())
            return webp;
    }

    R_THROW(("Unable to webp fail."));
}

vector<uint8_t> r_vss::jpg_from_live_key_frame(const string& camera_id, const r_live_key_frame& key_frame, uint16_t w, uint16_t h)
{
    return _snapshots().get(_snapshot_key("jpg-live", camera_id, key_frame.ts, w, h), [&]() {
        return encode_key_frame_jpg(key_frame.codec_name, key_frame.codec_parameters, key_frame.data, w, h);
    });
}

bool r_vss::kept_picture_fits(uint16_t picture_w, uint16_t picture_h, uint16_t source_w, uint16_t source_h, uint16_t w, uint16_t h)
{
    if(picture_w == 0 || picture_h == 0 || w == 0 || h == 0)
        return false;
    // As big as what it was made from: a decode gives no more.
    if(source_w > 0 && source_h > 0 && picture_w + 1 >= source_w && picture_h + 1 >= source_h)
        return true;
    // The box's scale of the picture: more than one, and the decode would give a bigger picture than the one kept.
    const double scale = min((double)w / (double)picture_w, (double)h / (double)picture_h);
    return scale <= 1.0 + 1e-6;
}

vector<uint8_t> r_vss::kept_picture_as(const vector<uint8_t>& image, uint16_t w, uint16_t h, bool webp)
{
    const auto format = picture_format(image.data(), image.size());
    uint16_t pw = 0, ph = 0;
    if(!picture_size(image.data(), image.size(), pw, ph))
        return {};
    uint16_t ow = w, oh = h;
    _fit_inside(pw, ph, ow, oh);
    if(ow == pw && oh == ph && format == (webp ? picture_webp : picture_jpeg))
        return image;
    try
    {
        // Decoded in software like a key frame (see _decode_single_frame), and from there on the same picture path.
        r_video_decoder decoder(format == picture_webp ? AV_CODEC_ID_WEBP : AV_CODEC_ID_MJPEG, r_av::r_hw_accel::none, false);
        auto decoded = _decode_one(decoder, image, webp ? AV_PIX_FMT_YUV420P : AV_PIX_FMT_YUVJ420P, ow, oh, false);
        if(!decoded)
            return {};
        if(webp)
            return yuv420_to_webp(decoded->data(), decoded->size(), ow, oh);
        r_video_encoder encoder(AV_CODEC_ID_MJPEG, 0 /* MJPEG is constant-quality; bitrate unused */, ow, oh, {1,1}, AV_PIX_FMT_YUVJ420P, 0, 1, 0, 0);
        encoder.attach_buffer(decoded->data(), decoded->size(), 0);
        if(encoder.encode() != R_CODEC_STATE_HAS_OUTPUT)
            return {};
        auto pi = encoder.get();
        return vector<uint8_t>(pi.data, pi.data + pi.size);
    }
    catch(const exception&)
    {
        return {};
    }
}

namespace
{

// A picture of the camera at ts from the pictures kept of it (r_storage/r_thumb_storage_file.h), in the (w,h) box: one
// of an event's best frames kept within BEST_FRAME_NEAR_MS of it, or else an event picture taken within
// KEPT_PICTURE_NEAR_MS, when the box asks for no more than the picture has. Empty for none: the caller decodes.
// A time that is a strip picture's own is a key frame's own time, and that frame is its answer: a picture kept of
// another frame near it is not, so one who shows a strip picture and asks for its time gets the frame it shows.
vector<uint8_t> _kept_picture(const string& top_dir, r_devices& devices, const string& camera_id, system_clock::time_point ts,
                              uint16_t w, uint16_t h, bool webp, int64_t* frame_ts, int64_t& near_ms)
{
    near_ms = 0;
    try
    {
        const string recording = _recording_path(top_dir, devices, camera_id);
        const int64_t at = r_time_utils::tp_to_epoch_millis(ts);
        // Whether the time is a strip picture's own: read once, and only for a kept picture of another frame.
        int strip_own = -1;
        auto is_strip_own = [&]() {
            if(strip_own < 0)
            {
                r_thumbnail own;
                strip_own = nearest_thumbnail(thumb_file_path(recording), at, 0, own) ? 1 : 0;
            }
            return strip_own == 1;
        };
        r_thumbnail picture;
        bool found = false;
        // The larger one first: it answers a box the smaller can't.
        const pair<string, int64_t> files[] = {{best_frames_file_path(recording), BEST_FRAME_NEAR_MS}, {event_pictures_file_path(recording), KEPT_PICTURE_NEAR_MS}};
        for(const auto& file : files)
        {
            r_thumbnail one;
            if(!r_fs::file_exists(file.first) || !nearest_thumbnail(file.first, at, file.second, one))
                continue;
            if(one.ts_ms != at && is_strip_own())
                continue;
            // The frame a decode answers with when no kept picture can answer the box: the nearest one kept.
            if(near_ms == 0)
                near_ms = one.ts_ms;
            uint16_t ow = 0, oh = 0;
            if(!picture_size(one.image.data(), one.image.size(), ow, oh) ||
               !kept_picture_fits(ow, oh, one.source_width, one.source_height, w, h))
                continue;
            picture = std::move(one);
            found = true;
            break;
        }
        if(!found)
            return {};
        auto out = _snapshots().get(_snapshot_key(webp ? "webp-kept" : "jpg-kept", camera_id, picture.ts_ms, w, h), [&]() {
            auto made = kept_picture_as(picture.image, w, h, webp);
            if(made.empty())
                R_THROW(("The kept picture couldn't be made over."));
            return made;
        });
        if(frame_ts)
            *frame_ts = picture.ts_ms;
        return out;
    }
    catch(const exception&)
    {
        // No recording, no file, or a picture that wouldn't be made over: the key frame is decoded, as before.
        return {};
    }
}

}

namespace
{
// The time whose key frame answers a picture asked for at ts and decoded: the time of the event picture kept near it
// (near_ms, 0 for none) when there is one that couldn't answer the box, so that a time is answered with the same
// frame at every size. One who shows the small picture and then asks for the large one sees nothing move.
system_clock::time_point _frame_time(system_clock::time_point ts, int64_t near_ms)
{
    return near_ms > 0 ? r_time_utils::epoch_millis_to_tp(near_ms) : ts;
}
}

vector<uint8_t> r_vss::query_get_jpg(const std::string& top_dir, r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point ts, uint16_t w, uint16_t h, int64_t* frame_ts)
{
    int64_t near_ms = 0;
    auto kept = _kept_picture(top_dir, devices, camera_id, ts, w, h, false, frame_ts, near_ms);
    if(!kept.empty())
        return kept;

    auto kf = _find_key_frame(top_dir, devices, camera_id, _frame_time(ts, near_ms));
    if(frame_ts)
        *frame_ts = kf.ts;

    return _snapshots().get(_snapshot_key("jpg", camera_id, kf.ts, w, h), [&]() {
        return encode_key_frame_jpg(kf.codec_name, kf.codec_parameters, kf.data, w, h);
    });
}

// Reduce a friendly name to a filesystem-safe stem (no extension). Mirrors what
// the desktop wizard ends up with after the user types a name and we append .nts.
static string _safe_file_stem(const string& name)
{
    string out;
    for(char c : name)
    {
        if((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
            out.push_back(c);
        else if(c == ' ')
            out.push_back('_');
        // everything else (slashes, dots, colons, ...) is dropped
    }
    if(out.empty())
        out = "camera";
    return out;
}


measured_camera r_vss::query_measure_camera(const string& top_dir, r_devices& devices, const string& camera_id, const r_nullable<string>& username, const r_nullable<string>& password, uint16_t w, uint16_t h)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    auto camera = maybe_camera.value();

    if(camera.rtsp_url.is_null())
        throw r_http::r_http_exception(r_http::response_conflict, "Camera has not been interrogated (no rtsp_url).");

    // Streams the camera for ~15s to measure its bitrate and grab a keyframe.
    auto cp = r_pipeline::fetch_camera_params(camera.rtsp_url.value(), username, password,
        camera.rtsp_transport.is_null() ? string(r_pipeline::RTSP_DEFAULT_PROTOCOLS) : camera.rtsp_transport.value());

    if(cp.sdp_medias.empty() || cp.bytes_per_second == 0)
        R_THROW(("Unable to communicate with camera."));

    // Resolve the video codec params. An ONVIF camera has them stored by
    // interrogate_camera. A manually-added RTSP camera doesn't — but the SDP we
    // just pulled with fetch_camera_params has everything we need, so derive the
    // params from it and persist them (recording reads them too). This is the
    // RTSP equivalent of interrogate_camera, minus the ONVIF profile resolution.
    string video_codec, video_codec_params;
    if(!camera.video_codec.is_null() && !camera.video_codec_parameters.is_null())
    {
        video_codec = camera.video_codec.value();
        video_codec_params = camera.video_codec_parameters.value();
    }
    else
    {
        if(cp.sdp_medias.find("video") == cp.sdp_medias.end())
            R_THROW(("Camera stream has no video media."));

        int video_timebase = 0;
        std::tie(video_codec, video_codec_params, video_timebase) =
            r_pipeline::sdp_media_map_to_s(r_pipeline::VIDEO_MEDIA, cp.sdp_medias);

        camera.video_codec.set_value(video_codec);
        camera.video_codec_parameters.set_value(video_codec_params);
        camera.video_timebase.set_value(video_timebase);

        if(cp.sdp_medias.find("audio") != cp.sdp_medias.end())
        {
            string acodec, aparams; int atb = 0;
            std::tie(acodec, aparams, atb) =
                r_pipeline::sdp_media_map_to_s(r_pipeline::AUDIO_MEDIA, cp.sdp_medias);
            camera.audio_codec.set_value(acodec);
            camera.audio_codec_parameters.set_value(aparams);
            camera.audio_timebase.set_value(atb);
        }

        devices.save_camera(camera);
    }

    measured_camera out;
    out.byte_rate = cp.bytes_per_second;
    out.video_codec = video_codec;

    // Decode the freshly-grabbed keyframe and MJPEG-encode it as a snapshot for
    // the friendly-name dialog. Handles both inline and out-of-band SPS/PPS.
    // Best effort: a decode failure just yields no snapshot, not a failure.
    if(!video_codec.empty() && !video_codec_params.empty() && !cp.video_key_frame.empty())
    {
        auto decoded = _decode_single_frame(video_codec, video_codec_params, cp.video_key_frame, AV_PIX_FMT_YUVJ420P, w, h);
        if(decoded)
        {
            r_video_encoder encoder(AV_CODEC_ID_MJPEG, 0 /* MJPEG is constant-quality; bitrate unused */, w, h, {1,1}, AV_PIX_FMT_YUVJ420P, 0, 1, 0, 0);
            encoder.attach_buffer(decoded->data(), decoded->size(), 0);
            auto es = encoder.encode();
            if(es == R_CODEC_STATE_HAS_OUTPUT)
            {
                auto pi = encoder.get();
                out.jpeg.assign(pi.data, pi.data + pi.size);
            }
        }
    }

    return out;
}

void r_vss::query_configure_camera(const string& top_dir, r_devices& devices, const string& camera_id, const r_nullable<string>& username, const r_nullable<string>& password, const string& friendly_name, bool do_motion_detection, double retention_days, int64_t byte_rate)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    auto camera = maybe_camera.value();

    if(camera.rtsp_url.is_null())
        throw r_http::r_http_exception(r_http::response_conflict, "Camera has not been interrogated (no rtsp_url).");

    auto video_path = top_dir + PATH_SLASH + "video";
    if(!r_fs::file_exists(video_path))
        r_fs::mkdir(video_path);

    // A free .nts filename from the friendly name.
    auto file_name = free_recording_name(video_path, _safe_file_stem(friendly_name.empty() ? camera_id : friendly_name), devices.get_assigned_cameras(), camera_id);
    auto storage_path = video_path + PATH_SLASH + file_name;

    // Size the ring buffer from the measured bitrate and requested retention.
    auto sz = r_storage::required_file_size_for_retention_hours((int64_t)(retention_days * 24.0), byte_rate);
    int64_t num_blocks = sz.first;
    int64_t block_size = sz.second;

    uint64_t fs_size = 0, fs_free = 0;
    r_fs::get_fs_usage(video_path, fs_size, fs_free);
    // Refused, not a server fault: 507 with the sizes, so the person sees why (the web server answers an
    // r_http_exception with its own status and {"error"}).
    // The recording file and the camera's picture files (its thumbnail strip, and with motion detection its event
    // pictures), made together below: one size, as the setup shows it.
    const uint64_t needed = (uint64_t)(block_size * num_blocks) + r_storage::camera_pictures_bytes_for_days(retention_days, do_motion_detection);
    if(fs_free < needed)
        throw r_http::r_http_exception(r_http::response_insufficient_storage,
                                       "Not enough free disk space for this camera's recording: it needs %s and %s is free.",
                                       r_storage::human_readable_file_size((double)needed).c_str(),
                                       r_storage::human_readable_file_size((double)fs_free).c_str());

    string motion_path;
    if(do_motion_detection)
    {
        auto dot = file_name.find_last_of('.');
        auto motion_file_name = (dot == string::npos) ? (file_name + ".mdb") : (file_name.substr(0, dot) + ".mdb");
        motion_path = video_path + PATH_SLASH + motion_file_name;
    }

    try
    {
        create_camera_files(storage_path, block_size, num_blocks, retention_days, motion_path);
    }
    catch(const std::exception& e)
    {
        // Said to the person, as too little space is above.
        throw r_http::r_http_exception(r_http::response_insufficient_storage, "%s", e.what());
    }

    // Populate the camera row and flip it to "assigned"; the stream keeper's
    // poll loop (~2s) notices the new assignment and starts recording.
    // Only overwrite credentials when supplied — a manually-added camera keeps
    // the credentials captured in the Add dialog (get_camera_by_id returns them
    // decrypted; assign_camera re-encrypts on save).
    if(!username.is_null())
        camera.rtsp_username = username;
    if(!password.is_null())
        camera.rtsp_password = password;
    camera.friendly_name = friendly_name;
    camera.record_file_path = storage_path;
    camera.n_record_file_blocks = num_blocks;
    camera.record_file_block_size = block_size;
    camera.do_motion_detection.set_value(do_motion_detection);
    if(do_motion_detection)
        camera.motion_detection_file_path.set_value(motion_path);

    // Refuses (409) a recording file another assigned camera has taken since the name was chosen above.
    try
    {
        devices.assign_camera(camera);
    }
    catch(const r_utils::r_invalid_argument_exception& e)
    {
        throw r_http::r_http_exception(r_http::response_conflict, "%s", e.what());
    }
}

string r_vss::query_remove_camera(const string& top_dir, r_devices& devices, const string& camera_id, bool delete_files)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    auto camera = maybe_camera.value();

    // Unassign first: the stream keeper's poll loop (~2s) notices the camera
    // left the assigned set, tears down its recording context and releases all
    // file handles.
    devices.unassign_camera(camera);

    if(delete_files)
    {
        // Give the stream keeper time to close handles before we delete (Windows
        // won't remove a file with open handles). Matches the desktop's wait.
        std::this_thread::sleep_for(std::chrono::milliseconds(3000));
        return delete_camera_files(top_dir, devices.get_all_cameras(), camera);
    }
    return string();
}

void r_vss::query_update_camera_properties(const string& top_dir, r_devices& devices, const string& camera_id, bool do_motion_detection, bool do_motion_pruning, int min_continuous_recording_hours, const r_nullable<string>& motion_tier, const r_nullable<string>& kind, const r_nullable<string>& press_source, const r_nullable<string>& record_from)
{
    if(!motion_tier.is_null() && motion_tier.value() != "auto" && motion_tier.value() != "1" &&
       motion_tier.value() != "2" && motion_tier.value() != "3")
        R_STHROW(r_http::r_http_400_exception, ("motion_tier must be auto, 1, 2 or 3."));
    if(!kind.is_null() && !r_disco::valid_camera_kind(kind.value()))
        R_STHROW(r_http::r_http_400_exception, ("kind must be camera or doorbell."));
    if(!press_source.is_null() && !r_disco::valid_press_source(press_source.value()))
        R_STHROW(r_http::r_http_400_exception, ("press_source must be onvif or reolink_email."));
    if(!record_from.is_null() && !r_disco::valid_record_from(record_from.value()))
        R_STHROW(r_http::r_http_400_exception, ("record_from must be main or sub."));

    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    auto camera = maybe_camera.value();

    // When motion detection is on, make sure the motion files exist — a camera
    // first recorded with motion off won't have them yet. Derive the path from
    // the recording file (.nts -> .mdb), mirroring the desktop.
    if(do_motion_detection)
    {
        string motion_file_name;
        if(!camera.motion_detection_file_path.is_null())
            motion_file_name = camera.motion_detection_file_path.value();

        auto existing = motion_file_name.empty() ? string() : _get_storage_path(motion_file_name, top_dir);
        if(motion_file_name.empty() || !r_fs::file_exists(existing))
        {
            if(camera.record_file_path.is_null())
                R_THROW(("Camera has no recording file to derive a motion path from."));
            auto base = camera.record_file_path.value();
            auto dot = base.find_last_of('.');
            motion_file_name = (dot == string::npos) ? (base + ".mdb") : (base.substr(0, dot) + ".mdb");
            try
            {
                create_motion_files(_get_storage_path(motion_file_name, top_dir));
            }
            catch(const std::exception& e)
            {
                throw r_http::r_http_exception(r_http::response_insufficient_storage, "%s Nothing was saved. Without motion detection the settings can be saved.", e.what());
            }
        }
        camera.motion_detection_file_path.set_value(motion_file_name);
    }

    camera.do_motion_detection.set_value(do_motion_detection);
    camera.do_motion_pruning.set_value(do_motion_pruning);
    camera.min_continuous_recording_hours.set_value(min_continuous_recording_hours);
    if(!motion_tier.is_null())
        camera.motion_tier.set_value(motion_tier.value());
    if(!kind.is_null())
        camera.kind.set_value(kind.value());
    if(!press_source.is_null())
        camera.press_source.set_value(press_source.value());
    if(!record_from.is_null())
    {
        // Choosing the substream needs one that works (found and chosen); keeping it, as a client that saves the
        // other settings again does, does not: it stays as chosen while the substream is away.
        const bool usable = r_disco::substream_on(camera) && !camera.sub_status.is_null() && camera.sub_status.value() == "ok";
        if(record_from.value() == "sub" && !r_disco::record_from_sub(camera) && !usable)
            R_STHROW(r_http::r_http_400_exception, ("The camera's smaller stream isn't available, so it can't record from it."));
        camera.record_from.set_value(record_from.value());
    }

    devices.save_camera(camera);
}

vector<uint8_t> r_vss::query_get_webp(const string& top_dir, r_devices& devices, const string& camera_id, chrono::system_clock::time_point ts, uint16_t w, uint16_t h, int64_t* frame_ts)
{
    int64_t near_ms = 0;
    auto kept = _kept_picture(top_dir, devices, camera_id, ts, w, h, true, frame_ts, near_ms);
    if(!kept.empty())
        return kept;

    auto kf = _find_key_frame(top_dir, devices, camera_id, _frame_time(ts, near_ms));
    if(frame_ts)
        *frame_ts = kf.ts;

    return _snapshots().get(_snapshot_key("webp", camera_id, kf.ts, w, h), [&]() {
        return encode_key_frame_webp(kf.codec_name, kf.codec_parameters, kf.data, w, h);
    });
}

chrono::hours r_vss::query_get_retention_hours(const std::string& top_dir, r_devices& devices, const std::string& camera_id)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);

    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));

    r_storage_file_reader sf(_get_storage_path(maybe_camera.value().record_file_path.value(), top_dir));

    auto maybe_first_ts = sf.first_ts();

    if(maybe_first_ts.is_null())
        return chrono::hours(0);

    return chrono::duration_cast<chrono::hours>(chrono::system_clock::now() - r_time_utils::epoch_millis_to_tp(maybe_first_ts.value()));
}

vector<uint8_t> r_vss::query_get_key_frame(const std::string& top_dir, r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point ts)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);

    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));

    r_storage_file_reader sf(_get_storage_path(maybe_camera.value().record_file_path.value(), top_dir));

    return sf.query_key(R_STORAGE_MEDIA_TYPE_VIDEO, r_time_utils::tp_to_epoch_millis(ts));
}

vector<uint8_t> r_vss::query_get_bgr24_frame(const std::string& top_dir, r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point ts, uint16_t w, uint16_t h)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);

    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));

    r_storage_file_reader sf(_get_storage_path(maybe_camera.value().record_file_path.value(), top_dir));

    auto key_bt = sf.query_key(R_STORAGE_MEDIA_TYPE_VIDEO, r_time_utils::tp_to_epoch_millis(ts));

    uint32_t version = 0;
    auto bt = r_blob_tree::deserialize(&key_bt[0], key_bt.size(), version);

    auto video_codec_name = bt["video_codec_name"].get_string();
    auto video_codec_parameters = bt["video_codec_parameters"].get_string();

    // None stored at or near ts (an offline camera, or nothing recorded yet): a
    // 404 for the caller, not a logged error.
    if(bt["frames"].size() == 0)
        R_STHROW(r_not_found_exception, ("No key frame stored near that time."));
    if(bt["frames"].size() != 1)
        R_THROW(("Expected exactly one frame in blob tree."));

    if(!bt["frames"][0].has_key("data"))
        R_THROW(("Expected frame to have data."));

    auto frame = bt["frames"][0]["data"].get_blob();

    auto decoded = _decode_single_frame(video_codec_name, video_codec_parameters, frame, AV_PIX_FMT_BGR24, w, h);

    if(decoded)
    {
        vector<uint8_t> result(decoded->size());
        memcpy(result.data(), decoded->data(), decoded->size());
        return result;
    }

    R_THROW(("Unable to decode frame."));
}

vector<uint8_t> r_vss::query_get_rgb24_frame(const std::string& top_dir, r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point ts, uint16_t w, uint16_t h)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);

    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));

    r_storage_file_reader sf(_get_storage_path(maybe_camera.value().record_file_path.value(), top_dir));

    auto key_bt = sf.query_key(R_STORAGE_MEDIA_TYPE_VIDEO, r_time_utils::tp_to_epoch_millis(ts));

    uint32_t version = 0;
    auto bt = r_blob_tree::deserialize(&key_bt[0], key_bt.size(), version);

    auto video_codec_name = bt["video_codec_name"].get_string();
    auto video_codec_parameters = bt["video_codec_parameters"].get_string();

    // None stored at or near ts (an offline camera, or nothing recorded yet): a
    // 404 for the caller, not a logged error.
    if(bt["frames"].size() == 0)
        R_STHROW(r_not_found_exception, ("No key frame stored near that time."));
    if(bt["frames"].size() != 1)
        R_THROW(("Expected exactly one frame in blob tree."));

    if(!bt["frames"][0].has_key("data"))
        R_THROW(("Expected frame to have data."));

    auto frame = bt["frames"][0]["data"].get_blob();

    auto decoded = _decode_single_frame(video_codec_name, video_codec_parameters, frame, AV_PIX_FMT_RGB24, w, h);

    if(decoded)
    {
        vector<uint8_t> result(decoded->size());
        memcpy(result.data(), decoded->data(), decoded->size());
        return result;
    }

    R_THROW(("Unable to decode frame."));
}

vector<uint8_t> r_vss::query_get_video(const std::string& top_dir, r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end, bool substream, bool newest_gop_past_end, int64_t max_key_backup_bytes, int64_t extend_to_ms, const std::function<bool(int64_t)>& claim, int64_t sound_until_ms)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);

    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));

    auto path = _get_storage_path(maybe_camera.value().record_file_path.value(), top_dir);
    if(substream)
    {
        path = substream_ring_path(path);
        // Nor when the file there is another camera's recording.
        if(!r_fs::file_exists(path) || !substream_file_check(top_dir, devices.get_all_cameras(), maybe_camera.value()).ok)
            throw r_utils::r_not_found_exception("Camera %s has no substream recording.", camera_id.c_str());
    }

    r_storage_file_reader sf(path);

    return sf.query(
        R_STORAGE_MEDIA_TYPE_ALL,
        chrono::duration_cast<std::chrono::milliseconds>(start.time_since_epoch()).count(),
        chrono::duration_cast<std::chrono::milliseconds>(end.time_since_epoch()).count(),
        newest_gop_past_end,
        max_key_backup_bytes,
        extend_to_ms,
        claim,
        sound_until_ms
    );
}

contents r_vss::query_get_contents(const string& top_dir, r_devices& devices, const string& camera_id, system_clock::time_point start, system_clock::time_point end)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));

    r_storage_file_reader sf(_get_storage_path(maybe_camera.value().record_file_path.value(), top_dir));

    auto segments = sf.query_segments(
        r_time_utils::tp_to_epoch_millis(start),
        r_time_utils::tp_to_epoch_millis(end)
    );

    vector<segment> result;

    for(auto& s : segments)
    {
        segment seg;
        seg.start = r_time_utils::epoch_millis_to_tp(s.first);
        seg.end = r_time_utils::epoch_millis_to_tp(s.second);

        result.push_back(seg);
    }

    contents c;
    c.segments = result;

    auto raw_first = sf.first_ts();
    if(!raw_first.is_null())
        c.first_ts.set_value(r_time_utils::epoch_millis_to_tp(raw_first.value()));

    auto raw_last = sf.last_ts();
    if(!raw_last.is_null())
        c.last_ts.set_value(r_time_utils::epoch_millis_to_tp(raw_last.value()));

    return c;
}

r_nullable<system_clock::time_point> r_vss::query_get_first_ts(const std::string& top_dir, r_devices& devices, const std::string& camera_id)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));

    r_storage_file_reader sfr(_get_storage_path(maybe_camera.value().record_file_path.value(), top_dir));

    r_nullable<system_clock::time_point> result;

    auto first_ts = sfr.first_ts();
    if(!first_ts.is_null())
        result = r_time_utils::epoch_millis_to_tp(first_ts.value());

    return result;
}

r_nullable<system_clock::time_point> r_vss::query_get_oldest_media_ts(const std::string& top_dir, r_devices& devices, const std::string& camera_id)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));

    r_storage_file_reader sfr(_get_storage_path(maybe_camera.value().record_file_path.value(), top_dir));

    r_nullable<system_clock::time_point> result;

    auto first_ts = sfr.oldest_media_ts();
    if(!first_ts.is_null())
        result = r_time_utils::epoch_millis_to_tp(first_ts.value());

    return result;
}

r_nullable<system_clock::time_point> r_vss::query_get_last_ts(const std::string& top_dir, r_devices& devices, const std::string& camera_id)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));

    r_storage_file_reader sfr(_get_storage_path(maybe_camera.value().record_file_path.value(), top_dir));

    r_nullable<system_clock::time_point> result;

    auto last_ts = sfr.last_ts();
    if(!last_ts.is_null())
        result = r_time_utils::epoch_millis_to_tp(last_ts.value());

    return result;
}

vector<r_thumbnail> r_vss::query_get_best_frames(const string& top_dir, r_devices& devices, const string& camera_id, system_clock::time_point start, system_clock::time_point end)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));
    if(maybe_camera.value().record_file_path.is_null())
        return {};
    const auto path = best_frames_file_path(_get_storage_path(maybe_camera.value().record_file_path.value(), top_dir));
    if(!r_fs::file_exists(path))
        return {};
    auto frames = read_thumbnails(path, r_time_utils::tp_to_epoch_millis(start), r_time_utils::tp_to_epoch_millis(end), 0, BEST_FRAME_LIST_MAX);
    for(auto& f : frames)
    {
        f.image.clear();
        f.image.shrink_to_fit();
    }
    return frames;
}

r_vss::thumbnails r_vss::query_get_thumbnails(const string& top_dir, r_devices& devices, const string& camera_id, system_clock::time_point start, system_clock::time_point end, int64_t every_ms, bool event_pictures)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));

    auto record_path = _get_storage_path(maybe_camera.value().record_file_path.value(), top_dir);
    auto start_ms = r_time_utils::tp_to_epoch_millis(start);
    const auto end_ms = r_time_utils::tp_to_epoch_millis(end);
    const auto thumb_path = event_pictures ? event_pictures_file_path(record_path) : thumb_file_path(record_path);

    thumbnails out;
    out.strip_from_ms = thumb_oldest_ts(thumb_path);
    if(out.strip_from_ms == 0)
        return out;   // no strip (none could be made), or nothing in it yet

    // Not from before the recording itself: that video is gone, though the strip may still hold a block of it.
    try
    {
        r_storage_file_reader sfr(record_path);
        auto first_ts = sfr.first_ts();
        if(!first_ts.is_null())
        {
            if(first_ts.value() > out.strip_from_ms)
                out.strip_from_ms = first_ts.value();
            if(first_ts.value() > start_ms)
                start_ms = first_ts.value();
        }
    }
    catch(const exception&)
    {
        // No recording to read: no pictures of it either.
        return out;
    }

    // One more than an answer holds, to know whether the span has more.
    out.pictures = read_thumbnails(thumb_path, start_ms, end_ms, every_ms < 0 ? 0 : every_ms, THUMB_READ_MAX + 1);
    if(out.pictures.size() > THUMB_READ_MAX)
    {
        out.pictures.resize(THUMB_READ_MAX);
        out.more = true;
    }
    return out;
}

vector<r_camera> r_vss::query_get_cameras(r_devices& devices)
{
    return devices.get_all_cameras();
}

vector<r_vss::motion_event_info> r_vss::motion_events_in_ring(r_ring& ring, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end)
{
    vector<motion_event_info> result;

    // Nothing before what the ring holds: read from there, rather than have query_raw call the window too old.
    auto oldest = ring.oldest();
    if(start < oldest)
        start = oldest;
    if(end <= start)
        return result;

    vector<uint8_t> motion_data = ring.query_raw(start, end);

    // Each byte is a motion flag: 1 = motion, 0 = no motion
    // Find contiguous runs of 1s and create events from those

    int64_t start_seconds = duration_cast<seconds>(start.time_since_epoch()).count();

    bool in_event = false;
    int64_t event_start_second = 0;

    for(size_t i = 0; i < motion_data.size(); ++i)
    {
        bool has_motion = (motion_data[i] != 0);
        int64_t current_second = start_seconds + (int64_t)i;

        if(has_motion && !in_event)
        {
            // Start of a new event
            in_event = true;
            event_start_second = current_second;
        }
        else if(!has_motion && in_event)
        {
            // End of current event
            in_event = false;

            if((current_second - event_start_second) >= 2)
            {
                motion_event_info mi;
                mi.start = system_clock::time_point(seconds(event_start_second));
                mi.end = system_clock::time_point(seconds(current_second));
                mi.motion = 0;      // Dummy value for now
                mi.avg_motion = 0;  // Dummy value for now
                mi.stddev = 0;      // Dummy value for now

                result.push_back(mi);
            }
        }
    }

    // Handle case where event extends to end of query range
    if(in_event)
    {
        int64_t end_second = start_seconds + (int64_t)motion_data.size();
        if((end_second - event_start_second) >= 2)
        {
            motion_event_info mi;
            mi.start = system_clock::time_point(seconds(event_start_second));
            mi.end = system_clock::time_point(seconds(end_second));
            mi.motion = 0;      // Dummy value for now
            mi.avg_motion = 0;  // Dummy value for now
            mi.stddev = 0;      // Dummy value for now

            result.push_back(mi);
        }
    }

    return result;
}

static r_ring _motion_ring(const string& top_dir, r_devices& devices, const string& camera_id)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().motion_detection_file_path.is_null())
        R_THROW(("Camera has no motion recording file!"));

    // Handle both full path and legacy filename format for motion files
    auto motion_path = _get_storage_path(maybe_camera.value().motion_detection_file_path.value(), top_dir);

    if(!r_fs::file_exists(motion_path))
        R_THROW(("Motion database file does not exist."));

    return r_ring(motion_path, RING_MOTION_FLAG_SIZE);
}

r_vss::known_motion r_vss::query_get_known_motion(const std::string& top_dir, r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end)
{
    auto r = _motion_ring(top_dir, devices, camera_id);
    if(r.created() == system_clock::time_point{})
        R_THROW(("Motion database file doesn't say when it was made."));

    known_motion known;
    known.events = motion_events_in_ring(r, start, end);
    known.since = r.oldest();   // after the events: it moves on with the time
    return known;
}

vector<r_vss::motion_event_info> r_vss::query_get_motion_events(const std::string& top_dir, r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end)
{
    // An unknown camera is the caller's mistake (404); a known one with no motion recorded yet is no events.
    if(devices.get_camera_by_id(camera_id).is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    try
    {
        auto r = _motion_ring(top_dir, devices, camera_id);
        return motion_events_in_ring(r, start, end);
    }
    catch(const std::exception& e)
    {
        R_LOG_ERROR("Error getting motion events: %s", e.what());
    }

    return {};
}

vector<r_vss::segment> r_vss::query_get_blocks(const string& top_dir, r_devices& devices, const string& camera_id, system_clock::time_point start, system_clock::time_point end)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));

    r_storage_file_reader sf(_get_storage_path(maybe_camera.value().record_file_path.value(), top_dir));

    vector<pair<int64_t, int64_t>> blocks;

    if(start == system_clock::time_point())
        blocks = sf.query_blocks();
    else blocks = sf.query_blocks(
        r_time_utils::tp_to_epoch_millis(start),
        r_time_utils::tp_to_epoch_millis(end)
    );

    vector<segment> results;
    for(auto b : blocks)
    {
        segment s;
        s.start = r_time_utils::epoch_millis_to_tp(b.first);
        s.end = r_time_utils::epoch_millis_to_tp(b.second);
        results.push_back(s);
    }

    return results;
}

void r_vss::query_remove_blocks(const std::string& top_dir, r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));
    
    auto file_name = _get_storage_path(maybe_camera.value().record_file_path.value(), top_dir);

    r_storage_file::remove_blocks(file_name, r_time_utils::tp_to_epoch_millis(start), r_time_utils::tp_to_epoch_millis(end));
}

void r_vss::query_remove_audio_blocks(const std::string& top_dir, r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));

    auto file_name = _get_storage_path(maybe_camera.value().record_file_path.value(), top_dir);

    r_storage_file::remove_audio_blocks(file_name, r_time_utils::tp_to_epoch_millis(start), r_time_utils::tp_to_epoch_millis(end));
}

// Where a camera's analytics are kept: beside its recording, the same name with .mdnts for .nts.
static string _analytics_path(const string& top_dir, r_devices& devices, const string& camera_id)
{
    auto maybe_camera = devices.get_camera_by_id(camera_id);
    if(maybe_camera.is_null())
        R_STHROW(r_not_found_exception, ("Unknown camera id: %s", camera_id.c_str()));

    if(maybe_camera.value().record_file_path.is_null())
        R_STHROW(r_not_found_exception, ("Camera has no recording file."));

    // The full storage path (handles both legacy and new formats)
    string full_path = _get_storage_path(maybe_camera.value().record_file_path.value(), top_dir);
    if(full_path.size() > 4 && full_path.substr(full_path.size() - 4) == ".nts")
        full_path = full_path.substr(0, full_path.size() - 4);
    return full_path + ".mdnts";
}

vector<r_metadata_entry> r_vss::query_get_analytics(const string& top_dir, r_devices& devices, const string& camera_id, system_clock::time_point start, system_clock::time_point end, const r_nullable<string>& stream_tag)
{
    vector<r_metadata_entry> result;

    auto full_path = _analytics_path(top_dir, devices, camera_id);

    // No metadata file is no analytics yet, not an error.
    if(!r_fs::file_exists(full_path))
        return result;

    try
    {
        r_md_storage_file_reader reader(full_path);

        int64_t start_ms = r_time_utils::tp_to_epoch_millis(start);
        int64_t end_ms = r_time_utils::tp_to_epoch_millis(end);

        result = stream_tag.is_null() ? reader.query_all(start_ms, end_ms) : reader.query_stream(stream_tag.value(), start_ms, end_ms);
    }
    catch(const exception& e)
    {
        R_LOG_ERROR("Error reading analytics data: %s", e.what());
    }

    return result;
}

int64_t r_vss::analytics_entry_end_ms(const string& json_data)
{
    try
    {
        auto j = nlohmann::json::parse(json_data, nullptr, false);
        if(!j.is_object() || !j.contains("analytics") || !j["analytics"].is_object())
            return INT64_MIN;
        auto end = j["analytics"].find("motion_end_time");
        if(end == j["analytics"].end() || !end->is_string() || end->get<string>().empty())
            return INT64_MIN;
        return r_time_utils::tp_to_epoch_millis(r_time_utils::iso_8601_to_tp(end->get<string>()));
    }
    catch(const exception&)
    {
        return INT64_MIN;
    }
}

vector<r_metadata_entry> r_vss::analytics_still_going(const string& mdnts_path, int64_t start_ms, const r_nullable<string>& stream_tag)
{
    vector<r_metadata_entry> result;

    if(!r_fs::file_exists(mdnts_path))
        return result;

    try
    {
        r_md_storage_file_reader reader(mdnts_path);

        // Up to the millisecond before the window: an entry stored at its very start is the window's own.
        int64_t from_ms = start_ms - ANALYTICS_REACH_BACK_MS;
        auto before = stream_tag.is_null() ? reader.query_all(from_ms, start_ms - 1) : reader.query_stream(stream_tag.value(), from_ms, start_ms - 1);

        for(auto& entry : before)
        {
            if(analytics_entry_end_ms(entry.json_data) > start_ms)
                result.push_back(std::move(entry));
        }
    }
    catch(const exception& e)
    {
        R_LOG_ERROR("Error reading analytics data: %s", e.what());
    }

    return result;
}

vector<r_metadata_entry> r_vss::query_get_analytics_reaching(const string& top_dir, r_devices& devices, const string& camera_id, system_clock::time_point start, system_clock::time_point end, const r_nullable<string>& stream_tag)
{
    auto result = analytics_still_going(_analytics_path(top_dir, devices, camera_id), r_time_utils::tp_to_epoch_millis(start), stream_tag);
    auto in_window = query_get_analytics(top_dir, devices, camera_id, start, end, stream_tag);
    result.insert(result.end(), std::make_move_iterator(in_window.begin()), std::make_move_iterator(in_window.end()));
    return result;
}

vector<uint8_t> r_vss::yuvj420p_to_jpg(const uint8_t* yuv, size_t bytes, uint16_t w, uint16_t h)
{
    if(yuv == nullptr || w < 2 || h < 2 || bytes < (size_t)w * h * 3 / 2)
        return {};
    try
    {
        r_video_encoder encoder(AV_CODEC_ID_MJPEG, 0 /* MJPEG is constant-quality; bitrate unused */, w, h, {1,1}, AV_PIX_FMT_YUVJ420P, 0, 1, 0, 0);
        encoder.attach_buffer(yuv, bytes, 0);
        if(encoder.encode() != R_CODEC_STATE_HAS_OUTPUT)
            return {};
        auto pi = encoder.get();
        return vector<uint8_t>(pi.data, pi.data + pi.size);
    }
    catch(const exception&)
    {
        return {};
    }
}

r_letterboxed_frame r_vss::decode_letterboxed_key_frame(const std::string& video_codec_name, const std::string& video_codec_parameters, const std::vector<uint8_t>& frame, uint16_t size, uint16_t large_edge)
{
    uint16_t w = size, h = size;
    shared_ptr<vector<uint8_t>> decoded, large;
    uint16_t lw = 0, lh = 0;
    if(large_edge < 2)
        decoded = _decode_single_frame(video_codec_name, video_codec_parameters, frame, AV_PIX_FMT_RGB24, w, h, true);
    else
    {
        // As _decode_single_frame (software, for the reasons said there), with the decoder kept for a second scaling.
        r_video_decoder decoder(r_av::encoding_to_av_codec_id(video_codec_name), r_av::r_hw_accel::none, true);
        if(!_has_inline_sps(frame))
            decoder.set_extradata(r_pipeline::get_video_codec_extradata(video_codec_name, video_codec_parameters));
        decoded = _decode_one(decoder, frame, AV_PIX_FMT_RGB24, w, h, true);
        if(decoded)
        {
            // The larger picture: inside large_edge by large_edge, never bigger than the frame (_fit_inside).
            lw = lh = large_edge;
            _fit_inside(decoder.input_width(), decoder.input_height(), lw, lh);
            try
            {
                if(lw >= 2 && lh >= 2)
                    large = decoder.get(AV_PIX_FMT_YUVJ420P, lw, lh, 1);
            }
            catch(const exception&)
            {
                large.reset();
            }
        }
    }
    if(!decoded || decoded->size() < (size_t)w * h * 3)
        R_THROW(("Unable to decode frame."));

    r_letterboxed_frame out;
    out.size = size;
    if(large && large->size() >= (size_t)lw * lh * 3 / 2)
    {
        out.large = large;
        out.large_w = lw;
        out.large_h = lh;
    }
    out.rgb.assign((size_t)size * size * 3, 0);
    int pad_x = (size - w) / 2, pad_y = (size - h) / 2;
    for(int y = 0; y < h; ++y)
        memcpy(&out.rgb[((size_t)(y + pad_y) * size + pad_x) * 3], decoded->data() + (size_t)y * w * 3, (size_t)w * 3);
    return out;
}

r_display_key_frame r_vss::decode_key_frame_reply(const std::vector<uint8_t>& reply, bool nv12, uint16_t w, uint16_t h)
{
    r_display_key_frame out;
    if(reply.empty() || w < 2 || h < 2)
        return out;

    try
    {
        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(reply.data(), reply.size(), version);
        if(bt["frames"].size() != 1 || !bt["frames"][0].has_key("data") || !bt.has_key("video_codec_name"))
            return out;

        auto frame = bt["frames"][0]["data"].get_blob();
        auto codec_parameters = bt.has_key("video_codec_parameters") ? bt["video_codec_parameters"].get_string() : string();
        uint16_t ow = w, oh = h, sw = 0, sh = 0;
        auto decoded = _decode_single_frame(bt["video_codec_name"].get_string(), codec_parameters, frame,
                                            nv12 ? AV_PIX_FMT_NV12 : AV_PIX_FMT_BGRA, ow, oh, true, &sw, &sh);
        if(!decoded)
            return out;

        out.ts = r_string_utils::s_to_int64(bt["frames"][0]["ts"].get_string());
        out.pixels = decoded;
        out.nv12 = nv12;
        out.w = ow;
        out.h = oh;
        out.source_w = sw;
        out.source_h = sh;
    }
    catch(const std::exception& e)
    {
        R_LOG_WARNING("decode_key_frame_reply: %s", e.what());
    }
    return out;
}

string r_vss::key_frame_reply_codec(const std::vector<uint8_t>& reply)
{
    if(reply.empty())
        return string();

    try
    {
        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(reply.data(), reply.size(), version);
        if(bt.has_key("video_codec_name"))
            return r_string_utils::to_lower(bt["video_codec_name"].get_string());
    }
    catch(const std::exception& e)
    {
        R_LOG_WARNING("key_frame_reply_codec: %s", e.what());
    }
    return string();
}

r_nullable<system_clock::time_point> r_vss::codec_change_start(
    vector<system_clock::time_point> starts, const system_clock::time_point& after, const system_clock::time_point& until,
    const string& codec, const function<string(const system_clock::time_point&)>& codec_at)
{
    r_nullable<system_clock::time_point> change;
    sort(rbegin(starts), rend(starts));
    for(const auto& start : starts)
    {
        if(start > until)
            continue;
        if(start <= after)
            break;
        auto there = codec_at(start);
        if(there.empty() || there == codec)
            break;
        // More than one segment can have come in the other codec since: back to the first of them.
        change.set_value(start);
    }
    return change;
}

r_letterboxed_frame r_vss::query_get_letterboxed_key_frame(const std::string& top_dir, r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point ts, uint16_t size, uint16_t large_edge)
{
    auto kf = _find_key_frame(top_dir, devices, camera_id, ts);
    auto out = decode_letterboxed_key_frame(kf.codec_name, kf.codec_parameters, kf.data, size, large_edge);
    out.ts = kf.ts;
    return out;
}


bool r_vss::transcode_mostly_failed(size_t video_frames_in, size_t pictures_decoded)
{
    return video_frames_in >= TRANSCODE_CHECK_MIN_FRAMES && pictures_decoded * 2 < video_frames_in;
}

string r_vss::r_failure_reason(const string& what)
{
    string reason = what.substr(0, what.find('\n'));
    // The text can come from a caller (a request's handle, URL-decoded): bound it before any pattern runs, which
    // are quadratic on a long run of letters, and drop control characters, which also keeps this function's own
    // markers (\x01, \x02) out of it.
    if(reason.size() > 512)
        reason.resize(512);
    reason.erase(remove_if(reason.begin(), reason.end(), [](unsigned char c) { return c < 0x20 || c == 0x7f; }), reason.end());

    // A URL (a camera's rtsp://user:pass@host:554/path) is not a build path: set aside while paths are cut, and its
    // credentials go before anything else. "user:pass@" can hold any character, so everything up to the last "@" of
    // the URL is dropped, and a secret passed in the query (password=..., token=...) is hidden.
    static const regex url(R"([A-Za-z][A-Za-z0-9+.\-]*://\S+)");
    static const regex credentials(R"(^([A-Za-z][A-Za-z0-9+.\-]*://)\S*@)");
    // "user:pass@" can hold a space too ("rtsp://admin:my pass@cam/"), which ends the URL pattern above part way
    // through the password. So first, for each "scheme://", everything up to the last "@" before the next one (or
    // the end) goes. That may take more than the credentials when the text has an "@" after the URL; it never
    // leaves part of them.
    {
        static const regex scheme(R"([A-Za-z][A-Za-z0-9+.\-]*://)");
        vector<pair<size_t, size_t>> schemes; // where each starts, and where its userinfo would start
        for(auto it = sregex_iterator(reason.begin(), reason.end(), scheme); it != sregex_iterator(); ++it)
            schemes.push_back({(size_t)it->position(), (size_t)(it->position() + it->length())});
        string without;
        size_t at = 0;
        for(size_t i = 0; i < schemes.size(); ++i)
        {
            auto from = schemes[i].second;
            auto to = (i + 1 < schemes.size()) ? schemes[i + 1].first : reason.size();
            auto last_at = (to > from) ? reason.rfind('@', to - 1) : string::npos;
            without.append(reason, at, from - at);
            at = (last_at != string::npos && last_at >= from) ? last_at + 1 : from;
        }
        without.append(reason, at, string::npos);
        reason = without;
    }
    static const regex secret(R"(([?&;,\s]|^)(pass(?:word|wd)?|pwd|token|secret|(?:api_?)?key)=[^&\s]*)", regex::icase);
    vector<string> urls;
    {
        string without;
        size_t at = 0;
        for(auto it = sregex_iterator(reason.begin(), reason.end(), url); it != sregex_iterator(); ++it)
        {
            without.append(reason, at, it->position() - at);
            string u = regex_replace(it->str(), credentials, "$1");
            urls.push_back(regex_replace(u, secret, "$1$2=***"));
            without += "\x01" + to_string(urls.size() - 1) + "\x02";
            at = it->position() + it->length();
        }
        without.append(reason, at, string::npos);
        reason = without;
    }
    // A bare "name=secret" outside a URL too.
    reason = regex_replace(reason, secret, "$1$2=***");

    // A path component may hold spaces ("Application Support", "Program Files") but neither starts nor ends with one
    // (a trailing space is the sentence going on), and the last part, the file, holds none. A path begins the text or
    // follows a space, quote, bracket or "=" (not "and/or").
    const string comp = R"([^\s\\/:](?:[^\\/:\n]*[^\s\\/:])?)";
    static const regex source_position(R"((^|[\s"'(=\[])(?:[A-Za-z]:)?(?:[\\/])" + comp + R"((?=[\\/]))*[\\/][^\s:\\/]+:\d+:?\s*)");
    static const regex path(R"((^|[\s"'(=\[])((?:[A-Za-z]:)?(?:[\\/])" + comp + R"((?=[\\/]))+[\\/][^\s:\\/]+))");
    // "/path/to/file.cpp:1835: ": the source position, which says nothing to a user.
    reason = regex_replace(reason, source_position, "$1");
    // Any other path: its last part.
    string out;
    size_t at = 0;
    for(auto it = sregex_iterator(reason.begin(), reason.end(), path); it != sregex_iterator(); ++it)
    {
        auto& m = *it;
        out.append(reason, at, m.position() - at);
        out += m[1].str();
        string full = m[2].str();
        out += full.substr(full.find_last_of("\\/") + 1);
        at = m.position() + m.length();
    }
    out.append(reason, at, string::npos);

    // The URLs back.
    string result;
    for(size_t i = 0; i < out.size(); ++i)
    {
        if(out[i] == '\x01')
        {
            size_t end = out.find('\x02', i);
            size_t n = 0;
            bool ok = end != string::npos && end > i + 1;
            for(size_t d = i + 1; ok && d < end; ++d)
            {
                ok = out[d] >= '0' && out[d] <= '9' && n < urls.size();
                n = n * 10 + (out[d] - '0');
            }
            if(!ok || n >= urls.size())
                break;
            result += urls[n];
            i = end;
        }
        else result += out[i];
    }
    while(!result.empty() && result.back() == ' ')
        result.pop_back();
    return result;
}

recap_result r_vss::query_get_recap(const string& top_dir, r_devices& devices, const string& camera_id, system_clock::time_point start, system_clock::time_point end)
{
    const int64_t start_ms = r_time_utils::tp_to_epoch_millis(start);
    const int64_t end_ms = r_time_utils::tp_to_epoch_millis(end);
    if(end_ms < start_ms)
        R_THROW(("A recap's end is before its start."));
    if(end_ms - start_ms > RECAP_MAX_SPAN_MS)
        R_THROW(("A recap covers at most an hour."));

    r_storage_file_reader sf(_recording_path(top_dir, devices, camera_id));

    auto plan = plan_recap(sf.key_frame_start_times(R_STORAGE_MEDIA_TYPE_VIDEO, start_ms, end_ms + 1), start_ms, end_ms);

    // Each picture fits inside the recap's size, keeping its shape, on a black canvas of it.
    vector<vector<uint8_t>> pictures;
    auto add_picture = [&](const uint8_t* yuv, uint16_t w, uint16_t h) {
        vector<uint8_t> canvas((size_t)RECAP_WIDTH * RECAP_HEIGHT * 3 / 2);
        recap_pad_yuv420p(yuv, w, h, canvas.data(), RECAP_WIDTH, RECAP_HEIGHT);
        pictures.push_back(std::move(canvas));
    };

    if(!plan.decode_all)
    {
        // No key frame in the span: the one showing at its start, if the recording has one
        // there (query_key otherwise falls back to a key frame anywhere).
        const bool showing_at_start = plan.times.empty();
        auto times = plan.times;
        if(showing_at_start)
            times.push_back(start_ms);
        for(auto t : times)
        {
            try
            {
                auto kf = _find_key_frame(sf, t);
                if(showing_at_start && (kf.ts > end_ms || kf.ts < start_ms - RECAP_DECODE_ALL_MAX_MS))
                    continue;
                uint16_t w = RECAP_WIDTH, h = RECAP_HEIGHT;
                auto decoded = _decode_single_frame(kf.codec_name, kf.codec_parameters, kf.data, AV_PIX_FMT_YUV420P, w, h, true);
                if(decoded)
                    add_picture(decoded->data(), w, h);
            }
            catch(const exception& ex)
            {
                R_LOG_WARNING("recap %s: key frame at %lld not decoded: %s", camera_id.c_str(), (long long)t, ex.what());
            }
        }
    }
    else
    {
        // From the key frame before the start (query backs up to it), every frame decoded; the
        // first at or after each planned time kept.
        auto bt_bytes = sf.query(R_STORAGE_MEDIA_TYPE_VIDEO, start_ms, end_ms + 1);
        uint32_t version = 0;
        auto bt = r_blob_tree::deserialize(bt_bytes.data(), bt_bytes.size(), version);
        const size_t n = bt.has_key("frames") ? bt["frames"].size() : 0;
        if(n > 0)
        {
            r_recorded_codec codec;
            r_next_codec(bt, R_STORAGE_MEDIA_TYPE_VIDEO, codec);
            // Each stored frame is one whole access unit, so no parser: with one, a frame comes out only when
            // the next goes in, a frame behind, and the last never does.
            const auto new_decoder = [&]() {
                r_video_decoder d(r_av::encoding_to_av_codec_id(codec.name), r_av::r_hw_accel::none, false);
                // Each frame out as it's decoded, so it's kept against its own time.
                d.set_low_latency();
                return d;
            };
            auto decoder = new_decoder();
            bool extradata_checked = false;
            size_t next = 0;
            // A decoded frame, at the time of the stored frame that made it: kept if it reaches the next planned time.
            auto consider = [&](int64_t ts) {
                if(next >= plan.times.size() || ts < plan.times[next])
                    return;
                uint16_t w = RECAP_WIDTH, h = RECAP_HEIGHT;
                _fit_inside(decoder.input_width(), decoder.input_height(), w, h);
                auto decoded = decoder.get(AV_PIX_FMT_YUV420P, w, h, 1);
                if(decoded)
                    add_picture(decoded->data(), w, h);
                while(next < plan.times.size() && plan.times[next] <= ts)
                    ++next;
            };
            const auto has_output = [](r_codec_state ds) { return ds == R_CODEC_STATE_HAS_OUTPUT || ds == R_CODEC_STATE_AGAIN_HAS_OUTPUT; };
            int64_t last_ts = 0;
            // What the decoder still holds, at the last frame's time.
            const auto empty_decoder = [&]() {
                for(int calls = 0; calls < RECAP_DECODE_CALLS && next < plan.times.size(); ++calls)
                {
                    if(!has_output(decoder.flush()))
                        break;
                    consider(last_ts);
                }
            };
            for(size_t fi = 0; fi < n && next < plan.times.size(); ++fi)
            {
                // The camera went on with its other stream, say: from this key frame on, another codec or picture size.
                if(r_next_codec(bt["frames"][fi], R_STORAGE_MEDIA_TYPE_VIDEO, codec))
                {
                    empty_decoder();
                    decoder = new_decoder();
                    extradata_checked = false;
                }
                auto data = bt["frames"][fi]["data"].get_blob();
                auto ts = r_string_utils::s_to_int64(bt["frames"][fi]["ts"].get_string());
                last_ts = ts;
                if(!extradata_checked)
                {
                    if(!_has_inline_sps(data))
                        decoder.set_extradata(r_pipeline::get_video_codec_extradata(codec.name, codec.parameters));
                    extradata_checked = true;
                }
                decoder.attach_buffer(data.data(), data.size());
                for(int calls = 0; calls < RECAP_DECODE_CALLS; ++calls)
                {
                    auto ds = decoder.decode();
                    if(!has_output(ds))
                        break;
                    consider(ts);
                }
            }
            empty_decoder();
        }
    }

    if(pictures.empty())
        R_STHROW(r_not_found_exception, ("No recording to make a recap of."));

    recap_result result;
    result.frames = pictures.size();
    result.fps = plan.fps;
    result.decode_all = plan.decode_all;

    // Software encode: a recap is a few dozen 640x360 frames, and a hardware encoder would
    // open and close a device per recap.
    const AVRational framerate {plan.fps, 1};
    r_video_encoder encoder(AV_CODEC_ID_H264, RECAP_BITRATE, RECAP_WIDTH, RECAP_HEIGHT, framerate, AV_PIX_FMT_YUV420P, 0, (uint16_t)(plan.fps * 2), AV_PROFILE_H264_MAIN, 30, "veryfast");

    auto exports_path = top_dir + PATH_SLASH + "exports";
    if(!r_fs::file_exists(exports_path))
        r_fs::mkdir(exports_path);
    auto temp_path = r_fs::temp_file_name(exports_path, "recap_") + ".mp4";

    try
    {
        {
            r_muxer muxer(temp_path);
            muxer.add_video_stream(framerate, AV_CODEC_ID_H264, RECAP_WIDTH, RECAP_HEIGHT, AV_PROFILE_H264_MAIN, 30);
            muxer.set_video_extradata(encoder.get_extradata());
            muxer.enable_faststart();
            muxer.open();

            auto write = [&](r_codec_state state, auto next_state) {
                while(state == R_CODEC_STATE_HAS_OUTPUT)
                {
                    auto pi = encoder.get();
                    muxer.write_video_frame(pi.data, pi.size, pi.pts, max((int64_t)0, pi.dts), pi.time_base, pi.key);
                    state = next_state();
                }
            };

            int64_t pts = 0;
            for(auto& p : pictures)
            {
                encoder.attach_buffer(p.data(), p.size(), pts++);
                write(encoder.encode(), [&]() { return encoder.encode(); });
            }
            write(encoder.flush(), [&]() { return encoder.flush(); });

            muxer.finalize();
        }

        result.mp4 = r_fs::read_file(temp_path);
        r_fs::remove_file(temp_path);
    }
    catch(...)
    {
        if(r_fs::file_exists(temp_path))
            r_fs::remove_file(temp_path);
        throw;
    }

    return result;
}
