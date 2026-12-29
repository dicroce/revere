
#include "test_r_codec.h"
#include "bad_guy.h"
#include "stream_probe_clips.h"
#include "r_av/r_video_decoder.h"
#include "r_av/r_failure_run.h"
#include "r_av/r_video_encoder.h"
#include "r_av/r_hw_accel.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <future>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <vector>
#include "r_av/r_demuxer.h"
#include "r_av/r_muxer.h"
#include "r_utils/r_file.h"
#ifndef IS_WINDOWS
#include <sys/mman.h>
#include <unistd.h>
#endif

// Added to the global namespace by test_r_mux.cpp, so extern'd here:
extern unsigned char true_north_mp4[];
extern unsigned int true_north_mp4_len;
extern unsigned char bad_guy_mp4[];
extern unsigned int bad_guy_mp4_len;

using namespace std;
using namespace std::chrono;
using namespace r_utils;
using namespace r_av;
using namespace r_av;

REGISTER_TEST_FIXTURE(test_r_codec);

void test_r_codec::setup()
{
    r_fs::write_file(true_north_mp4, true_north_mp4_len, "true_north.mp4");
    r_fs::write_file(bad_guy_mp4, bad_guy_mp4_len, "bad_guy.mp4");
}

void test_r_codec::teardown()
{
    r_fs::remove_file("true_north.mp4");
    r_fs::remove_file("bad_guy.mp4");
    if(r_fs::file_exists("truer_north.mp4"))
        r_fs::remove_file("truer_north.mp4");
}

void test_r_codec::test_basic_video_decode()
{
    r_demuxer demuxer("true_north.mp4", true);
    auto video_stream_index = demuxer.get_video_stream_index();
    auto vsi = demuxer.get_stream_info(video_stream_index);

    r_video_decoder decoder(vsi.codec_id);

    while(demuxer.read_frame())
    {
        auto fi = demuxer.get_frame_info();

        if(fi.index == video_stream_index)
        {
            decoder.attach_buffer(fi.data, fi.size);

            r_codec_state decode_state = R_CODEC_STATE_INITIALIZED;

            while(decode_state != R_CODEC_STATE_HUNGRY)
            {
                decode_state = decoder.decode();

                if(decode_state == R_CODEC_STATE_HAS_OUTPUT)
                {
                    auto frame = decoder.get(AV_PIX_FMT_ARGB, 640, 480, 1);
                    RTF_ASSERT(frame->size() > 0);
                }
            }
        }
    }
}

void test_r_codec::test_basic_video_transcode()
{
    {
        r_demuxer demuxer("true_north.mp4", true);
        auto video_stream_index = demuxer.get_video_stream_index();
        auto vsi = demuxer.get_stream_info(video_stream_index);

        RTF_ASSERT(vsi.resolution.first == 640);
        RTF_ASSERT(vsi.resolution.second == 360);

        r_video_decoder decoder(vsi.codec_id);
        decoder.set_extradata(demuxer.get_extradata(video_stream_index));
        r_video_encoder encoder(AV_CODEC_ID_H264, 1000000, (uint16_t)320, (uint16_t)240, vsi.frame_rate, AV_PIX_FMT_YUV420P, 0, (uint16_t)vsi.frame_rate.num, vsi.profile, vsi.level);

        r_muxer muxer("truer_north.mp4");
        muxer.add_video_stream(vsi.frame_rate, AV_CODEC_ID_H264, (uint16_t)320, (uint16_t)240, vsi.profile, vsi.level);
        muxer.set_video_extradata(encoder.get_extradata());
        muxer.open();

        r_frame_info fi;
        int64_t frame_num = 0;

        while(demuxer.read_frame())
        {
            fi = demuxer.get_frame_info();

            if(fi.index == video_stream_index)
            {
                decoder.attach_buffer(fi.data, fi.size);

                auto decode_state = decoder.decode();

                if(decode_state == R_CODEC_STATE_AGAIN)
                    continue;

                if(decode_state == R_CODEC_STATE_HAS_OUTPUT || decode_state == R_CODEC_STATE_AGAIN_HAS_OUTPUT)
                {
                    auto frame = decoder.get(AV_PIX_FMT_YUV420P, 320, 240, 1);

                    int encode_attempts = 10;

    ENCODE_AGAIN_TOP:
                    --encode_attempts;
                    encoder.attach_buffer(frame->data(), frame->size(), frame_num);
                    frame_num++;

                    auto encode_state = encoder.encode();

                    if(encode_state == R_CODEC_STATE_AGAIN && encode_attempts > 0)
                        goto ENCODE_AGAIN_TOP;

                    if(encode_state == R_CODEC_STATE_HAS_OUTPUT)
                    {
                        auto pi = encoder.get();
                        muxer.write_video_frame(pi.data, pi.size, pi.pts, pi.dts, pi.time_base, pi.key);
                    }

                    if(decode_state == R_CODEC_STATE_AGAIN_HAS_OUTPUT)
                        continue;
                }
            }
        }

        auto decode_state = decoder.flush();
        if(decode_state == R_CODEC_STATE_HAS_OUTPUT)
        {
            auto frame = decoder.get(AV_PIX_FMT_YUV420P, 320, 240, 1);

            int encode_attempts = 10;

    ENCODE_AGAIN_BOTTOM:
            --encode_attempts;
            encoder.attach_buffer(frame->data(), frame->size(), frame_num);
            frame_num++;

            auto encode_state = encoder.encode();

            if(encode_state == R_CODEC_STATE_AGAIN && encode_attempts > 0)
                goto ENCODE_AGAIN_BOTTOM;

            if(encode_state == R_CODEC_STATE_HAS_OUTPUT)
            {
                auto pi = encoder.get();
                muxer.write_video_frame(pi.data, pi.size, pi.pts, pi.dts, pi.time_base, pi.key);
            }
        }

        muxer.finalize();
    }

    r_demuxer demuxer("truer_north.mp4", true);
    auto video_stream_index = demuxer.get_video_stream_index();
    auto vsi = demuxer.get_stream_info(video_stream_index);
    RTF_ASSERT(vsi.resolution.first == 320);
    RTF_ASSERT(vsi.resolution.second == 240);

}


// A JPEG snapshot must be encoded at a usable quality. Encode a synthetic
// frame and read the luma quantization table (DQT) out of the JPEG: the DC
// entry of the standard IJG table is 16 at quality 50 and scales inversely
// with quality. The old rate-controlled path pinned the quantizer and
// produced DC entries around 35 (quality ~20); qscale 3 gives ~6.
void test_r_codec::test_mjpeg_snapshot_quality()
{
    const uint16_t w = 320, h = 240;
    std::vector<uint8_t> yuv(w * h * 3 / 2);
    for(int y = 0; y < h; ++y)
        for(int x = 0; x < w; ++x)
            yuv[y * w + x] = (uint8_t)((x * 255) / w);          // horizontal luma ramp
    std::fill(yuv.begin() + w * h, yuv.end(), 128);             // neutral chroma

    r_video_encoder encoder(AV_CODEC_ID_MJPEG, 0, w, h, {1,1}, AV_PIX_FMT_YUVJ420P, 0, 1, 0, 0);
    encoder.attach_buffer(yuv.data(), yuv.size(), 0);
    RTF_ASSERT(encoder.encode() == R_CODEC_STATE_HAS_OUTPUT);
    auto pi = encoder.get();
    RTF_ASSERT(pi.size > 4);
    RTF_ASSERT(pi.data[0] == 0xFF && pi.data[1] == 0xD8); // SOI

    // Walk markers to the first DQT (0xFFDB); table 0 is luma.
    const uint8_t* p = pi.data + 2;
    const uint8_t* end = pi.data + pi.size;
    int dc_quant = -1;
    while(p + 4 <= end && p[0] == 0xFF)
    {
        uint8_t marker = p[1];
        uint16_t len = (uint16_t)((p[2] << 8) | p[3]);
        if(marker == 0xDB)
        {
            uint8_t pq_tq = p[4];
            RTF_ASSERT((pq_tq & 0x0F) == 0); // first table is luma
            dc_quant = (pq_tq >> 4) ? ((p[5] << 8) | p[6]) : p[5];
            break;
        }
        if(marker == 0xDA) break; // start of scan, no DQT found
        p += 2 + len;
    }
    RTF_ASSERT(dc_quant > 0);
    RTF_ASSERT(dc_quant <= 8);   // ~quality 85+; the regression produced ~35
}

namespace
{

const uint16_t PAD_W = 320, PAD_H = 240;

// A picture to check the decode against: a gradient with a bright block.
vector<uint8_t> pad_test_picture()
{
    vector<uint8_t> yuv(PAD_W * PAD_H * 3 / 2, 128);
    for(int y = 0; y < PAD_H; ++y)
        for(int x = 0; x < PAD_W; ++x)
            yuv[y * PAD_W + x] = (uint8_t)(16 + ((x + y) % 200));
    for(int y = 80; y < 160; ++y)
        for(int x = 120; x < 200; ++x)
            yuv[y * PAD_W + x] = 235;
    return yuv;
}

// Mean absolute luma difference between a decode and the source picture.
double luma_error(const vector<uint8_t>& a, const vector<uint8_t>& b)
{
    double sum = 0;
    for(size_t i = 0; i < (size_t)PAD_W * PAD_H; ++i)
        sum += abs((int)a[i] - (int)b[i]);
    return sum / (PAD_W * PAD_H);
}

#ifndef IS_WINDOWS
// `data` copied so its last byte is the last readable byte: the next page is
// PROT_NONE, so reading even one byte past the end faults.
struct guarded_copy
{
    uint8_t* base {nullptr};
    size_t mapped {0};
    const uint8_t* data {nullptr};

