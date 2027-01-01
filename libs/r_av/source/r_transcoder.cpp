
#include "r_av/r_transcoder.h"
#include "r_av/r_gop.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_logger.h"
#include <algorithm>

using namespace r_av;
using namespace r_utils;
using namespace std;

r_transcoder::r_transcoder(
    const std::string& output_url,
    const std::string& output_format,
    AVCodecID input_codec,
    const std::vector<uint8_t>& input_extradata,
    AVRational input_timebase,
    uint16_t output_width,
    uint16_t output_height,
    AVRational framerate,
    uint32_t initial_bitrate,
    uint32_t max_bitrate,
    uint32_t min_bitrate,
    bool enable_dynamic_bitrate,
    const std::string& passphrase,
    const std::optional<r_transcoder_audio>& audio,
    uint16_t gop_seconds,
    bool use_libsrt
) :
    _running(false),
    _max_queue_size(30),
    _decoder(input_codec, r_find_best_hw_accel(input_codec)),
    _encoder(),
    _muxer(passphrase.empty() ? output_url : output_url + "&passphrase=" + passphrase, false, output_format),
    _bitrate_control(initial_bitrate, min_bitrate, max_bitrate),
    _enable_dynamic_bitrate(enable_dynamic_bitrate),
    _bytes_encoded_this_window(0),
    _output_width(output_width),
    _output_height(output_height),
    _framerate(framerate),
    _profile(AV_PROFILE_H264_MAIN),
    _level(41),
    _frame_count(0),
    _input_timebase(input_timebase),
    // Fill gaps of up to a second; a longer one is a jump, not a stall
    _selector((framerate.num + framerate.den - 1) / framerate.den),
    _last_decoded_frame(nullptr)
{
    // Set extradata on decoder
    if (!input_extradata.empty())
    {
        _decoder.set_extradata(input_extradata);
    }

    // Create encoder
    _encoder = r_video_encoder(
        AV_CODEC_ID_H264,
        initial_bitrate,
        output_width,
        output_height,
        framerate,
        AV_PIX_FMT_YUV420P,
        0,
        r_gop_frames(framerate, gop_seconds),
        _profile,
        _level,
        "veryfast",
        "zerolatency"
    );

    // Setup muxer
    _muxer.add_video_stream(framerate, AV_CODEC_ID_H264, output_width, output_height, _profile, _level);
    _muxer.set_video_extradata(_encoder.get_extradata());
    if (audio && audio->sample_rate > 0)
    {
        _muxer.add_audio_stream(audio->codec_id, audio->channels, audio->sample_rate);
        if (!audio->extradata.empty())
            _muxer.set_audio_extradata(audio->extradata);
        // A camera's audio can pause (or be held back while the stream catches up with live): the picture must not
        // wait the default 10 s for it.
        _muxer.set_max_interleave_delta(R_TRANSCODER_AUDIO_INTERLEAVE_US);
        _has_audio = true;
    }
    if (use_libsrt)
        _muxer.use_libsrt();
    _muxer.open();
}

r_transcoder::~r_transcoder()
{
    stop();
}

void r_transcoder::start()
{
    if (_running.exchange(true))
        return; // Already running

    _last_bitrate_check = std::chrono::steady_clock::now();
    _bytes_encoded_this_window = 0;
    _bitrate_control.restart(); // the first window holds the first key frames: not judged
    _frame_count = 0;
    _selector.reset();
    _last_decoded_frame = nullptr;
    _worker_done = false;
    _failed = false;
    _audio_written = false;
    _last_audio_pts = 0;

    _worker = std::thread(&r_transcoder::_worker_thread, this);
}

void r_transcoder::stop()
{
    if (!_running.exchange(false))
        return; // Not running

    _queue_cv.notify_all();

    if (_worker.joinable())
        _worker.join();
}

void r_transcoder::_queue_frame(queued_frame&& frame)
{
    std::unique_lock<std::mutex> lock(_queue_mutex);

    // Block if queue is full (backpressure), but never on a worker that has stopped: nothing would drain it.
    _queue_cv.wait(lock, [this] {
        return _input_queue.size() < _max_queue_size || !_running || _worker_done;
    });

    if (!_running || _worker_done)
        return;

    _input_queue.push_back(std::move(frame));
    _queue_cv.notify_one();
}

void r_transcoder::write_frame(const uint8_t* data, size_t size, int64_t pts)
{
    queued_frame frame;
    frame.data.assign(data, data + size);
    frame.pts = pts;
    _queue_frame(std::move(frame));
}

void r_transcoder::set_input(AVCodecID input_codec, const std::vector<uint8_t>& input_extradata)
{
    queued_frame change;
    change.data = input_extradata;
    change.pts = 0;
    change.input_codec = input_codec;
    _queue_frame(std::move(change));
}

void r_transcoder::write_audio_frame(const uint8_t* data, size_t size, int64_t pts)
{
    if (!_has_audio || size == 0)
        return;

    queued_frame frame;
    frame.data.assign(data, data + size);
    frame.pts = pts;
    frame.audio = true;
    _queue_frame(std::move(frame));
}

void r_transcoder::_write_decoded(int64_t encoder_pts)
{
    auto write_encoded = [this] {
        while (_encoder.encode() == R_CODEC_STATE_HAS_OUTPUT)
        {
            auto pi = _encoder.get();
            _muxer.write_video_frame(pi.data, pi.size, pi.pts, pi.dts, pi.time_base, pi.key);
            _bytes_encoded_this_window += pi.size;
        }
    };

    // Fit the frame to the output rate, BEFORE it is downloaded and
    // scaled: at a 30 fps camera and 15 fps output, half the frames
    // are dropped, and scaling those first cost more than the decode.
    auto plan = _selector.next(encoder_pts);
    if (!plan.keep)
        return;

    // Fill a gap in the input by repeating the previous frame
    for (int64_t pts = plan.pts - plan.repeats; pts < plan.pts; ++pts)
    {
        if (_last_decoded_frame)
        {
            _encoder.attach_buffer(_last_decoded_frame->data(), _last_decoded_frame->size(), pts);
            write_encoded();
        }
    }

    // Get decoded frame (with scaling)
    auto decoded = _decoder.get(
        AV_PIX_FMT_YUV420P,
        _output_width,
        _output_height,
        1
    );

    // Encode current frame
    _encoder.attach_buffer(decoded->data(), decoded->size(), plan.pts);
    write_encoded();

    // Check bitrate adjustment
    if (_enable_dynamic_bitrate)
    {
        auto now = std::chrono::steady_clock::now();
        auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - _last_bitrate_check
        ).count();

        if (elapsed_ms >= 5000)
        {
            // The window is checked on a frame, so it runs a little over 5 s: the rate is over what elapsed.
            _adjust_bitrate(static_cast<uint32_t>(elapsed_ms));
            _last_bitrate_check = now;
            _bytes_encoded_this_window = 0;
        }
    }

    _last_decoded_frame = decoded;
}