    explicit guarded_copy(const vector<uint8_t>& src)
    {
        size_t page = (size_t)sysconf(_SC_PAGESIZE);
        size_t pages = (src.size() + page - 1) / page + 1;
        mapped = pages * page;
        void* p = mmap(nullptr, mapped, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
        RTF_ASSERT(p != MAP_FAILED);
        base = (uint8_t*)p;
        RTF_ASSERT(mprotect(base + mapped - page, page, PROT_NONE) == 0);
        uint8_t* start = base + mapped - page - src.size();
        memcpy(start, src.data(), src.size());
        data = start;
    }
    ~guarded_copy()
    {
        if(base)
            munmap(base, mapped);
    }
};
#endif

}

// FFmpeg reads up to AV_INPUT_BUFFER_PADDING_SIZE past the end of its input.
// A key frame whose buffer ends exactly at a page boundary (a stored frame in
// a vector) used to fault there, or read a neighbour's heap. Decoded in parse
// mode, in direct mode with the parameter sets as extradata (set_extradata()
// copies them, so this checks decoding with extradata, not its padding), and
// through a decoder moved between attach_buffer() and decode().
void test_r_codec::test_decode_input_ending_at_a_page()
{
#ifndef IS_WINDOWS
    auto src = pad_test_picture();

    r_video_encoder enc(AV_CODEC_ID_H264, 1000000, PAD_W, PAD_H, AVRational{30, 1}, AV_PIX_FMT_YUV420P, 0, 30,
                        AV_PROFILE_H264_HIGH, 41, "veryfast", "zerolatency");
    auto parameter_sets = enc.get_extradata();
    RTF_ASSERT(parameter_sets.empty() || parameter_sets[0] == 0);  // Annex B
    enc.attach_buffer(src.data(), src.size(), 0);
    vector<uint8_t> idr;
    while(enc.encode() == R_CODEC_STATE_HAS_OUTPUT)
    {
        auto pi = enc.get();
        idr.assign(pi.data, pi.data + pi.size);
    }
    while(idr.empty() && enc.flush() == R_CODEC_STATE_HAS_OUTPUT)
    {
        auto pi = enc.get();
        idr.assign(pi.data, pi.data + pi.size);
    }
    RTF_ASSERT(!idr.empty());

    auto decode_all = [](r_video_decoder& dec) -> shared_ptr<vector<uint8_t>> {
        for(int i = 0; i < 10; ++i)
        {
            auto st = dec.decode();
            if(st == R_CODEC_STATE_HAS_OUTPUT || st == R_CODEC_STATE_AGAIN_HAS_OUTPUT)
                return dec.get(AV_PIX_FMT_YUV420P, PAD_W, PAD_H, 1);
        }
        for(int i = 0; i < 10; ++i)
            if(dec.flush() == R_CODEC_STATE_HAS_OUTPUT)
                return dec.get(AV_PIX_FMT_YUV420P, PAD_W, PAD_H, 1);
        return nullptr;
    };

    // Parse mode, parameter sets in band: what r_query's single-frame decode does.
    {
        vector<uint8_t> frame = parameter_sets;
        frame.insert(frame.end(), idr.begin(), idr.end());
        guarded_copy g(frame);
        r_video_decoder dec(AV_CODEC_ID_H264, r_hw_accel::none, true);
        dec.attach_buffer(g.data, frame.size());
        auto out = decode_all(dec);
        RTF_ASSERT(out && luma_error(*out, src) < 6.0);
    }

    // Direct mode, parameter sets as extradata.
    if(!parameter_sets.empty())
    {
        guarded_copy g(idr);
        r_video_decoder dec(AV_CODEC_ID_H264);
        dec.set_extradata(parameter_sets);
        dec.attach_buffer(g.data, idr.size());
        auto out = decode_all(dec);
        RTF_ASSERT(out && luma_error(*out, src) < 6.0);
    }

    // Moved between attach_buffer() and decode(): the padded copy moves with it.
    {
        vector<uint8_t> frame = parameter_sets;
        frame.insert(frame.end(), idr.begin(), idr.end());
        r_video_decoder first(AV_CODEC_ID_H264, r_hw_accel::none, true);
        {
            guarded_copy g(frame);
            first.attach_buffer(g.data, frame.size());
        }   // the caller's buffer is gone; the decoder decodes its own copy
        r_video_decoder moved(std::move(first));
        auto out = decode_all(moved);
        RTF_ASSERT(out && luma_error(*out, src) < 6.0);
    }
#endif
}

void test_r_codec::test_decode_again_after_its_input_sends_nothing()
{
    // A caller that drains with decode() until it stops giving output (the frame tap does) calls it once more after
    // each frame is out. With nothing left to send, that call takes a frame the decoder holds, if any, and is
    // otherwise hungry: it doesn't send an empty packet, which FFmpeg refuses with an error for every frame.
    const uint16_t w = 320, h = 240;
    r_video_encoder enc(AV_CODEC_ID_H264, 500000, w, h, AVRational{15, 1}, AV_PIX_FMT_YUV420P, 0, 15,
                        AV_PROFILE_H264_MAIN, 41, "veryfast", "zerolatency");
    vector<uint8_t> picture(w * h * 3 / 2, 128);
    vector<vector<uint8_t>> packets;
    for(int i = 0; i < 10; ++i)
    {
        enc.attach_buffer(picture.data(), picture.size(), i);
        while(enc.encode() == R_CODEC_STATE_HAS_OUTPUT)
        {
            auto pi = enc.get();
            packets.emplace_back(pi.data, pi.data + pi.size);
        }
    }
    RTF_ASSERT(packets.size() >= 5);

    int send_errors = 0;
    r_logger::set_log_callback([&](r_logger::LOG_LEVEL, const string& message) {
        if(message.find("Failed to send packet") != string::npos)
            ++send_errors;
    });

    r_video_decoder dec(AV_CODEC_ID_H264);
    dec.set_extradata(enc.get_extradata());
    int pictures = 0;
    for(auto& p : packets)
    {
        dec.attach_buffer(p.data(), p.size());
        r_codec_state st = R_CODEC_STATE_HUNGRY;
        for(int calls = 0; calls < 5; ++calls)
        {
            st = dec.decode();
            if(st != R_CODEC_STATE_HAS_OUTPUT && st != R_CODEC_STATE_AGAIN_HAS_OUTPUT)
                break;
            ++pictures;
        }
        RTF_ASSERT(st == R_CODEC_STATE_HUNGRY);
    }
    r_logger::clear_log_callback();

    RTF_ASSERT(send_errors == 0);
    // Every frame came out once, none twice.
    RTF_ASSERT(pictures == (int)packets.size());
}

namespace
{
// A flat grey picture's stream, and whether a decoder given it puts out that picture.
const uint16_t GREY_W = 320, GREY_H = 240;
vector<vector<uint8_t>> grey_stream(vector<uint8_t>& extradata)
{
    r_video_encoder enc(AV_CODEC_ID_H264, 500000, GREY_W, GREY_H, AVRational{15, 1}, AV_PIX_FMT_YUV420P, 0, 15,
                        AV_PROFILE_H264_MAIN, 41, "veryfast", "zerolatency");
    vector<uint8_t> picture(GREY_W * GREY_H * 3 / 2, 128);
    vector<vector<uint8_t>> packets;
    for(int i = 0; i < 10; ++i)
    {
        enc.attach_buffer(picture.data(), picture.size(), i);
        while(enc.encode() == R_CODEC_STATE_HAS_OUTPUT)
        {
            auto pi = enc.get();
            packets.emplace_back(pi.data, pi.data + pi.size);
        }
    }
    extradata = enc.get_extradata();
    return packets;
}

bool decodes_grey(r_video_decoder& dec)
{
    vector<uint8_t> extradata;
    auto packets = grey_stream(extradata);
    dec.set_extradata(extradata);
    for(auto& p : packets)
    {
        dec.attach_buffer(p.data(), p.size());
        auto st = dec.decode();
        if(st == R_CODEC_STATE_HAS_OUTPUT || st == R_CODEC_STATE_AGAIN_HAS_OUTPUT)
        {
            auto out = dec.get(AV_PIX_FMT_YUV420P, GREY_W, GREY_H, 1);
            if(!out || out->size() < (size_t)GREY_W * GREY_H)
                return false;
            for(size_t i = 0; i < (size_t)GREY_W * GREY_H; ++i)
                if(abs((int)(*out)[i] - 128) > 4)
                    return false;
            return true;
        }
    }
    return false;
}

// A device that can't be created, as CUDA fails when the GPU has no room for another context: FFmpeg's line in its
// three pieces, then a second line, as a backend that reports in two steps logs.
int failing_device_create(AVBufferRef**, AVHWDeviceType)
{
    av_log(nullptr, AV_LOG_ERROR, "cuCtxCreate(&hwctx->cuda_ctx, desired_flags, hwctx->internal->cuda_device) failed");
    av_log(nullptr, AV_LOG_ERROR, " -> CUDA_ERROR_OUT_OF_MEMORY: out of memory");
    av_log(nullptr, AV_LOG_ERROR, "\n");
    av_log(nullptr, AV_LOG_ERROR, "Device creation failed: %d.\n", AVERROR_EXTERNAL);
    return AVERROR_EXTERNAL;
}
}

void test_r_codec::test_hw_device_failure_decodes_in_software()
{
    // The backend probed at startup, failing for a later decoder (no room on the GPU, a driver reset, an RDP
    // session): the decoder decodes in software, with one warning saying why in FFmpeg's own words, instead of
    // throwing and failing the stream.
    auto accel = r_find_best_hw_accel(AV_CODEC_ID_H264);
    if(accel == r_hw_accel::none)
        RTF_SKIP("no hardware decoder on this machine to fail");

    vector<string> warnings;
    r_logger::set_log_callback([&](r_logger::LOG_LEVEL, const string& message) {
        if(message.find("decoding in software") != string::npos)
            warnings.push_back(message);
    });
    r_hw_device_create_override(failing_device_create);
    bool decoded = false;
    try
    {
        r_video_decoder dec(AV_CODEC_ID_H264, accel);
        decoded = decodes_grey(dec);
    }
    catch(...) {}
    r_hw_device_create_override(nullptr);
    r_logger::clear_log_callback();

    RTF_ASSERT(decoded);
    RTF_ASSERT(warnings.size() == 1);
    RTF_ASSERT(warnings[0].find("Generic error in an external library") != string::npos);
    // FFmpeg's lines, joined into the one warning (the logger would split it at a newline).
    RTF_ASSERT(warnings[0].find("cuCtxCreate(&hwctx->cuda_ctx, desired_flags, hwctx->internal->cuda_device) failed -> CUDA_ERROR_OUT_OF_MEMORY: out of memory Device creation failed: -542398533.") != string::npos);

    // The hardware again, as before.
    r_video_decoder hw(AV_CODEC_ID_H264, accel);
    RTF_ASSERT(decodes_grey(hw));
}

namespace
{
// A grey stream with a key frame every 5 pictures.
vector<vector<uint8_t>> grey_gop5_stream(int pictures, vector<uint8_t>& extradata)
{
    r_video_encoder enc(AV_CODEC_ID_H264, 500000, GREY_W, GREY_H, AVRational{15, 1}, AV_PIX_FMT_YUV420P, 0, 5,
                        AV_PROFILE_H264_MAIN, 41, "veryfast", "zerolatency");
    vector<uint8_t> picture(GREY_W * GREY_H * 3 / 2, 128);
    vector<vector<uint8_t>> packets;
    for(int i = 0; i < pictures; ++i)
    {
        enc.attach_buffer(picture.data(), picture.size(), i);
        while(enc.encode() == R_CODEC_STATE_HAS_OUTPUT)
        {
            auto pi = enc.get();
            packets.emplace_back(pi.data, pi.data + pi.size);
        }
    }
    extradata = enc.get_extradata();
    return packets;
}

// Device creation that fails (as CUDA out of memory) for the first g_fail_creates calls, then makes the real device.
int g_creates = 0, g_fail_creates = 0;
int sometimes_failing_device_create(AVBufferRef** ctx, AVHWDeviceType type)
{
    if(g_creates++ < g_fail_creates)
        return failing_device_create(ctx, type);
    return av_hwdevice_ctx_create(ctx, type, nullptr, nullptr, 0);
}

// The hardware decoder this build's H.264 decoder has, if any (for tests where every device creation fails, so no
// hardware is needed).
r_hw_accel any_h264_hw_accel()
{
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    const pair<r_hw_accel, AVHWDeviceType> backends[] = {
        {r_hw_accel::cuda, AV_HWDEVICE_TYPE_CUDA}, {r_hw_accel::vaapi, AV_HWDEVICE_TYPE_VAAPI},
        {r_hw_accel::qsv, AV_HWDEVICE_TYPE_QSV}, {r_hw_accel::d3d11va, AV_HWDEVICE_TYPE_D3D11VA},
        {r_hw_accel::videotoolbox, AV_HWDEVICE_TYPE_VIDEOTOOLBOX}};
    for(auto& [a, type] : backends)
        if(r_hw_accel_get_pix_fmt(codec, type) != AV_PIX_FMT_NONE)
            return a;
    return r_hw_accel::none;
}

bool grey_picture(r_video_decoder& dec)
{
    auto out = dec.get(AV_PIX_FMT_YUV420P, GREY_W, GREY_H, 1);
    if(!out || out->size() < (size_t)GREY_W * GREY_H)
        return false;
    for(size_t i = 0; i < (size_t)GREY_W * GREY_H; ++i)
        if(abs((int)(*out)[i] - 128) > 4)
            return false;
    return true;
}
}

void test_r_codec::test_annexb_key_frames()
{
    const vector<uint8_t> h264_idr {0, 0, 0, 1, 0x67, 1, 2, 0, 0, 1, 0x68, 3, 0, 0, 1, 0x65, 0x88};
    const vector<uint8_t> h264_p {0, 0, 0, 1, 0x41, 0x9a, 0, 0, 1, 0x06, 5};
    const vector<uint8_t> h264_sps_only {0, 0, 0, 1, 0x67, 0x65};   // 0x65 inside the SPS, not after a start code
    RTF_ASSERT(r_annexb_has_key_frame(AV_CODEC_ID_H264, h264_idr.data(), h264_idr.size()));
    RTF_ASSERT(!r_annexb_has_key_frame(AV_CODEC_ID_H264, h264_p.data(), h264_p.size()));
    RTF_ASSERT(!r_annexb_has_key_frame(AV_CODEC_ID_H264, h264_sps_only.data(), h264_sps_only.size()));
    // H.265: IDR_W_RADL (19) and CRA (21) are IRAP pictures, TRAIL_R (1) and the VPS (32) aren't.
    const vector<uint8_t> hevc_idr {0, 0, 1, 0x40, 1, 0, 0, 1, 19 << 1, 1};
    const vector<uint8_t> hevc_cra {0, 0, 0, 1, 21 << 1, 1};
    const vector<uint8_t> hevc_trail {0, 0, 1, 1 << 1, 1};
    RTF_ASSERT(r_annexb_has_key_frame(AV_CODEC_ID_HEVC, hevc_idr.data(), hevc_idr.size()));
    RTF_ASSERT(r_annexb_has_key_frame(AV_CODEC_ID_HEVC, hevc_cra.data(), hevc_cra.size()));
    RTF_ASSERT(!r_annexb_has_key_frame(AV_CODEC_ID_HEVC, hevc_trail.data(), hevc_trail.size()));
    // H.264's IDR read as H.265 is not one (0x65 is NAL type 50), nor is anything in another codec.
    RTF_ASSERT(!r_annexb_has_key_frame(AV_CODEC_ID_HEVC, h264_p.data(), h264_p.size()));
    RTF_ASSERT(!r_annexb_has_key_frame(AV_CODEC_ID_MJPEG, h264_idr.data(), h264_idr.size()));
    RTF_ASSERT(!r_annexb_has_key_frame(AV_CODEC_ID_H264, h264_idr.data(), 3));
}

void test_r_codec::test_hw_device_retry_moves_to_hardware_at_a_key_frame()
{
    // A GPU still held by the recorder that just exited: the device can't be made for a new decoder, and can a
    // moment later. The decoder decodes in software, tries again at key frames once each wait is over, and moves
    // to the hardware at the first key frame where it can, with every picture whole.
    auto accel = r_find_best_hw_accel(AV_CODEC_ID_H264);
    if(accel == r_hw_accel::none)
        RTF_SKIP("no working hardware decoder here");

    vector<uint8_t> extradata;
    auto packets = grey_gop5_stream(15, extradata);   // key frames at 0, 5 and 10
    RTF_ASSERT(packets.size() == 15);
    for(size_t i = 0; i < packets.size(); ++i)
        RTF_ASSERT(r_annexb_has_key_frame(AV_CODEC_ID_H264, packets[i].data(), packets[i].size()) == (i % 5 == 0));

    g_creates = 0;
    g_fail_creates = 2;   // the decoder's own, and the try at the first key frame
    r_hw_device_create_override(sometimes_failing_device_create);
    r_video_decoder_hw_retry_wait_override(0);
    vector<int> creates_after;
    vector<r_hw_accel> accel_after;
    int pictures = 0, grey = 0;
    try
    {
        r_video_decoder dec(AV_CODEC_ID_H264, accel);
        RTF_ASSERT(dec.hw_accel() == r_hw_accel::none);
        dec.set_extradata(extradata);
        for(auto& p : packets)
        {
            dec.attach_buffer(p.data(), p.size());
            for(auto st = dec.decode(); st == R_CODEC_STATE_HAS_OUTPUT || st == R_CODEC_STATE_AGAIN_HAS_OUTPUT; st = dec.decode())
            {
                ++pictures;
                if(grey_picture(dec))
                    ++grey;
                if(st == R_CODEC_STATE_HAS_OUTPUT)
                    break;
            }
            creates_after.push_back(g_creates);
            accel_after.push_back(dec.hw_accel());
        }
        while(dec.flush() == R_CODEC_STATE_HAS_OUTPUT)
        {
            ++pictures;
            if(grey_picture(dec))
                ++grey;
        }
    }
    catch(...) {}
    r_hw_device_create_override(nullptr);
    r_video_decoder_hw_retry_wait_override(-1);

    RTF_ASSERT(creates_after.size() == 15);
    // Tried at the first key frame (failing), not at the pictures after it, and again at the next key frame.
    RTF_ASSERT(creates_after[0] == 2 && creates_after[4] == 2);
    RTF_ASSERT(accel_after[4] == r_hw_accel::none);
    RTF_ASSERT(creates_after[5] == 3 && creates_after[14] == 3);
    RTF_ASSERT(accel_after[5] == accel && accel_after[14] == accel);
    // Every picture that came out is whole (software decode may drop the few it held back at the move).
    RTF_ASSERT(pictures >= 10);
    RTF_ASSERT(grey == pictures);
}

void test_r_codec::test_hw_device_retries_stop_after_a_few()
{
    // A device that never comes: R_HW_DEVICE_RETRIES tries, each at the first key frame after its wait, one warning at
    // the end, then software for good. No hardware needed: every device creation fails, so any backend this build's
    // H.264 decoder has will do.
    auto accel = any_h264_hw_accel();
    if(accel == r_hw_accel::none)
        RTF_SKIP("no hardware decoder in this build");

    vector<uint8_t> extradata;
    const int pictures = (R_HW_DEVICE_RETRIES + 2) * 5;   // a key frame for each try, and one after the last
    auto packets = grey_gop5_stream(pictures, extradata);
    vector<string> gave_up;
    r_logger::set_log_callback([&](r_logger::LOG_LEVEL, const string& message) {
        if(message.find("still unavailable") != string::npos)
            gave_up.push_back(message);
    });
    g_creates = 0;
    g_fail_creates = 1000;
    r_hw_device_create_override(sometimes_failing_device_create);
    r_video_decoder_hw_retry_wait_override(0);
    bool software = false;
    int grey = 0;
    vector<int> creates_after;
    try
    {
        r_video_decoder dec(AV_CODEC_ID_H264, accel);
        dec.set_extradata(extradata);
        for(auto& p : packets)
        {
            dec.attach_buffer(p.data(), p.size());
            auto st = dec.decode();
            if((st == R_CODEC_STATE_HAS_OUTPUT || st == R_CODEC_STATE_AGAIN_HAS_OUTPUT) && grey_picture(dec))
                ++grey;
            creates_after.push_back(g_creates);
        }
        software = dec.hw_accel() == r_hw_accel::none;
    }
    catch(...) {}
    r_hw_device_create_override(nullptr);
    r_video_decoder_hw_retry_wait_override(-1);
    r_logger::clear_log_callback();

    // The decoder's own try, then one at each of the first R_HW_DEVICE_RETRIES key frames (0, 5, 10, ...), none
    // between or after.
    RTF_ASSERT(packets.size() == (size_t)pictures);
    RTF_ASSERT(creates_after.size() == (size_t)pictures);
    for(size_t i = 0; i < creates_after.size(); ++i)
        RTF_ASSERT(creates_after[i] == 1 + min((int)(i / 5) + 1, R_HW_DEVICE_RETRIES));
    RTF_ASSERT(g_creates == 1 + R_HW_DEVICE_RETRIES);
    RTF_ASSERT(gave_up.size() == 1);
    RTF_ASSERT(gave_up[0].find("CUDA_ERROR_OUT_OF_MEMORY") != string::npos);
    RTF_ASSERT(software);
    RTF_ASSERT(grey > 0);
}

namespace
{
int64_t g_fake_now_ms = 0;
int64_t fake_now_ms() { return g_fake_now_ms; }


// Device creation that fails (as CUDA out of memory) until the fake clock reaches g_free_at_ms, then makes the real
// device; each call's fake time goes in g_tried_at_ms.
int64_t g_free_at_ms = 0;
vector<int64_t> g_tried_at_ms;
int device_create_freed_later(AVBufferRef** ctx, AVHWDeviceType type)
{
    g_tried_at_ms.push_back(g_fake_now_ms);
    if(g_fake_now_ms < g_free_at_ms)
        return failing_device_create(ctx, type);
    return av_hwdevice_ctx_create(ctx, type, nullptr, nullptr, 0);
}
}

void test_r_codec::test_hw_device_retry_waits_double_up_to_a_minute()
{
    // A picture a second on a fake clock, a key frame every 5 s, a device that never comes: the tries come at the
    // first key frames at or after 5 s, then 10, 20 and 40 s later, then each minute, R_HW_DEVICE_RETRIES in all.
    auto accel = any_h264_hw_accel();
    if(accel == r_hw_accel::none)
        RTF_SKIP("no hardware decoder in this build");

    vector<uint8_t> extradata;
    auto packets = grey_gop5_stream(380, extradata);
    g_fake_now_ms = 0;
    g_free_at_ms = INT64_MAX;
    g_tried_at_ms.clear();
    r_hw_device_create_override(device_create_freed_later);
    r_video_decoder_hw_retry_clock_override(fake_now_ms);
    try
    {
        r_video_decoder dec(AV_CODEC_ID_H264, accel);
        dec.set_extradata(extradata);
        for(size_t i = 0; i < packets.size(); ++i)
        {
            g_fake_now_ms = (int64_t)i * 1000;
            dec.attach_buffer(packets[i].data(), packets[i].size());
            dec.decode();
        }
    }
    catch(...) {}
    r_hw_device_create_override(nullptr);
    r_video_decoder_hw_retry_clock_override(nullptr);

    // The decoder's own try at 0, then the retries; none after the last, though the stream goes on past when the
    // next would have been.
    const vector<int64_t> expected {0, 5000, 15000, 35000, 75000, 135000, 195000, 255000, 315000};
    RTF_ASSERT(packets.size() == 380);
    RTF_ASSERT(R_HW_DEVICE_RETRIES == 8);
    RTF_ASSERT(g_tried_at_ms == expected);
}

void test_r_codec::test_hw_device_freed_after_a_minute_is_picked_up()
{
    // A GPU that comes free 60 s and, in a second run, 90 s after the decoder was made (as one was seen to, after a
    // restart): picked up at the first try after, at 75 s and at 135 s, and kept. Needs a working hardware decoder.
    auto accel = r_find_best_hw_accel(AV_CODEC_ID_H264);
    if(accel == r_hw_accel::none)
        RTF_SKIP("no working hardware decoder here");

    vector<uint8_t> extradata;
    auto packets = grey_gop5_stream(150, extradata);
    RTF_ASSERT(packets.size() == 150);
    for(auto [free_at_s, on_hw_from_s] : {pair<int, size_t>{60, 75}, pair<int, size_t>{90, 135}})
    {
        g_fake_now_ms = 0;
        g_free_at_ms = free_at_s * 1000;
        g_tried_at_ms.clear();
        r_hw_device_create_override(device_create_freed_later);
        r_video_decoder_hw_retry_clock_override(fake_now_ms);
        vector<r_hw_accel> accel_after;
        int pictures = 0, grey = 0;
        try
        {
            r_video_decoder dec(AV_CODEC_ID_H264, accel);
            dec.set_extradata(extradata);
            for(size_t i = 0; i < packets.size(); ++i)
            {
                g_fake_now_ms = (int64_t)i * 1000;
                dec.attach_buffer(packets[i].data(), packets[i].size());
                for(auto st = dec.decode(); st == R_CODEC_STATE_HAS_OUTPUT || st == R_CODEC_STATE_AGAIN_HAS_OUTPUT; st = dec.decode())
                {
                    ++pictures;
                    if(grey_picture(dec))
                        ++grey;
                    if(st == R_CODEC_STATE_HAS_OUTPUT)
                        break;
                }
                accel_after.push_back(dec.hw_accel());
            }
        }
        catch(...) {}
        r_hw_device_create_override(nullptr);
        r_video_decoder_hw_retry_clock_override(nullptr);

        RTF_ASSERT(accel_after.size() == 150);
        RTF_ASSERT(accel_after[on_hw_from_s - 1] == r_hw_accel::none);
        for(size_t i = on_hw_from_s; i < accel_after.size(); ++i)
            RTF_ASSERT(accel_after[i] == accel);
        RTF_ASSERT(g_tried_at_ms.back() == (int64_t)on_hw_from_s * 1000);
        RTF_ASSERT(pictures >= 140);
        RTF_ASSERT(grey == pictures);
    }
}

namespace
{
// A device that can't be made because the backend isn't there at all, as when CUDA's library won't load.
int missing_device_create(AVBufferRef**, AVHWDeviceType)
{
    av_log(nullptr, AV_LOG_ERROR, "Cannot load libcuda.so.1\n");
    return AVERROR_UNKNOWN;
}

// The backends r_find_best_hw_accel tries for H.264 in this build, in its order, with their device types.
vector<pair<r_hw_accel, AVHWDeviceType>> h264_probe_order()
{
#if defined(IS_WINDOWS)
    const pair<r_hw_accel, AVHWDeviceType> order[] = {{r_hw_accel::cuda, AV_HWDEVICE_TYPE_CUDA},
        {r_hw_accel::qsv, AV_HWDEVICE_TYPE_QSV}, {r_hw_accel::d3d11va, AV_HWDEVICE_TYPE_D3D11VA}};
#elif defined(IS_MACOS)
    const pair<r_hw_accel, AVHWDeviceType> order[] = {{r_hw_accel::videotoolbox, AV_HWDEVICE_TYPE_VIDEOTOOLBOX}};
#else
    const pair<r_hw_accel, AVHWDeviceType> order[] = {{r_hw_accel::cuda, AV_HWDEVICE_TYPE_CUDA},
        {r_hw_accel::vaapi, AV_HWDEVICE_TYPE_VAAPI}, {r_hw_accel::qsv, AV_HWDEVICE_TYPE_QSV}};
#endif
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    vector<pair<r_hw_accel, AVHWDeviceType>> found;
    for(auto& b : order)
        if(r_hw_accel_get_pix_fmt(codec, b.second) != AV_PIX_FMT_NONE)
            found.push_back(b);
    return found;
}

// The backends r_find_best_hw_accel_encoder tries for H.264 in this build, in its order, with their device types.
vector<pair<r_hw_accel, AVHWDeviceType>> h264_encoder_probe_order()
{
#if defined(IS_WINDOWS)
    const pair<r_hw_accel, AVHWDeviceType> order[] = {{r_hw_accel::cuda, AV_HWDEVICE_TYPE_CUDA},
        {r_hw_accel::qsv, AV_HWDEVICE_TYPE_QSV}};
#elif defined(IS_MACOS)
    const pair<r_hw_accel, AVHWDeviceType> order[] = {{r_hw_accel::videotoolbox, AV_HWDEVICE_TYPE_VIDEOTOOLBOX}};
#else
    const pair<r_hw_accel, AVHWDeviceType> order[] = {{r_hw_accel::cuda, AV_HWDEVICE_TYPE_CUDA}};
#endif
    vector<pair<r_hw_accel, AVHWDeviceType>> found;
    for(auto& b : order)
    {
        const char* name = r_hw_accel_encoder_name(b.first, AV_CODEC_ID_H264);
        if(name && avcodec_find_encoder_by_name(name))
            found.push_back(b);
    }
    return found;
}

// The first backend's GPU short of memory; every other backend's device is made (a stand-in the probe only frees).
AVHWDeviceType g_busy_type = AV_HWDEVICE_TYPE_NONE;
int device_create_first_busy(AVBufferRef** ctx, AVHWDeviceType type)
{
    if(type == g_busy_type)
        return failing_device_create(ctx, type);
    *ctx = av_buffer_alloc(1);
    return *ctx ? 0 : AVERROR(ENOMEM);
}
}

void test_r_codec::test_which_device_failures_are_temporary()
{
    // Short of memory, or the devices taken by another process: may work a moment later.
    RTF_ASSERT(r_hw_device_failure_is_temporary(AVERROR_EXTERNAL,
        "cuCtxCreate(&hwctx->cuda_ctx, desired_flags, hwctx->internal->cuda_device) failed -> CUDA_ERROR_OUT_OF_MEMORY: out of memory\n"));
    RTF_ASSERT(r_hw_device_failure_is_temporary(AVERROR_EXTERNAL, "cuInit(0) failed -> CUDA_ERROR_DEVICE_UNAVAILABLE: CUDA-capable device(s) is/are busy or unavailable\n"));
    RTF_ASSERT(r_hw_device_failure_is_temporary(AVERROR(ENOMEM), ""));

    // No driver, no device, or no reason given: taken to last.
    RTF_ASSERT(!r_hw_device_failure_is_temporary(AVERROR_UNKNOWN, "Cannot load libcuda.so.1\n"));
    RTF_ASSERT(!r_hw_device_failure_is_temporary(AVERROR_EXTERNAL, "cuInit(0) failed -> CUDA_ERROR_NO_DEVICE: no CUDA-capable device is detected\n"));
    RTF_ASSERT(!r_hw_device_failure_is_temporary(AVERROR_EXTERNAL, ""));
}

void test_r_codec::test_a_gpu_short_of_memory_at_the_first_probe_is_tried_again()
{
    // The very first probe finds the GPU short of memory: the backend is the answer all the same, and a decoder made
    // with it decodes in software and tries the device again at its key frames. A backend missing for good (no
    // driver) is passed over, as before. No hardware needed: every device creation fails.
    if(any_h264_hw_accel() == r_hw_accel::none)
        RTF_SKIP("no hardware decoder in this build");

    r_hw_accel_probe_forget();
    r_hw_device_create_override(failing_device_create);   // CUDA's out-of-memory words
    auto short_of_memory = r_find_best_hw_accel(AV_CODEC_ID_H264);

    // A decoder made with that answer, the GPU still short, a picture a second on a fake clock: software, and the
    // device tried again at the key frames at 5 s and 15 s.
    vector<uint8_t> extradata;
    auto packets = grey_gop5_stream(20, extradata);
    g_fake_now_ms = 0;
    g_free_at_ms = INT64_MAX;
    g_tried_at_ms.clear();
    r_hw_device_create_override(device_create_freed_later);
    r_video_decoder_hw_retry_clock_override(fake_now_ms);
    bool software = false;
    try
    {
        r_video_decoder dec(AV_CODEC_ID_H264, short_of_memory);
        dec.set_extradata(extradata);
        for(size_t i = 0; i < packets.size(); ++i)
        {
            g_fake_now_ms = (int64_t)i * 1000;
            dec.attach_buffer(packets[i].data(), packets[i].size());
            dec.decode();
        }
        software = dec.hw_accel() == r_hw_accel::none;
    }
    catch(...) {}
    r_video_decoder_hw_retry_clock_override(nullptr);

    // No driver at the very first probe: passed over, and every backend fails the same way.
    r_hw_accel_probe_forget();
    r_hw_device_create_override(missing_device_create);
    auto missing = r_find_best_hw_accel(AV_CODEC_ID_H264);
    r_hw_device_create_override(nullptr);
    r_hw_accel_probe_forget();

    RTF_ASSERT(short_of_memory != r_hw_accel::none);
    RTF_ASSERT(short_of_memory == h264_probe_order().front().first);
    RTF_ASSERT(software);
    RTF_ASSERT(g_tried_at_ms == (vector<int64_t>{0, 5000, 15000}));
    RTF_ASSERT(missing == r_hw_accel::none);
}

void test_r_codec::test_a_backend_that_works_comes_before_a_busy_gpu()
{
    // The first backend's GPU is short of memory at the probe, and a later backend works: the one that works is the
    // answer, as hardware decoding now beats software while waiting for the first. No hardware needed.
    auto order = h264_probe_order();
    if(order.size() < 2)
        RTF_SKIP("fewer than two hardware backends can decode H.264 in this build");

    r_hw_accel_probe_forget();
    g_busy_type = order[0].second;
    r_hw_device_create_override(device_create_first_busy);
    auto chosen = r_find_best_hw_accel(AV_CODEC_ID_H264);
    r_hw_device_create_override(nullptr);
    r_hw_accel_probe_forget();

    RTF_ASSERT(chosen == order[1].first);
}

namespace
{
// CUDA as the test sets it, every other backend's device made (a stand-in the probe only frees), and what was made.
enum class cuda_is { busy, working, gone };
atomic<cuda_is> g_cuda {cuda_is::busy};
mutex g_made_lok;
vector<AVHWDeviceType> g_made;
AVHWDeviceType g_busy_too = AV_HWDEVICE_TYPE_NONE;
int device_create_noted(AVBufferRef** ctx, AVHWDeviceType type)
{
    {
        lock_guard<mutex> g(g_made_lok);
        g_made.push_back(type);
    }
    if(type == AV_HWDEVICE_TYPE_CUDA && g_cuda == cuda_is::gone)
        return missing_device_create(ctx, type);
    if((type == AV_HWDEVICE_TYPE_CUDA && g_cuda == cuda_is::busy) || type == g_busy_too)
        return failing_device_create(ctx, type);
    *ctx = av_buffer_alloc(1);
    return *ctx ? 0 : AVERROR(ENOMEM);
}

vector<AVHWDeviceType> take_made()
{
    lock_guard<mutex> g(g_made_lok);
    return exchange(g_made, {});
}

// CUDA busy as the process starts, on a clock the test moves, and all of it put back at the end.
struct busy_cuda
{
    explicit busy_cuda(int (*create)(AVBufferRef**, AVHWDeviceType) = device_create_noted)
    {
        g_cuda = cuda_is::busy;
        g_busy_too = AV_HWDEVICE_TYPE_NONE;
        g_fake_now_ms = 0;
        take_made();
        r_hw_accel_probe_forget();
        r_hw_accel_probe_clock_override(fake_now_ms);
        r_hw_device_create_override(create);
    }
    ~busy_cuda()
    {
        r_hw_device_create_override(nullptr);
        r_hw_accel_probe_clock_override(nullptr);
        r_hw_accel_probe_forget();
    }
};

bool cuda_comes_before_another(const vector<pair<r_hw_accel, AVHWDeviceType>>& order)
{
    return order.size() >= 2 && order[0].first == r_hw_accel::cuda;
}

const vector<AVHWDeviceType> ONE_CUDA {AV_HWDEVICE_TYPE_CUDA};
}

void test_r_codec::test_a_busy_cuda_is_checked_again_and_used_once_it_works()
{
    // CUDA busy at the probe, so another backend is the answer: CUDA alone is tried again, 10 minutes apart at least
    // however often the answer is asked for, and is the answer from the call that finds it working. No hardware needed.
    auto order = h264_probe_order();
    if(!cuda_comes_before_another(order))
        RTF_SKIP("no CUDA with another hardware backend after it for H.264 in this build");
    const auto other = order[1].first;

    vector<string> lines;
    r_logger::set_log_callback([&](r_logger::LOG_LEVEL, const string& message) {
        if(message.find("works now") != string::npos)
            lines.push_back(message);
    });
    struct log_back { ~log_back() { r_logger::clear_log_callback(); } } log_back_at_the_end;
    busy_cuda gpu;
    auto asked = [&](int times) {
        set<r_hw_accel> answers;
        for(int i = 0; i < times; ++i)
            answers.insert(r_find_best_hw_accel(AV_CODEC_ID_H264));
        return answers;
    };
    const set<r_hw_accel> the_other {other}, cuda {r_hw_accel::cuda};

    RTF_ASSERT(asked(1) == the_other);
    r_video_decoder running(AV_CODEC_ID_H264, other);
    RTF_ASSERT(running.hw_accel() == other);
    take_made();

    g_fake_now_ms = R_CUDA_RECHECK_MS - 1;
    RTF_ASSERT(asked(100) == the_other);
    RTF_ASSERT(take_made().empty());

    // Due, and still busy: one try, and the next one 10 minutes on.
    g_fake_now_ms = R_CUDA_RECHECK_MS;
    RTF_ASSERT(asked(100) == the_other);
    RTF_ASSERT(take_made() == ONE_CUDA);

    // Free: not noticed before the next check is due, then used at once, and never tried again.
    g_cuda = cuda_is::working;
    g_fake_now_ms = 2 * R_CUDA_RECHECK_MS - 1;
    RTF_ASSERT(asked(100) == the_other);
    RTF_ASSERT(take_made().empty());
    g_fake_now_ms = 2 * R_CUDA_RECHECK_MS;
    RTF_ASSERT(asked(100) == cuda);
    RTF_ASSERT(take_made() == ONE_CUDA);
    RTF_ASSERT(lines.size() == 1);
    g_fake_now_ms = 100 * R_CUDA_RECHECK_MS;
    RTF_ASSERT(asked(100) == cuda);
    RTF_ASSERT(take_made().empty());

    // The decoder that was running stays where it was.
    RTF_ASSERT(running.hw_accel() == other);
}

void test_r_codec::test_a_cuda_that_stays_busy_changes_nothing()
{
    // Busy all day, the answer asked for every minute: the other backend all along, a try each 10 minutes, and not a
    // line in the log for them. Then the driver goes: one more try, and no more after it. No hardware needed.
    auto order = h264_probe_order();
    if(!cuda_comes_before_another(order))
        RTF_SKIP("no CUDA with another hardware backend after it for H.264 in this build");

    busy_cuda gpu;
    RTF_ASSERT(r_find_best_hw_accel(AV_CODEC_ID_H264) == order[1].first);
    take_made();

    int lines = 0;
    r_logger::set_log_callback([&](r_logger::LOG_LEVEL, const string& message) {
        if(message.find("r_av:") != string::npos)
            ++lines;
    });
    struct log_back { ~log_back() { r_logger::clear_log_callback(); } } log_back_at_the_end;
    const int DAY = 24 * 60;
    bool same = true;
    auto a_day = [&] {
        for(int i = 0; i < DAY; ++i)
        {
            g_fake_now_ms += 60 * 1000;
            same = same && r_find_best_hw_accel(AV_CODEC_ID_H264) == order[1].first;
        }
    };
    a_day();
    RTF_ASSERT(same);
    RTF_ASSERT(take_made() == vector<AVHWDeviceType>(DAY / 10, AV_HWDEVICE_TYPE_CUDA));
    RTF_ASSERT(lines == 0);

    g_cuda = cuda_is::gone;
    a_day();
    RTF_ASSERT(same);
    RTF_ASSERT(take_made() == ONE_CUDA);
    RTF_ASSERT(lines == 1);
}

void test_r_codec::test_only_a_busy_cuda_is_checked_again()
{
    // Making and freeing Intel and D3D11 devices over and over has crashed a driver, so nothing is tried again for a
    // CUDA that wasn't there, whether the backend after it works or is itself busy. No hardware needed.
    auto order = h264_probe_order();
    if(!cuda_comes_before_another(order))
        RTF_SKIP("no CUDA with another hardware backend after it for H.264 in this build");

    for(auto busy_too : {AV_HWDEVICE_TYPE_NONE, order[1].second})
    {
        busy_cuda gpu;
        g_cuda = cuda_is::gone;
        g_busy_too = busy_too;
        const auto answer = r_find_best_hw_accel(AV_CODEC_ID_H264);
        take_made();
        g_cuda = cuda_is::working;
        g_busy_too = AV_HWDEVICE_TYPE_NONE;
        g_fake_now_ms = 100 * R_CUDA_RECHECK_MS;
        RTF_ASSERT(answer == order[1].first);
        RTF_ASSERT(r_find_best_hw_accel(AV_CODEC_ID_H264) == answer);
        RTF_ASSERT(take_made().empty());
    }
}

void test_r_codec::test_one_check_of_a_busy_cuda_is_for_every_codec()
{
    // H.264 and H.265 decoding, and encoding where another encoder comes after CUDA's, all passed it over: one check,
    // and all of them use it. No hardware needed.
    auto order = h264_probe_order();
    if(!cuda_comes_before_another(order))
        RTF_SKIP("no CUDA with another hardware backend after it for H.264 in this build");
    const bool encoders = cuda_comes_before_another(h264_encoder_probe_order());

    busy_cuda gpu;
    RTF_ASSERT(r_find_best_hw_accel(AV_CODEC_ID_H264) != r_hw_accel::cuda);
    RTF_ASSERT(r_find_best_hw_accel(AV_CODEC_ID_HEVC) != r_hw_accel::cuda);
    RTF_ASSERT((r_find_best_hw_accel_encoder(AV_CODEC_ID_H264) != r_hw_accel::cuda) == encoders);
    take_made();

    g_cuda = cuda_is::working;
    g_fake_now_ms = R_CUDA_RECHECK_MS;
    // From the encoder's side where it has something to check.
    if(encoders)
        RTF_ASSERT(r_find_best_hw_accel_encoder(AV_CODEC_ID_H264) == r_hw_accel::cuda);
    RTF_ASSERT(r_find_best_hw_accel(AV_CODEC_ID_HEVC) == r_hw_accel::cuda);
    RTF_ASSERT(r_find_best_hw_accel(AV_CODEC_ID_H264) == r_hw_accel::cuda);
    RTF_ASSERT(r_find_best_hw_accel_encoder(AV_CODEC_ID_H264) == r_hw_accel::cuda);
    RTF_ASSERT(take_made() == ONE_CUDA);
}

namespace
{
// CUDA's device takes until the test says so to be made, once g_hold_cuda is set.
atomic<bool> g_hold_cuda {false}, g_cuda_held {false};
int device_create_held(AVBufferRef** ctx, AVHWDeviceType type)
{
    if(type == AV_HWDEVICE_TYPE_CUDA && g_hold_cuda)
    {
        g_cuda_held = true;
        while(g_hold_cuda)
            this_thread::sleep_for(milliseconds(1));
    }
    return device_create_noted(ctx, type);
}
}

void test_r_codec::test_nobody_waits_for_a_check_of_a_busy_cuda()
{
    // While one caller checks CUDA, others get the answer there is, at once, and start no check of their own; the one
    // that checked gets CUDA. No hardware needed.
    auto order = h264_probe_order();
    if(!cuda_comes_before_another(order))
        RTF_SKIP("no CUDA with another hardware backend after it for H.264 in this build");

    g_hold_cuda = false;
    g_cuda_held = false;
    busy_cuda gpu(device_create_held);
    RTF_ASSERT(r_find_best_hw_accel(AV_CODEC_ID_H264) == order[1].first);
    take_made();

    g_cuda = cuda_is::working;
    g_fake_now_ms = R_CUDA_RECHECK_MS;
    g_hold_cuda = true;
    auto checking = async(launch::async, [] { return r_find_best_hw_accel(AV_CODEC_ID_H264); });
    const auto deadline = steady_clock::now() + seconds(10);
    while(!g_cuda_held && steady_clock::now() < deadline)
        this_thread::sleep_for(milliseconds(1));
    auto other = async(launch::async, [] { return r_find_best_hw_accel(AV_CODEC_ID_H264); });
    const bool at_once = other.wait_for(seconds(10)) == future_status::ready;
    g_hold_cuda = false;
    const auto others_answer = other.get(), checkers_answer = checking.get();

    RTF_ASSERT(g_cuda_held);
    RTF_ASSERT(at_once);
    RTF_ASSERT(others_answer == order[1].first);
    RTF_ASSERT(checkers_answer == r_hw_accel::cuda);
    RTF_ASSERT(r_find_best_hw_accel(AV_CODEC_ID_H264) == r_hw_accel::cuda);
    RTF_ASSERT(take_made() == ONE_CUDA);
}

void test_r_codec::test_hw_accel_without_a_decoder_decodes_in_software()
{
    // Asked for a backend this build's H.264 decoder doesn't have: software too, where it used to throw.
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_H264);
    auto has = [&](AVHWDeviceType type) {
        for(int i = 0; auto c = avcodec_get_hw_config(codec, i); ++i)
            if((c->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && c->device_type == type)
                return true;
        return false;
    };
    const pair<r_hw_accel, AVHWDeviceType> backends[] = {
        {r_hw_accel::cuda, AV_HWDEVICE_TYPE_CUDA}, {r_hw_accel::qsv, AV_HWDEVICE_TYPE_QSV},
        {r_hw_accel::d3d11va, AV_HWDEVICE_TYPE_D3D11VA}, {r_hw_accel::vaapi, AV_HWDEVICE_TYPE_VAAPI},
        {r_hw_accel::videotoolbox, AV_HWDEVICE_TYPE_VIDEOTOOLBOX}};
    r_hw_accel missing = r_hw_accel::none;
    for(auto& [accel, type] : backends)
        if(!has(type))
        {
            missing = accel;
            break;
        }
    if(missing == r_hw_accel::none)
        RTF_SKIP("this build has every hardware backend");

    bool decoded = false;
    try
    {
        r_video_decoder dec(AV_CODEC_ID_H264, missing);
        decoded = decodes_grey(dec);
    }
    catch(...) {}
    RTF_ASSERT(decoded);
}

void test_r_codec::test_hw_decode_failure_is_remembered()
{
    // A decoder whose hardware turned out unable to decode its stream's format: that
    // format is remembered, saying so once, and only that format. VP9, which no other
    // test decodes, so the H.264 tests see the hardware as before.
    auto before = r_find_best_hw_accel(AV_CODEC_ID_VP9);
    vector<string> warnings;
    r_logger::set_log_callback([&](r_logger::LOG_LEVEL, const string& message) {
        if(message.find("decode in software from now on") != string::npos)
            warnings.push_back(message);
    });
    r_hw_accel_format_failed(AV_PIX_FMT_QSV, AV_CODEC_ID_VP9, AV_PROFILE_VP9_2, AV_PIX_FMT_YUV420P10LE);
    r_hw_accel_format_failed(AV_PIX_FMT_QSV, AV_CODEC_ID_VP9, AV_PROFILE_VP9_2, AV_PIX_FMT_YUV420P10LE);
    r_logger::clear_log_callback();

    RTF_ASSERT(warnings.size() == 1);
    RTF_ASSERT(r_hw_accel_format_failed_before(AV_PIX_FMT_QSV, AV_CODEC_ID_VP9, AV_PROFILE_VP9_2, AV_PIX_FMT_YUV420P10LE));
    // Another profile or pixel format of the codec, and the codec itself, keep the hardware.
    RTF_ASSERT(!r_hw_accel_format_failed_before(AV_PIX_FMT_QSV, AV_CODEC_ID_VP9, AV_PROFILE_VP9_0, AV_PIX_FMT_YUV420P));
    RTF_ASSERT(!r_hw_accel_format_failed_before(AV_PIX_FMT_QSV, AV_CODEC_ID_VP9, AV_PROFILE_VP9_2, AV_PIX_FMT_YUV420P));
    RTF_ASSERT(r_find_best_hw_accel(AV_CODEC_ID_VP9) == before);
    // And so does another backend: a stream one GPU can't decode goes to CUDA once that works (R_CUDA_RECHECK_MS).
    RTF_ASSERT(!r_hw_accel_format_failed_before(AV_PIX_FMT_CUDA, AV_CODEC_ID_VP9, AV_PROFILE_VP9_2, AV_PIX_FMT_YUV420P10LE));
}

namespace
{
// A grey H.264 stream in 4:2:2 (High 4:2:2), which hardware decoders often lack; empty if this build can't encode it.
vector<vector<uint8_t>> grey_422_stream(vector<uint8_t>& extradata)
{
    vector<vector<uint8_t>> packets;
    try
    {
        r_video_encoder enc(AV_CODEC_ID_H264, 500000, GREY_W, GREY_H, AVRational{15, 1}, AV_PIX_FMT_YUV422P, 0, 15,
                            AV_PROFILE_H264_HIGH_422, 41, "veryfast", "zerolatency");
        vector<uint8_t> picture(GREY_W * GREY_H * 2, 128);
        for(int i = 0; i < 10; ++i)
        {
            enc.attach_buffer(picture.data(), picture.size(), i);
            while(enc.encode() == R_CODEC_STATE_HAS_OUTPUT)
            {
                auto pi = enc.get();
                packets.emplace_back(pi.data, pi.data + pi.size);
            }
        }
        extradata = enc.get_extradata();
    }
    catch(...)
    {
        packets.clear();
    }
    return packets;
}

bool decodes_grey_packets(r_video_decoder& dec, const vector<vector<uint8_t>>& packets, const vector<uint8_t>& extradata)
{
    dec.set_extradata(extradata);
    for(auto& p : packets)
    {
        dec.attach_buffer(p.data(), p.size());
        auto st = dec.decode();
        if(st == R_CODEC_STATE_HAS_OUTPUT || st == R_CODEC_STATE_AGAIN_HAS_OUTPUT)
        {
            auto out = dec.get(AV_PIX_FMT_YUV420P, GREY_W, GREY_H, 1);
            if(!out || out->size() < (size_t)GREY_W * GREY_H)
                return false;
            for(size_t i = 0; i < (size_t)GREY_W * GREY_H; ++i)
                if(abs((int)(*out)[i] - 128) > 4)
                    return false;
            return true;
        }
    }
    return false;
}
}

void test_r_codec::test_hw_failure_on_one_format_keeps_others_in_hardware()
{
    // One camera whose stream the hardware can't decode (4:2:2 here) decodes in software, and the
    // others, in a format it can, keep the hardware.
    auto accel = r_find_best_hw_accel(AV_CODEC_ID_H264);
    if(accel == r_hw_accel::none)
        RTF_SKIP("no hardware decoder on this machine");
    vector<uint8_t> extradata;
    auto packets = grey_422_stream(extradata);
    if(packets.empty())
        RTF_SKIP("this build can't make a 4:2:2 stream");
    AVPixelFormat hw_pix_fmt = AV_PIX_FMT_NONE;
    for(auto& b : h264_probe_order())
        if(b.first == accel)
            hw_pix_fmt = r_hw_accel_get_pix_fmt(avcodec_find_decoder(AV_CODEC_ID_H264), b.second);
    RTF_ASSERT(hw_pix_fmt != AV_PIX_FMT_NONE);

    {
        r_video_decoder dec(AV_CODEC_ID_H264, accel);
        RTF_ASSERT(decodes_grey_packets(dec, packets, extradata));
    }
    if(!r_hw_accel_format_failed_before(hw_pix_fmt, AV_CODEC_ID_H264, AV_PROFILE_H264_HIGH_422, AV_PIX_FMT_YUV422P))
        RTF_SKIP("this machine's hardware decodes 4:2:2 too, so nothing failed");

    // The 4:2:0 cameras: still hardware, and still decoding.
    RTF_ASSERT(r_find_best_hw_accel(AV_CODEC_ID_H264) == accel);
    RTF_ASSERT(!r_hw_accel_format_failed_before(hw_pix_fmt, AV_CODEC_ID_H264, AV_PROFILE_H264_MAIN, AV_PIX_FMT_YUV420P));
    r_video_decoder main_stream(AV_CODEC_ID_H264, accel);
    RTF_ASSERT(decodes_grey(main_stream));
    RTF_ASSERT(!r_hw_accel_format_failed_before(hw_pix_fmt, AV_CODEC_ID_H264, AV_PROFILE_H264_MAIN, AV_PIX_FMT_YUV420P));

    // A second 4:2:2 stream: software from the start, and decoding.
    r_video_decoder again(AV_CODEC_ID_H264, accel);
    RTF_ASSERT(decodes_grey_packets(again, packets, extradata));
}

namespace
{
// An encoder that won't open when it is a hardware one, as h264_nvenc does with no session left: FFmpeg's own line,
// then the generic code. Software encoders open as they do.
bool is_hw_encoder(const AVCodec* codec)
{
    string n = codec->name;
    for(auto suffix : {"_nvenc", "_qsv", "_vaapi", "_videotoolbox"})
        if(n.size() > strlen(suffix) && n.compare(n.size() - strlen(suffix), string::npos, suffix) == 0)
            return true;
    return false;
}

int hw_encoder_without_a_session(AVCodecContext* context, const AVCodec* codec, AVDictionary** opts)
{
    if(!is_hw_encoder(codec))
        return avcodec_open2(context, codec, opts);
    av_log(nullptr, AV_LOG_ERROR, "OpenEncodeSessionEx failed: out of memory (10): (no details)\n");
    return AVERROR_EXTERNAL;
}

int no_encoder_opens(AVCodecContext*, const AVCodec*, AVDictionary**)
{
    return AVERROR_EXTERNAL;
}

// Whether an encoder made with `accel` puts out a stream the decoder reads back as the grey picture.
bool encodes_grey(r_video_encoder& enc)
{
    vector<uint8_t> picture(GREY_W * GREY_H * 3 / 2, 128);
    vector<vector<uint8_t>> packets;
    for(int i = 0; i < 10; ++i)
    {
        enc.attach_buffer(picture.data(), picture.size(), i);
        while(enc.encode() == R_CODEC_STATE_HAS_OUTPUT)
        {
            auto pi = enc.get();
            packets.emplace_back(pi.data, pi.data + pi.size);
        }
    }
    if(packets.empty())
        return false;
    r_video_decoder dec(AV_CODEC_ID_H264);
    dec.set_extradata(enc.get_extradata());
    for(auto& p : packets)
    {
        dec.attach_buffer(p.data(), p.size());
        auto st = dec.decode();
        if(st == R_CODEC_STATE_HAS_OUTPUT || st == R_CODEC_STATE_AGAIN_HAS_OUTPUT)
            return dec.get(AV_PIX_FMT_YUV420P, GREY_W, GREY_H, 1) != nullptr;
    }
    return false;
}

r_video_encoder make_encoder(r_hw_accel accel)
{
    return r_video_encoder(AV_CODEC_ID_H264, 500000, GREY_W, GREY_H, AVRational{15, 1}, AV_PIX_FMT_YUV420P, 0, 15,
                           AV_PROFILE_H264_MAIN, 41, "veryfast", "zerolatency", accel);
}
}

void test_r_codec::test_hw_encoder_open_failure_encodes_in_software()
{
    // The backend found for encoding refusing to open (no session left, a driver reset): the encoder encodes in
    // software, with one warning saying why in FFmpeg's own words, instead of throwing and failing the export.
    auto accel = r_find_best_hw_accel_encoder(AV_CODEC_ID_H264);
    if(accel == r_hw_accel::none)
        RTF_SKIP("no hardware encoder on this machine to fail");

    vector<string> warnings;
    r_logger::set_log_callback([&](r_logger::LOG_LEVEL, const string& message) {
        if(message.find("encoding in software") != string::npos)
            warnings.push_back(message);
    });
    r_hw_encoder_open_override(hw_encoder_without_a_session);
    bool encoded = false, in_software = false;
    try
    {
        auto enc = make_encoder(accel);
        in_software = enc.hw_accel() == r_hw_accel::none && !is_hw_encoder(avcodec_find_encoder_by_name(enc.name()));
        encoded = encodes_grey(enc);
    }
    catch(...) {}
    r_hw_encoder_open_override(nullptr);
    r_logger::clear_log_callback();

    RTF_ASSERT(encoded);
    RTF_ASSERT(in_software);
    RTF_ASSERT(warnings.size() == 1);
    RTF_ASSERT(warnings[0].find("Generic error in an external library") != string::npos);
    RTF_ASSERT(warnings[0].find("OpenEncodeSessionEx failed: out of memory (10): (no details)") != string::npos);

    // The hardware again, as before.
    auto hw = make_encoder(accel);
    RTF_ASSERT(hw.hw_accel() == accel);
    RTF_ASSERT(is_hw_encoder(avcodec_find_encoder_by_name(hw.name())));
}

namespace
{
// Only one backend's device can be made (a stand-in the probe only frees); the others aren't there.
AVHWDeviceType g_only_type = AV_HWDEVICE_TYPE_NONE;
int device_create_only_one(AVBufferRef** ctx, AVHWDeviceType type)
{
    if(type != g_only_type)
        return missing_device_create(ctx, type);
    *ctx = av_buffer_alloc(1);
    return *ctx ? 0 : AVERROR(ENOMEM);
}
}

void test_r_codec::test_every_encoder_the_probe_finds_takes_our_frames()
{
    // A backend whose device can be made but whose encoder refuses the frames r_video_encoder gives it (h264_vaapi
    // takes only frames on its own device) never opens: found, it means software for the life of the process. So
    // each backend in turn is the only one there, and an encoder made with the answer mustn't be refused for its
    // pixel format. FFmpeg checks that before it needs the hardware, so none is needed here.
    vector<string> refused;
    r_logger::set_log_callback([&](r_logger::LOG_LEVEL, const string& message) {
        if(message.find("Specified pixel format") != string::npos)
            refused.push_back(message);
    });
    vector<r_hw_accel> found;
    for(auto type : {AV_HWDEVICE_TYPE_CUDA, AV_HWDEVICE_TYPE_VAAPI, AV_HWDEVICE_TYPE_QSV, AV_HWDEVICE_TYPE_D3D11VA,
                     AV_HWDEVICE_TYPE_VIDEOTOOLBOX})
    {
        r_hw_accel_probe_forget();
        g_only_type = type;
        r_hw_device_create_override(device_create_only_one);
        auto accel = r_find_best_hw_accel_encoder(AV_CODEC_ID_H264);
        r_hw_device_create_override(nullptr);
        if(accel == r_hw_accel::none)
            continue;
        found.push_back(accel);
        try { auto enc = make_encoder(accel); } catch(...) {}
    }
    r_hw_accel_probe_forget();
    r_logger::clear_log_callback();

    vector<r_hw_accel> expected;
    for(auto& b : h264_encoder_probe_order())
        expected.push_back(b.first);
    RTF_ASSERT(refused.empty());
    RTF_ASSERT(found == expected);
}

void test_r_codec::test_a_gpu_short_of_memory_at_the_first_encoder_probe_is_tried_again()
{
    // The very first encoder probe finds the GPU short of memory: the backend is the answer all the same, with a line
    // in the log for each device that couldn't be made, and an encoder made with it while the GPU is still short
    // encodes in software (each new encoder tries the hardware). A backend missing for good (no driver) is passed
    // over, as before. No hardware needed: every device creation fails.
    auto order = h264_encoder_probe_order();
    if(order.empty())
        RTF_SKIP("no hardware encoder in this build");

    vector<string> lines;
    r_logger::set_log_callback([&](r_logger::LOG_LEVEL, const string& message) {
        if(message.find("encode for codec") != string::npos || message.find("hardware encoder for codec") != string::npos)
            lines.push_back(message);
    });
    r_hw_accel_probe_forget();
    r_hw_device_create_override(failing_device_create);   // CUDA's out-of-memory words
    auto short_of_memory = r_find_best_hw_accel_encoder(AV_CODEC_ID_H264);
    r_hw_device_create_override(nullptr);
    auto busy_lines = lines;

    // An encoder made with that answer, the GPU still short, so the hardware encoder won't open: software.
    r_hw_encoder_open_override(hw_encoder_without_a_session);
    bool encoded = false, in_software = false;
    try
    {
        auto enc = make_encoder(short_of_memory);
        in_software = enc.hw_accel() == r_hw_accel::none && !is_hw_encoder(avcodec_find_encoder_by_name(enc.name()));
        encoded = encodes_grey(enc);
    }
    catch(...) {}
    r_hw_encoder_open_override(nullptr);

    // No driver at the very first probe: passed over, every backend the same way.
    lines.clear();
    r_hw_accel_probe_forget();
    r_hw_device_create_override(missing_device_create);
    auto missing = r_find_best_hw_accel_encoder(AV_CODEC_ID_H264);
    r_hw_device_create_override(nullptr);
    r_hw_accel_probe_forget();
    r_logger::clear_log_callback();
    auto missing_lines = lines;

    RTF_ASSERT(short_of_memory == order.front().first);
    RTF_ASSERT(encoded);
    RTF_ASSERT(in_software);
    RTF_ASSERT(missing == r_hw_accel::none);

    // A line per backend saying why, then the busy one chosen; with no driver, a line per backend.
    RTF_ASSERT(busy_lines.size() == order.size() + 1);
    for(size_t i = 0; i < order.size(); ++i)
    {
        RTF_ASSERT(busy_lines[i].find("couldn't make its device just now") != string::npos);
        RTF_ASSERT(busy_lines[i].find("CUDA_ERROR_OUT_OF_MEMORY") != string::npos);
    }
    RTF_ASSERT(busy_lines.back().find("though its device couldn't be made just now") != string::npos);
    RTF_ASSERT(missing_lines.size() == order.size());
    for(auto& l : missing_lines)
    {
        RTF_ASSERT(l.find("unavailable") != string::npos);
        RTF_ASSERT(l.find("Cannot load libcuda.so.1") != string::npos);
    }
}

void test_r_codec::test_an_encoder_that_works_comes_before_a_busy_gpu()
{
    // The first encoder backend's GPU is short of memory at the probe, and a later backend works: the one that works
    // is the answer. No hardware needed.
    auto order = h264_encoder_probe_order();
    if(order.size() < 2)
        RTF_SKIP("fewer than two hardware encoders for H.264 in this build");

    r_hw_accel_probe_forget();
    g_busy_type = order[0].second;
    r_hw_device_create_override(device_create_first_busy);
    auto chosen = r_find_best_hw_accel_encoder(AV_CODEC_ID_H264);
    r_hw_device_create_override(nullptr);
    r_hw_accel_probe_forget();

    RTF_ASSERT(chosen == order[1].first);
}

void test_r_codec::test_hw_encoder_missing_encodes_in_software()
{
    // Asked for a backend whose H.264 encoder this build doesn't have: software too, where it used to throw.
    r_hw_accel missing = r_hw_accel::none;
    for(auto accel : {r_hw_accel::cuda, r_hw_accel::qsv, r_hw_accel::vaapi, r_hw_accel::videotoolbox})
        if(!avcodec_find_encoder_by_name(r_hw_accel_encoder_name(accel, AV_CODEC_ID_H264)))
        {
            missing = accel;
            break;
        }
    if(missing == r_hw_accel::none)
        RTF_SKIP("this build has every hardware backend");

    bool encoded = false;
    try
    {
        auto enc = make_encoder(missing);
        encoded = enc.hw_accel() == r_hw_accel::none && encodes_grey(enc);
    }
    catch(...) {}
    RTF_ASSERT(encoded);
}

void test_r_codec::test_software_encoder_failure_still_throws()
{
    // Nothing to fall back to: the error is the caller's, saying which encoder, rather than a retry that loops.
    r_hw_encoder_open_override(no_encoder_opens);
    string what;
    try
    {
        auto enc = make_encoder(r_hw_accel::none);
    }
    catch(const std::exception& ex)
    {
        what = ex.what();
    }
    r_hw_encoder_open_override(nullptr);
    RTF_ASSERT(what.find("Failed to open codec") != string::npos);
    RTF_ASSERT(what.find("Generic error in an external library") != string::npos);
}

namespace
{
// Three seconds of grey H.264 with a key frame every 10 frames, so a decoder that starts again part way has one to
// start from.
vector<vector<uint8_t>> grey_gop10_stream(vector<uint8_t>& extradata, uint16_t gop = 10)
{
    r_video_encoder enc(AV_CODEC_ID_H264, 500000, GREY_W, GREY_H, AVRational{10, 1}, AV_PIX_FMT_YUV420P, 0, gop,
                        AV_PROFILE_H264_MAIN, 41, "veryfast", "zerolatency");
    vector<uint8_t> picture(GREY_W * GREY_H * 3 / 2, 128);
    vector<vector<uint8_t>> packets;
    for(int i = 0; i < 30; ++i)
    {
        enc.attach_buffer(picture.data(), picture.size(), i);
        while(enc.encode() == R_CODEC_STATE_HAS_OUTPUT)
        {
            auto pi = enc.get();
            packets.emplace_back(pi.data, pi.data + pi.size);
        }
    }
    extradata = enc.get_extradata();
    return packets;
}

// The grey pictures a decoder gives for the packets.
int grey_pictures(r_video_decoder& dec, const vector<vector<uint8_t>>& packets, const vector<uint8_t>& extradata)
{
    dec.set_extradata(extradata);
    int grey = 0;
    for(auto& p : packets)
    {
        dec.attach_buffer(p.data(), p.size());
        auto st = dec.decode();
        if(st == R_CODEC_STATE_HAS_OUTPUT || st == R_CODEC_STATE_AGAIN_HAS_OUTPUT)
        {
            auto out = dec.get(AV_PIX_FMT_YUV420P, GREY_W, GREY_H, 1);
            bool is_grey = out && out->size() >= (size_t)GREY_W * GREY_H;
            for(size_t i = 0; is_grey && i < (size_t)GREY_W * GREY_H; ++i)
                is_grey = abs((int)(*out)[i] - 128) <= 4;
            if(is_grey)
                ++grey;
        }
    }
    return grey;
}

// A GPU that faulted: every send to a hardware context fails as CUDA's dead context does. Software sends go through.
int dead_gpu_send(AVCodecContext* ctx, const AVPacket* pkt)
{
    if(ctx->hw_device_ctx)
        return AVERROR_EXTERNAL;
    return avcodec_send_packet(ctx, pkt);
}

int every_send_fails(AVCodecContext*, const AVPacket*)
{
    return AVERROR_EXTERNAL;
}

// Every hardware send refuses the packet as bad data: the stream's fault, not the device's.
int hw_invalid_data_send(AVCodecContext* ctx, const AVPacket* pkt)
{
    if(ctx->hw_device_ctx)
        return AVERROR_INVALIDDATA;
    return avcodec_send_packet(ctx, pkt);
}

// The first g_fail_sends sends fail as bad data, then they work: a decoder waiting for a key frame.
int g_fail_sends = 0;
bool g_pause_before_first_success = false;
int fail_first_sends(AVCodecContext* ctx, const AVPacket* pkt)
{
    if(g_fail_sends > 0)
    {
        --g_fail_sends;
        return AVERROR_INVALIDDATA;
    }
    if(g_pause_before_first_success)
    {
        // The quiet that ends a burst.
        g_pause_before_first_success = false;
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
    }
    return avcodec_send_packet(ctx, pkt);
}

int g_send_calls = 0;
// Every other send is refused as bad data, the rest are accepted.
int every_other_send_fails(AVCodecContext* ctx, const AVPacket* pkt)
{
    if(++g_send_calls % 2 == 1)
        return AVERROR_INVALIDDATA;
    return avcodec_send_packet(ctx, pkt);
}

int g_sends = 0;
// Every other hardware send fails: never R_HW_DECODE_FAILURES_TO_FALL_BACK in a row.
int flaky_gpu_send(AVCodecContext* ctx, const AVPacket* pkt)
{
    if(ctx->hw_device_ctx && (g_sends++ % 2) == 0)
        return AVERROR_EXTERNAL;
    return avcodec_send_packet(ctx, pkt);
}

struct log_count
{
    int fallbacks {0};
    int send_failures {0};
    log_count()
    {
        r_logger::set_log_callback([this](r_logger::LOG_LEVEL, const string& m) {
            if(m.find("decoding this stream in software from here") != string::npos)
                ++fallbacks;
            if(m.find("Failed to send packet") != string::npos)
                ++send_failures;
        });
    }
    ~log_count() { r_logger::clear_log_callback(); }
};
}

void test_r_codec::test_dead_hw_context_falls_back_to_software()
{
    // A long-lived hardware decoder whose GPU faulted (Windows' nvlddmkm, CUDA_ERROR_ILLEGAL_ADDRESS): every send
    // failed with "Generic error in an external library", every few seconds, for good. After
    // R_HW_DECODE_FAILURES_TO_FALL_BACK in a row it decodes the same stream in software, saying so once, and the
    // pictures come back from the next key frame.
    auto accel = r_find_best_hw_accel(AV_CODEC_ID_H264);
    if(accel == r_hw_accel::none)
        RTF_SKIP("no hardware decoder on this machine");
    vector<uint8_t> extradata;
    auto packets = grey_gop10_stream(extradata);

    int grey = 0;
    log_count logs;
    {
        r_video_decoder dec(AV_CODEC_ID_H264, accel);
        r_video_decoder_send_override(dead_gpu_send);
        try { grey = grey_pictures(dec, packets, extradata); } catch(...) {}
        r_video_decoder_send_override(nullptr);
    }
    RTF_ASSERT(logs.fallbacks == 1);
    // The failures in a row are one run: one line, not one per packet.
    RTF_ASSERT(logs.send_failures == 1);
    // The two key frames after the fallback, and the frames after each.
    RTF_ASSERT(grey >= 10);
}

void test_r_codec::test_software_decoder_does_not_fall_back()
{
    // Already in software: there's nothing to fall back from, however many sends fail.
    vector<uint8_t> extradata;
    auto packets = grey_gop10_stream(extradata);
    log_count logs;
    {
        r_video_decoder dec(AV_CODEC_ID_H264, r_hw_accel::none);
        r_video_decoder_send_override(every_send_fails);
        try { grey_pictures(dec, packets, extradata); } catch(...) {}
        r_video_decoder_send_override(nullptr);
    }
    RTF_ASSERT(logs.fallbacks == 0);
    RTF_ASSERT(logs.send_failures == 1);   // every packet failed: one run, one line
}

void test_r_codec::test_failure_run_logs_the_first_then_one_per_interval()
{
    using namespace std::chrono;
    r_failure_run run(seconds(10));
    auto t = steady_clock::time_point(seconds(1000));
    RTF_ASSERT(run.failed(t));                              // the first of a run
    RTF_ASSERT_EQUAL(run.count(), (uint64_t)1);
    for(int i = 0; i < 500; ++i)
        RTF_ASSERT(!run.failed(t + milliseconds(i)));       // a burst: nothing more
    RTF_ASSERT(!run.failed(t + milliseconds(9999)));
    RTF_ASSERT(run.failed(t + seconds(10)));                // an interval later: a line, with the count so far
    RTF_ASSERT_EQUAL(run.count(), (uint64_t)503);
    RTF_ASSERT(!run.failed(t + seconds(15)));
    RTF_ASSERT(!run.failed(t + milliseconds(19999)));
    RTF_ASSERT(run.failed(t + seconds(20)));
}

void test_r_codec::test_failure_run_counts_what_was_left_out()
{
    using namespace std::chrono;
    r_failure_run run(seconds(10));
    auto t = steady_clock::time_point(seconds(1000));
    uint64_t total = 99;
    RTF_ASSERT_EQUAL(run.recovered(t, &total), (uint64_t)0);   // no burst at all
    RTF_ASSERT_EQUAL(total, (uint64_t)0);
    RTF_ASSERT(run.failed(t));
    RTF_ASSERT_EQUAL(run.recovered(t + seconds(11), &total), (uint64_t)0);   // a burst of one, logged: nothing left out
    RTF_ASSERT_EQUAL(total, (uint64_t)1);
    // The next burst starts again with a line.
    RTF_ASSERT(run.failed(t + seconds(12)));
    for(int i = 0; i < 9; ++i)
        RTF_ASSERT(!run.failed(t + seconds(12) + milliseconds(1 + i)));
    // A success while failures are still coming ends nothing.
    RTF_ASSERT_EQUAL(run.recovered(t + seconds(12) + milliseconds(50), &total), (uint64_t)0);
    RTF_ASSERT_EQUAL(run.count(), (uint64_t)10);
    // Ten seconds after the last failure it is over: ten failed, the first one logged.
    RTF_ASSERT_EQUAL(run.recovered(t + seconds(23), &total), (uint64_t)9);
    RTF_ASSERT_EQUAL(total, (uint64_t)10);
    RTF_ASSERT_EQUAL(run.count(), (uint64_t)0);
    // One logged at the interval covers everything up to it.
    RTF_ASSERT(run.failed(t + seconds(100)));
    RTF_ASSERT(!run.failed(t + seconds(101)));
    RTF_ASSERT(run.failed(t + seconds(110)));
    RTF_ASSERT(!run.failed(t + seconds(111)));
    RTF_ASSERT_EQUAL(run.recovered(t + seconds(125), &total), (uint64_t)1);
    RTF_ASSERT_EQUAL(total, (uint64_t)4);
}

void test_r_codec::test_failures_with_successes_between_are_still_one_burst()
{
    // Fail, accept, fail, accept...: a success between failures must not end the burst (every failure was a line).
    using namespace std::chrono;
    r_failure_run run(seconds(10));
    auto t = steady_clock::time_point(seconds(1000));
    int logged = 0;
    uint64_t total = 0;
    for(int i = 0; i < 1000; ++i)
    {
        auto now = t + milliseconds(100 * i);   // 100 seconds of one failure then one success every 100 ms
        if(run.failed(now))
            ++logged;
        RTF_ASSERT_EQUAL(run.recovered(now + milliseconds(50), &total), (uint64_t)0);
    }
    RTF_ASSERT_EQUAL(logged, 10);   // the first, then one every ten seconds
    RTF_ASSERT_EQUAL(run.count(), (uint64_t)1000);
    // It ends ten seconds after the last failure, and says what it left out.
    RTF_ASSERT_EQUAL(run.recovered(t + milliseconds(99900) + seconds(10), &total), (uint64_t)99);   // line 10 covered 901
    RTF_ASSERT_EQUAL(total, (uint64_t)1000);
}

void test_r_codec::test_a_burst_nobody_ended_is_over_after_the_quiet()
{
    using namespace std::chrono;
    r_failure_run run(seconds(10));
    auto t = steady_clock::time_point(seconds(1000));
    RTF_ASSERT(run.failed(t));
    RTF_ASSERT(!run.failed(t + seconds(1)));
    // Nothing for a minute, no success either: the next failure is a new burst and gets its line.
    RTF_ASSERT(run.failed(t + seconds(61)));
    RTF_ASSERT_EQUAL(run.count(), (uint64_t)1);
}

namespace
{
struct log_lines
{
    int failures {0};
    int recoveries {0};
    string last_failure, last_recovery;
    log_lines()
    {
        r_logger::set_log_callback([this](r_logger::LOG_LEVEL, const string& m) {
            if(m.find("Failed to send packet") != string::npos)
            {
                ++failures;
                last_failure = m;
            }
            if(m.find("packets are accepted again") != string::npos)
            {
                ++recoveries;
                last_recovery = m;
            }
        });
    }
    ~log_lines() { r_logger::clear_log_callback(); }
};
}

void test_r_codec::test_a_run_of_send_failures_is_one_log_line()
{
    // A decoder that refuses every packet (a stream it can't decode) logged one line per packet: 12,324 in two hours.
    vector<uint8_t> extradata;
    auto packets = grey_gop10_stream(extradata);
    RTF_ASSERT(packets.size() > 20);
    log_lines logs;
    {
        r_video_decoder dec(AV_CODEC_ID_H264, r_hw_accel::none);
        r_video_decoder_send_override(every_send_fails);
        try { grey_pictures(dec, packets, extradata); } catch(...) {}
        r_video_decoder_send_override(nullptr);
    }
    RTF_ASSERT_EQUAL(logs.failures, 1);
    RTF_ASSERT(logs.last_failure.find("(1 failed in a row)") != string::npos);
    RTF_ASSERT_EQUAL(logs.recoveries, 0);   // it never recovered
}

void test_r_codec::test_send_failure_run_ends_when_sends_work_again()
{
    // The first packets fail (no key frame yet), then they are accepted after a quiet gap: the failures are one line,
    // and the end of the burst is said once, with how many were left out. The pictures after it are unchanged.
    vector<uint8_t> extradata;
    auto packets = grey_gop10_stream(extradata);
    int grey = 0;
    log_lines logs;
    r_video_decoder_failure_window_override(20);
    {
        r_video_decoder dec(AV_CODEC_ID_H264, r_hw_accel::none);
        g_fail_sends = 6;
        g_pause_before_first_success = true;
        r_video_decoder_send_override(fail_first_sends);
        try { grey = grey_pictures(dec, packets, extradata); } catch(...) {}
        r_video_decoder_send_override(nullptr);
    }
    r_video_decoder_failure_window_override(0);
    RTF_ASSERT_EQUAL(logs.failures, 1);
    RTF_ASSERT_EQUAL(logs.recoveries, 1);
    RTF_ASSERT(logs.last_recovery.find("after 6 failed in a row (5 not logged above)") != string::npos);
    RTF_ASSERT(grey > 0);
}

void test_r_codec::test_alternating_send_failures_are_not_a_line_each()
{
    // A decoder that refuses every other packet: each success used to end the run, so each failure was a line.
    vector<uint8_t> extradata;
    auto packets = grey_gop10_stream(extradata);
    log_lines logs;
    {
        r_video_decoder dec(AV_CODEC_ID_H264, r_hw_accel::none);
        g_send_calls = 0;
        r_video_decoder_send_override(every_other_send_fails);
        try { grey_pictures(dec, packets, extradata); } catch(...) {}
        r_video_decoder_send_override(nullptr);
    }
    RTF_ASSERT(g_send_calls > 10);
    RTF_ASSERT_EQUAL(logs.failures, 1);
    RTF_ASSERT_EQUAL(logs.recoveries, 0);   // the burst is still open: no ten quiet seconds yet
}

void test_r_codec::test_hw_invalid_data_does_not_fall_back()
{
    // Only a failed device (AVERROR_EXTERNAL) is fallen back from. A hardware decoder that gets bad data, packet
    // after packet, is given the stream's next packets as before: software would get the same bad data.
    auto accel = r_find_best_hw_accel(AV_CODEC_ID_H264);
    if(accel == r_hw_accel::none)
        RTF_SKIP("no hardware decoder on this machine");
    vector<uint8_t> extradata;
    auto packets = grey_gop10_stream(extradata);
    log_count logs;
    {
        r_video_decoder dec(AV_CODEC_ID_H264, accel);
        r_video_decoder_send_override(hw_invalid_data_send);
        try { grey_pictures(dec, packets, extradata); } catch(...) {}
        r_video_decoder_send_override(nullptr);
    }
    RTF_ASSERT(logs.fallbacks == 0);
    // Still the hardware at the end: every send went to it and failed, as one run.
    RTF_ASSERT(logs.send_failures == 1);
}

void test_r_codec::test_hw_failures_not_in_a_row_keep_the_hardware()
{
    // A send that fails now and then, with good ones between, isn't a dead device: the hardware stays. Every frame
    // is a key frame here, so the frame after a lost one decodes (a P frame after a lost reference fails in the
    // hardware too, which is a failure in a row).
    auto accel = r_find_best_hw_accel(AV_CODEC_ID_H264);
    if(accel == r_hw_accel::none)
        RTF_SKIP("no hardware decoder on this machine");
    vector<uint8_t> extradata;
    auto packets = grey_gop10_stream(extradata, 1);
    int grey = 0;
    log_count logs;
    {
        r_video_decoder dec(AV_CODEC_ID_H264, accel);
        g_sends = 0;
        r_video_decoder_send_override(flaky_gpu_send);
        try { grey = grey_pictures(dec, packets, extradata); } catch(...) {}
        r_video_decoder_send_override(nullptr);
    }
    RTF_ASSERT(logs.fallbacks == 0);
    RTF_ASSERT_EQUAL(logs.send_failures, 1);   // many failures with good sends between them: one burst, one line
    RTF_ASSERT(grey >= 10);
}

namespace
{
// The device was made, but the decoder won't open on it, as NVDEC after a GPU fault. Software opens as usual.
int dead_gpu_open(AVCodecContext* ctx, const AVCodec* codec, AVDictionary** opts)
{
    if(ctx->hw_device_ctx)
        return AVERROR_EXTERNAL;
    return avcodec_open2(ctx, codec, opts);
}
}

void test_r_codec::test_hw_decoder_that_wont_open_decodes_in_software()
{
    // It used to throw "Failed to open codec: Generic error in an external library", failing the export or stream.
    auto accel = r_find_best_hw_accel(AV_CODEC_ID_H264);
    if(accel == r_hw_accel::none)
        RTF_SKIP("no hardware decoder on this machine");
    vector<uint8_t> extradata;
    auto packets = grey_gop10_stream(extradata);
    int grey = 0, warnings = 0;
    r_logger::set_log_callback([&](r_logger::LOG_LEVEL, const string& m) {
        if(m.find("decode wouldn't open") != string::npos)
            ++warnings;
    });
    bool threw = false;
    {
        r_video_decoder dec(AV_CODEC_ID_H264, accel);
        r_video_decoder_open_override(dead_gpu_open);
        try { grey = grey_pictures(dec, packets, extradata); } catch(...) { threw = true; }
        r_video_decoder_open_override(nullptr);
    }
    r_logger::clear_log_callback();
    RTF_ASSERT(!threw);
    RTF_ASSERT(warnings == 1);
    RTF_ASSERT(grey >= 25);
}

namespace
{

// Whether an encoded H.264 picture holds an IDR slice (NAL type 5): Annex B, or 4-byte lengths before each unit.
bool holds_idr(const vector<uint8_t>& p)
{
    if(p.size() >= 4 && (p[0] == 0 && p[1] == 0 && (p[2] == 1 || (p[2] == 0 && p[3] == 1))))
    {
        for(size_t i = 0; i + 3 < p.size(); ++i)
            if(p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1 && (p[i + 3] & 0x1F) == 5)
                return true;
        return false;
    }
    for(size_t i = 0; i + 4 < p.size();)
    {
        const size_t n = ((size_t)p[i] << 24) | ((size_t)p[i + 1] << 16) | ((size_t)p[i + 2] << 8) | p[i + 3];
        if((p[i + 4] & 0x1F) == 5)
            return true;
        i += 4 + n;
    }
    return false;
}

// Encodes 40 moving 320x240 pictures with a GOP far longer than that, forcing key frames at pictures 17 and 31, and
// gives each output picture's pts (in frames) and whether it holds an IDR.
vector<pair<int64_t, bool>> encode_with_forced_keys(r_hw_accel accel)
{
    const uint16_t w = 320, h = 240;
    r_video_encoder enc(AV_CODEC_ID_H264, 500000, w, h, AVRational{15, 1}, AV_PIX_FMT_YUV420P, 0, 250,
                        AV_PROFILE_H264_MAIN, 31, "veryfast", "zerolatency", accel);
    vector<pair<int64_t, bool>> out;
    auto take = [&](r_codec_state st) {
        if(st != R_CODEC_STATE_HAS_OUTPUT)
            return false;
        auto pi = enc.get();
        vector<uint8_t> data(pi.data, pi.data + pi.size);
        // pts back in frames at 15 fps.
        const int64_t frame = pi.time_base.num && pi.time_base.den ? pi.pts * pi.time_base.num * 15 / pi.time_base.den : pi.pts;
        out.emplace_back(frame, holds_idr(data));
        return true;
    };
    vector<uint8_t> picture(w * h * 3 / 2);
    for(int i = 0; i < 40; ++i)
    {
        for(size_t j = 0; j < (size_t)w * h; ++j)
            picture[j] = (uint8_t)((j % w + i * 7 + (j / w) * 3) & 0xFF);
        std::fill(picture.begin() + w * h, picture.end(), (uint8_t)128);
        // The rest through the three-argument form, which forces nothing.
        if(i == 17 || i == 31)
            enc.attach_buffer(picture.data(), picture.size(), i, true);
        else
            enc.attach_buffer(picture.data(), picture.size(), i);
        while(take(enc.encode()))
            ;
    }
    while(take(enc.flush()))
        ;
    return out;
}

void check_forced_keys(const vector<pair<int64_t, bool>>& out)
{
    RTF_ASSERT(out.size() >= 38);
    for(auto& o : out)
    {
        const bool asked = o.first == 0 || o.first == 17 || o.first == 31;
        RTF_ASSERT(o.second == asked);
    }
    auto has = [&](int64_t f) { return std::any_of(out.begin(), out.end(), [&](auto& o) { return o.first == f && o.second; }); };
    RTF_ASSERT(has(17) && has(31));
}

}

// A caller keying on its own clock (HomeKit Secure Video's fragments) forces a key frame with attach_buffer: that
// picture is an IDR, whatever the GOP's count, and pictures not forced aren't.
void test_r_codec::test_a_forced_key_frame_is_an_idr()
{
    check_forced_keys(encode_with_forced_keys(r_hw_accel::none));
}

// The same through this machine's hardware encoder, where there is one (VideoToolbox here, NVENC or Quick Sync on
// a Linux or Windows box); without one there's nothing to check.
void test_r_codec::test_a_forced_key_frame_is_an_idr_in_hardware()
{
    const auto accel = r_find_best_hw_accel_encoder(AV_CODEC_ID_H264);
    if(accel == r_hw_accel::none)
        RTF_SKIP("no hardware encoder on this machine");
    check_forced_keys(encode_with_forced_keys(accel));
}

// A key frame forced and then moved before it's encoded is still forced: by move construction (picture 6), and by move
// assignment (picture 9).
void test_r_codec::test_a_moved_encoder_keeps_a_forced_key_frame()
{
    const uint16_t w = 320, h = 240;
    r_video_encoder first(AV_CODEC_ID_H264, 500000, w, h, AVRational{15, 1}, AV_PIX_FMT_YUV420P, 0, 250,
                          AV_PROFILE_H264_MAIN, 31, "veryfast", "zerolatency");
    r_video_encoder second;
    r_video_encoder* enc = &first;
    vector<pair<int64_t, bool>> out;
    auto take = [&](r_codec_state st) {
        if(st != R_CODEC_STATE_HAS_OUTPUT)
            return false;
        auto pi = enc->get();
        out.emplace_back(pi.pts, holds_idr(vector<uint8_t>(pi.data, pi.data + pi.size)));
        return true;
    };
    vector<uint8_t> picture(w * h * 3 / 2, 128);
    for(int i = 0; i < 12; ++i)
    {
        for(size_t j = 0; j < (size_t)w * h; ++j)
            picture[j] = (uint8_t)((j % w + i * 7) & 0xFF);
        if(i == 6)
        {
            first.attach_buffer(picture.data(), picture.size(), i, true);
            second = r_video_encoder(std::move(first));   // constructed from it, then assigned in
            enc = &second;
        }
        else if(i == 9)
        {
            second.attach_buffer(picture.data(), picture.size(), i, true);
            first = std::move(second);
            enc = &first;
        }
        else
            enc->attach_buffer(picture.data(), picture.size(), i);
        while(take(enc->encode()))
            ;
    }
    while(take(enc->flush()))
        ;
    RTF_ASSERT(out.size() >= 10);
    for(auto& o : out)
        RTF_ASSERT(o.second == (o.first == 0 || o.first == 6 || o.first == 9));
}

namespace
{

// 30 uniform 320x240 pictures, each a grey of its own (40 + 5 * i), a key frame every 10, decoded with pts 1000 + 33 * i
// through `accel` (splitting its input with FFmpeg's parser when `parse`); packet 5 is replaced with one the decoder can't use. Each picture out is checked against the grey of
// the input its pts names: a decoder that drops a picture mustn't shift the later ones onto earlier inputs' pts.
void check_pictures_keep_their_pts(r_hw_accel accel, bool parse = false)
{
    const uint16_t w = 320, h = 240;
    auto grey = [](int i) { return 40 + 5 * i; };
    r_video_encoder enc(AV_CODEC_ID_H264, 500000, w, h, AVRational{15, 1}, AV_PIX_FMT_YUV420P, 0, 10,
                        AV_PROFILE_H264_MAIN, 31, "veryfast", "zerolatency");
    vector<vector<uint8_t>> packets;
    auto take = [&](r_codec_state st) {
        if(st != R_CODEC_STATE_HAS_OUTPUT)
            return false;
        auto pi = enc.get();
        packets.emplace_back(pi.data, pi.data + pi.size);
        return true;
    };
    vector<uint8_t> picture(w * h * 3 / 2);
    for(int i = 0; i < 30; ++i)
    {
        std::fill(picture.begin(), picture.begin() + w * h, (uint8_t)grey(i));
        std::fill(picture.begin() + w * h, picture.end(), (uint8_t)128);
        enc.attach_buffer(picture.data(), picture.size(), i);
        while(take(enc.encode()))
            ;
    }
    while(take(enc.flush()))
        ;
    RTF_ASSERT(packets.size() == 30);
    packets[5] = {0, 0, 0, 1, 0x41, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

    r_video_decoder dec(AV_CODEC_ID_H264, accel, parse);
    dec.set_extradata(enc.get_extradata());
    vector<pair<int64_t, int>> out;   // (pts, mean luma)
    auto picture_out = [&] {
        auto p = dec.get(AV_PIX_FMT_YUV420P, w, h, 1);
        RTF_ASSERT(p && p->size() >= (size_t)w * h);
        long sum = 0;
        for(size_t j = 0; j < (size_t)w * h; ++j)
            sum += (*p)[j];
        out.emplace_back(dec.output_pts(), (int)(sum / ((long)w * h)));
    };
    for(int i = 0; i < 30; ++i)
    {
        dec.attach_buffer(packets[i].data(), packets[i].size(), 1000 + 33 * i);
        for(int calls = 0; calls < 8; ++calls)
        {
            auto st = dec.decode();
            if(st != R_CODEC_STATE_HAS_OUTPUT && st != R_CODEC_STATE_AGAIN_HAS_OUTPUT)
                break;
            picture_out();
        }
    }
    while(dec.flush() == R_CODEC_STATE_HAS_OUTPUT)
        picture_out();

    // The pictures from each key frame on are there (10 and 20 at least); the bad packet gave none.
    RTF_ASSERT(out.size() >= 20);
    int64_t last = -1;
    for(auto& o : out)
    {
        RTF_ASSERT(o.first >= 1000 && (o.first - 1000) % 33 == 0);
        const int i = (int)((o.first - 1000) / 33);
        RTF_ASSERT(i >= 0 && i < 30 && i != 5);
        RTF_ASSERT(o.first > last);
        last = o.first;
        // Pictures after the bad packet refer to the one it replaced, so only the key frames' are sure to be exact.
        if(i % 10 == 0 || i < 5)
            RTF_ASSERT(abs(o.second - grey(i)) <= 3);
    }
    auto has = [&](int i) { return std::any_of(out.begin(), out.end(), [&](auto& o) { return o.first == 1000 + 33 * i; }); };
    RTF_ASSERT(has(0) && has(10) && has(20));
    // The parser holds the last picture's data until more comes (it waits for the next start code).
    RTF_ASSERT(parse || has(29));
}

}

void test_r_codec::test_a_picture_keeps_its_input_pts()
{
    check_pictures_keep_their_pts(r_hw_accel::none);
    check_pictures_keep_their_pts(r_hw_accel::none, true);
}

// The same through this machine's hardware decoder, where there is one: VideoToolbox also holds pictures back after a
// lost frame (r_video_decoder's gap guard).
void test_r_codec::test_a_picture_keeps_its_input_pts_in_hardware()
{
    const auto accel = r_find_best_hw_accel(AV_CODEC_ID_H264);
    if(accel == r_hw_accel::none)
        RTF_SKIP("no hardware decoder on this machine");
    check_pictures_keep_their_pts(accel);
}

void test_r_codec::test_flush_gives_every_picture_and_restart_starts_again()
{
    // Two B-frames in a row: the decoder still holds more than one picture when the input ends. 30 frames, an AUD (NAL
    // type 35) before each.
    const uint8_t* p = sp_h265_b2_h265;
    const size_t size = sp_h265_b2_h265_len;
    vector<size_t> at;
    for(size_t i = 0; i + 5 < size; ++i)
        if(p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 0 && p[i + 3] == 1 && ((p[i + 4] >> 1) & 0x3F) == 35)
            at.push_back(i);
    RTF_ASSERT_EQUAL(at.size(), (size_t)30);
    at.push_back(size);

    for(auto accel : {r_hw_accel::none, r_find_best_hw_accel(AV_CODEC_ID_HEVC)})
    {
        r_video_decoder dec(AV_CODEC_ID_HEVC, accel);
        const auto has_output = [](r_codec_state s) { return s == R_CODEC_STATE_HAS_OUTPUT || s == R_CODEC_STATE_AGAIN_HAS_OUTPUT; };
        for(int run = 0; run < 3; ++run)
        {
            set<int64_t> given;
            for(int f = 0; f < 30; ++f)
            {
                dec.attach_buffer(p + at[f], at[f + 1] - at[f], run * 100 + f);
                while(has_output(dec.decode()))
                    given.insert(dec.output_pts());
            }
            RTF_ASSERT(given.size() < 29);
            while(has_output(dec.flush()))
                given.insert(dec.output_pts());
            RTF_ASSERT_EQUAL(given.size(), (size_t)30);
            RTF_ASSERT(*given.begin() == run * 100 && *given.rbegin() == run * 100 + 29);
            dec.restart();
        }
    }
}