void r_transcoder::_worker_thread()
{
    try
    {
        AVRational encoder_tb;
        encoder_tb.num = _framerate.den;
        encoder_tb.den = _framerate.num;
        int64_t last_tick = 0;   // of the newest picture decoded, in the encoder's units

        while (_running)
        {
            queued_frame frame;

            // 1. Get next frame from input queue
            {
                std::unique_lock<std::mutex> lock(_queue_mutex);

                // Wait for data or shutdown
                _queue_cv.wait(lock, [this] {
                    return !_input_queue.empty() || !_running;
                });

                if (!_running && _input_queue.empty())
                    break;

                if (_input_queue.empty())
                    continue;

                frame = std::move(_input_queue.front());
                _input_queue.pop_front();
            }

            // Notify write_frame() that space is available
            _queue_cv.notify_one();

            // Audio goes to the output as it is, in the order it came with the video. A frame that doesn't move past
            // the last one written is a repeat (a caller's chunks can overlap): the muxer would refuse it ("non
            // monotonically increasing dts"), which ended the stream, so it goes here instead.
            if (frame.audio)
            {
                if (_audio_written && frame.pts <= _last_audio_pts)
                {
                    ++_audio_dropped;
                    continue;
                }
                _muxer.write_audio_frame(frame.data.data(), frame.data.size(), frame.pts, _input_timebase);
                _last_audio_pts = frame.pts;
                _audio_written = true;
                continue;
            }

            // 2. Another input from here on: what the old decoder still holds, on the ticks after its last frame, then a
            // decoder for the new one.
            if (frame.input_codec != AV_CODEC_ID_NONE)
            {
                for (auto s = _decoder.flush(); s == R_CODEC_STATE_HAS_OUTPUT || s == R_CODEC_STATE_AGAIN_HAS_OUTPUT; s = _decoder.flush())
                    _write_decoded(++last_tick);
                _decoder = r_video_decoder(frame.input_codec, r_find_best_hw_accel(frame.input_codec));
                if (!frame.data.empty())
                    _decoder.set_extradata(frame.data);
                continue;
            }

            // 3. Decode
            _decoder.attach_buffer(frame.data.data(), frame.data.size());
            auto decode_state = _decoder.decode();

            if (decode_state != R_CODEC_STATE_HAS_OUTPUT &&
                decode_state != R_CODEC_STATE_AGAIN_HAS_OUTPUT)
                continue;

            // 4. Encode and write
            last_tick = av_rescale_q(frame.pts, _input_timebase, encoder_tb);
            _write_decoded(last_tick);
        }

        // Flush encoder
        while (_encoder.flush() == R_CODEC_STATE_HAS_OUTPUT)
        {
            auto pi = _encoder.get();
            _muxer.write_video_frame(pi.data, pi.size, pi.pts, pi.dts, pi.time_base, pi.key);
        }

        _muxer.finalize();
    }
    catch (const std::exception& ex)
    {
        R_LOG_ERROR("Transcoder worker thread error: %s", ex.what());
        _failed = true;
    }

    // Writers waiting for room in the queue: nothing drains it now.
    {
        std::lock_guard<std::mutex> lock(_queue_mutex);
        _worker_done = true;
    }
    _queue_cv.notify_all();
}

r_output_frame_selector::r_output_frame_selector(int64_t max_repeats) :
    _max_repeats(max_repeats)
{
}

r_output_frame_plan r_output_frame_selector::next(int64_t encoder_pts)
{
    r_output_frame_plan plan;

    if (_next_pts == -1)
        _next_pts = encoder_pts;

    // Behind the output clock: this tick is already filled, so drop the frame
    if (encoder_pts < _next_pts)
        return plan;

    plan.keep = true;
    auto gap = encoder_pts - _next_pts;
    plan.repeats = (gap <= _max_repeats) ? gap : 0;
    plan.pts = encoder_pts;
    _next_pts = encoder_pts + 1;
    return plan;
}

void r_output_frame_selector::reset()
{
    _next_pts = -1;
}

void r_transcoder::_adjust_bitrate(uint32_t window_ms)
{
    // The rule (and its skipped first window) is r_bitrate_control's.
    const uint32_t current = _bitrate_control.current();
    if (auto new_bitrate = _bitrate_control.review(_bytes_encoded_this_window, window_ms))
    {
        R_LOG_INFO("Adjusting bitrate: %u -> %u (actual: %u)", current, *new_bitrate, r_bitrate_control::bits_per_second(_bytes_encoded_this_window, window_ms));

        // Update encoder bitrate dynamically
        _encoder.set_bitrate(*new_bitrate);
    }
}
