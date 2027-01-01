
#include "r_pipeline/r_stream_info.h"
#include "r_pipeline/r_sample_context.h"
#include "r_http/r_client_request.h"
#include "revere_api.h"
#include "r_http/r_client_response.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_time_utils.h"
#include "r_utils/r_blob_tree.h"
#include "pipeline_state.h"
#include <algorithm>
#include <cstdint>
#include "pipeline_host.h"
#include "query.h"
#include "r_vss/r_display_key_frame.h"
#include "rnnoise.h"

using namespace vision;
using namespace r_pipeline;
using namespace r_utils;
using namespace r_http;
using namespace std;

// SDL output format. 48 kHz because that's what rnnoise runs at, so the denoise
// path needs no extra resample.
static const int AUDIO_OUT_RATE = 48000;
using namespace std::chrono;

// List the NAL header bytes in an Annex-B buffer (byte after each start code),
// comma-separated hex, up to 8. H264: type = byte & 0x1F (09=AUD, 06=SEI,
// 67=SPS, 68=PPS, 65=IDR slice, 41/61=non-IDR slice). H265: type = (byte >> 1)
// & 0x3F.
static std::string _nal_type_list(const uint8_t* p, size_t n)
{
    std::string out;
    int found = 0;
    for(size_t i = 0; i + 3 < n && found < 8; ++i)
    {
        size_t hdr = 0;
        if(p[i] == 0 && p[i+1] == 0)
        {
            if(p[i+2] == 1)
                hdr = i + 3;
            else if(p[i+2] == 0 && i + 4 < n && p[i+3] == 1)
                hdr = i + 4;
        }
        if(hdr != 0 && hdr < n)
        {
            out += r_string_utils::format("%s%02x", out.empty() ? "" : ",", p[hdr]);
            ++found;
            i = hdr;
        }
    }
    return out.empty() ? std::string("none") : out;
}

static void aspect_correct_video_dimensions(
    uint16_t streamWidth,
    uint16_t streamHeight,
    uint16_t requestedWidth,
    uint16_t requestedHeight,
    uint16_t& destWidth,
    uint16_t& destHeight
)
{
    destWidth = requestedWidth;
    destHeight = requestedHeight;

    // encode size
    if(streamWidth != 0 && streamHeight !=0)
    {
        uint16_t newEncodeWidth;
        uint16_t newEncodeHeight;

        if(requestedHeight != 0 && requestedWidth != 0)
        {
            float streamAspectRatio = streamWidth * 1.0f / streamHeight;
            float maxAspectRatio = requestedWidth * 1.0f / requestedHeight;
            float scaleFactor;

            if(maxAspectRatio < streamAspectRatio)
                scaleFactor = requestedWidth * 1.0f / streamWidth;
            else
                scaleFactor = requestedHeight * 1.0f / streamHeight;

            uint16_t scaledRoundedPixelWidth = (uint16_t)(streamWidth * scaleFactor + 0.5);
            uint16_t scaledRoundedPixelHeight = (uint16_t)(streamHeight * scaleFactor + 0.5);

            uint16_t multipleOfEightWidth = (uint16_t)(max( scaledRoundedPixelWidth / 8, 1) * 8);
            uint16_t multipleOfEightHeight = (uint16_t)(max( scaledRoundedPixelHeight / 8, 1) * 8);

            newEncodeWidth = multipleOfEightWidth;
            newEncodeHeight = multipleOfEightHeight;
        }
        else
        {
            newEncodeWidth = streamWidth;
            newEncodeHeight = streamHeight;
        }

        if(requestedWidth != newEncodeWidth)
            destWidth = newEncodeWidth;

        if(requestedHeight != newEncodeHeight)
            destHeight = newEncodeHeight;
    }
}

// The parameter sets in codec_parameters (an SDP's fmtp, or the recording's as revere stores them) as Annex-B extradata.
static shared_ptr<const r_av::r_video_format> _make_video_format(r_encoding encoding, const string& codec_parameters)
{
    if(encoding != H264_ENCODING && encoding != H265_ENCODING)
        R_THROW(("Unsupported video codec."));

    auto format = make_shared<r_av::r_video_format>();
    if(encoding == H264_ENCODING)
    {
        format->codec_id = AV_CODEC_ID_H264;
        format->extradata = make_h264_extradata(get_h264_sps(codec_parameters), get_h264_pps(codec_parameters));
    }
    else
    {
        format->codec_id = AV_CODEC_ID_H265;
        format->extradata = make_h265_extradata(get_h265_vps(codec_parameters), get_h265_sps(codec_parameters), get_h265_pps(codec_parameters));
    }
    return format;
}

pipeline_state::pipeline_state(const stream_info& si, pipeline_host* ph, uint16_t w, uint16_t h, configure_state& cfg_state) :
    _si(si),
    _ph(ph),
    _w(w),
    _h(h),
    _source(),
    _running(false),
    _process_th(),
    _process_q(),
    _last_video_sample(),
    _video_decoder(),
    _audio_decoder(),
    _sdl_audio_device(0),
    _volume_gain(1.0f),
    _audio_active(false),
    _has_audio(false),
    _received_first_frame(false),
    _last_v_pts(0),
    _last_a_pts(0),
    _v_pts_at_check(0),
    _a_pts_at_check(0),
    _cfg_state(cfg_state),
    _last_control_bar_pos(),
    _range_start(),
    _range_end()
{
    // The callbacks for audio and video sample post the arriving buffers (as samples) onto the
    // _process_q. The process thread (in the pipeline_state) then pulls samples from the process_q
    // and decodes them.

    _source.set_audio_sample_cb([this](const sample_context& sc, const r_gst_buffer& buffer, bool key, int64_t pts){
        this->_has_audio = true;
        this->_last_a_pts = pts;

        if(_audio_decoder.is_null())
        {
            auto maybe_encoding = sc.audio_encoding();
            if(!maybe_encoding.is_null())
            {
                auto enc = maybe_encoding.value();
                auto sr = sc.audio_sample_rate();
                auto ch = sc.audio_channels();
                int sample_rate = sr.is_null() ? 8000 : (int)sr.value();
                int channels   = ch.is_null() ? 1    : (int)ch.value();

                if(enc == PCMU_ENCODING)
                {
                    _audio_decoder.assign(r_av::r_audio_decoder(AV_CODEC_ID_PCM_MULAW));
                    _audio_decoder.raw().set_pcm_params(sample_rate, channels);
                }
                else if(enc == PCMA_ENCODING)
                {
                    _audio_decoder.assign(r_av::r_audio_decoder(AV_CODEC_ID_PCM_ALAW));
                    _audio_decoder.raw().set_pcm_params(sample_rate, channels);
                }
                else if(enc == AAC_LATM_ENCODING || enc == AAC_GENERIC_ENCODING)
                {
                    auto codec_id = (enc == AAC_LATM_ENCODING) ? AV_CODEC_ID_AAC_LATM : AV_CODEC_ID_AAC;
                    _audio_decoder.assign(r_av::r_audio_decoder(codec_id));
                    auto media = sc.sdp_media(AUDIO_MEDIA);
                    string audio_codec_name, audio_codec_params;
                    int audio_timebase;
                    tie(audio_codec_name, audio_codec_params, audio_timebase) = sdp_media_to_s(media);
                    auto asc = get_audio_codec_extradata(audio_codec_params);
                    if(!asc.empty())
                        _audio_decoder.raw().set_extradata(asc);
                }

                if(!_audio_decoder.is_null() && _sdl_audio_device == 0)
                {
                    SDL_AudioSpec want, have;
                    SDL_zero(want);
                    want.freq     = AUDIO_OUT_RATE;
                    want.format   = AUDIO_S16SYS;
                    want.channels = 2;
                    want.samples  = 4096;
                    want.callback = nullptr;
                    _sdl_audio_device = SDL_OpenAudioDevice(nullptr, 0, &want, &have, 0);
                    if(_sdl_audio_device != 0)
                    {
                        R_LOG_INFO("Audio device opened: freq=%d channels=%d", have.freq, have.channels);
                        SDL_PauseAudioDevice(_sdl_audio_device, _audio_active.load() ? 0 : 1);
                    }
                    else R_LOG_ERROR("SDL_OpenAudioDevice failed: %s", SDL_GetError());
                }
            }
        }

        // Decode and queue to SDL directly in this callback — never post audio to _process_q.
        // Posting audio to the video process queue starves video decode and can trigger the
        // dead-stream restart (which switches back to live).
        if(!_audio_decoder.is_null() && _sdl_audio_device != 0)
        {
            // Cap the SDL queue to ~200ms to prevent buffer buildup during fast playback delivery.
            static const Uint32 MAX_QUEUED = AUDIO_OUT_RATE * 2 * sizeof(int16_t) / 5; // 200ms S16 stereo
            if(SDL_GetQueuedAudioSize(_sdl_audio_device) < MAX_QUEUED)
            {
                auto m = buffer.map(r_gst_buffer::MT_READ);
                _audio_decoder.raw().attach_buffer(m.data(), m.size());
                if(_audio_decoder.raw().decode() == r_av::R_CODEC_STATE_HAS_OUTPUT)
                {
                    float gain = _volume_gain.load();
                    if(_denoise.load())
                    {
                        auto pcm = _audio_decoder.raw().get(AV_SAMPLE_FMT_FLT, AUDIO_OUT_RATE, 1);
                        if(pcm && !pcm->empty())
                            _denoise_and_queue(*pcm, gain);
                    }
                    else
                    {
                        _denoise_was_on = false;
                        auto pcm = _audio_decoder.raw().get(AV_SAMPLE_FMT_S16, AUDIO_OUT_RATE, 2);
                        if(pcm && !pcm->empty())
                        {
                            if(gain != 1.0f)
                            {
                                int16_t* samples = reinterpret_cast<int16_t*>(pcm->data());
                                size_t n = pcm->size() / sizeof(int16_t);
                                for(size_t i = 0; i < n; ++i)
                                {
                                    int32_t v = (int32_t)((float)samples[i] * gain);
                                    samples[i] = (int16_t)std::clamp(v, (int32_t)INT16_MIN, (int32_t)INT16_MAX);
                                }
                            }
                            SDL_QueueAudio(_sdl_audio_device, pcm->data(), (Uint32)pcm->size());
                        }
                    }
                }
            }
        }
    });

    _source.set_video_sample_cb([this](const sample_context& sc, const r_gst_buffer& buffer, bool key, int64_t pts){

        // Asked for every sample: this source plays live and recordings one after the other, and the camera's recording
        // may be from its other stream.
        auto media = sc.sdp_media(VIDEO_MEDIA);

        auto video_encoding = media.rtpmaps[media.formats.front()].encoding;

        string video_codec_name, video_codec_parameters;
        int video_timebase;
        tie(video_codec_name, video_codec_parameters, video_timebase) = sdp_media_to_s(media);

        if(!_stream_format || video_encoding != _stream_encoding || video_codec_parameters != _stream_codec_parameters)
        {
            _stream_format = _make_video_format(video_encoding, video_codec_parameters);
            _stream_encoding = video_encoding;
            _stream_codec_parameters = video_codec_parameters;
            _playing_encoding = video_encoding;
        }

        if(_live)
            _got_live_sample = true;

        sample s;
        s.buffer = move(buffer);
        s.media_type = VIDEO_MEDIA;
        s.format = _stream_format;
        s.play = _play_generation;
        // Calculate absolute timestamp: stream start + pts
        s.pts = sc.stream_start_ts() + pts;
        this->_last_v_pts = s.pts;
        this->_received_first_frame = true;
        auto arrival_ms = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
        // The time without a picture counts from the first frame, not from play(): connecting alone can take longer than
        // the wait for a picture, and nothing would be wrong yet.
        if(this->_frames_since_play.load() == 0)
            this->_last_picture_ms.store(arrival_ms);
        this->_last_v_arrival_ms.store(arrival_ms);
        this->_frames_since_play.fetch_add(1);

        // Pre-decode arrival stats (vision_net): jitter measured here comes from
        // upstream of vision (camera, revere restreamer, network); jitter that
        // only shows up in vision_stats arr_jit was added by vision itself.
        {
            auto arrival_now = steady_clock::now();
            if(!_net_window_started)
            {
                _net_window_started = true;
                _net_window_start = arrival_now;
            }
            auto bm = s.buffer.map(r_gst_buffer::MT_READ);
            std::string nal_types;
            if(_diag_pair_logs < 60)
                nal_types = _nal_type_list(bm.data(), bm.size());

            if(_net_have_last)
            {
                int64_t pts_d = s.pts - _net_last_pts;
                if(pts_d <= 0 && pts_d > -5000)
                    _net_nonmono++;

                // TEMP DIAGNOSTIC: characterize both halves of a <=2ms pts pair.
                if(pts_d <= 2 && pts_d > -5000 && _diag_pair_logs < 60)
                {
                    _diag_pair_logs++;
                    R_LOG_INFO("vision_pair[%s] pts_d=%lld prev(sz=%zu nals=[%s] key=%d) cur(sz=%zu nals=[%s] key=%d pts=%lld)",
                        _si.name.c_str(),
                        (long long)pts_d,
                        _last_buf_size, _last_nal_types.c_str(), (int)_last_buf_key,
                        bm.size(), nal_types.c_str(), (int)key,
                        (long long)s.pts);
                }
                if(pts_d > 0 && pts_d < 5000)
                {
                    int64_t arr_d = duration_cast<milliseconds>(arrival_now - _net_last_arrival).count();
                    int64_t jit = arr_d - pts_d;
                    if(jit < 0)
                        jit = -jit;
                    if(_net_n == 0 || pts_d < _net_pts_d_min)
                        _net_pts_d_min = pts_d;
                    if(pts_d > _net_pts_d_max)
                        _net_pts_d_max = pts_d;
                    _net_pts_d_sum += (double)pts_d;
                    _net_jit_sum += (double)jit;
                    if(jit > _net_jit_max)
                        _net_jit_max = jit;
                    _net_n++;
                }
            }
            _net_have_last = true;
            _net_last_arrival = arrival_now;
            _net_last_pts = s.pts;
            _last_buf_size = bm.size();
            _last_nal_types = nal_types;
            _last_buf_key = key;

            if(arrival_now - _net_window_start >= seconds(10))
            {
                if(_net_n > 0 &&
                   (_net_nonmono > 0 || !_net_logged_once || arrival_now - _net_last_logged >= seconds(STATS_HEARTBEAT_SECONDS)))
                {
                    _net_last_logged = arrival_now;
                    _net_logged_once = true;
                    R_LOG_INFO("vision_net[%s] %llds: n=%u nmono=%u pts_d(ms) avg=%.1f min=%lld max=%lld | arr_jit(ms) avg=%.1f max=%lld",
                        _si.name.c_str(),
                        (long long)duration_cast<seconds>(arrival_now - _net_window_start).count(),
                        _net_n,
                        _net_nonmono,
                        _net_pts_d_sum / (double)_net_n,
                        (long long)_net_pts_d_min,
                        (long long)_net_pts_d_max,
                        _net_jit_sum / (double)_net_n,
                        (long long)_net_jit_max);
                }
                _net_n = 0;
                _net_nonmono = 0;
                _net_pts_d_sum = 0.0;
                _net_pts_d_min = 0;
                _net_pts_d_max = 0;
                _net_jit_sum = 0.0;
                _net_jit_max = 0;
                _net_window_start = arrival_now;
            }
        }

        this->_process_q.post(s);
    });

    _process_th = thread(bind(&pipeline_state::_entry_point, this));
}

pipeline_state::~pipeline_state()
{
    _closing = true;
    _source.stop();
    _running = false;
    _process_q.wake();
    _process_th.join();
    if(_poster_th.joinable())
        _poster_th.join();
    if(_sdl_audio_device != 0)
    {
        SDL_CloseAudioDevice(_sdl_audio_device);
        _sdl_audio_device = 0;
    }
    if(_denoise_state)
    {
        rnnoise_destroy(_denoise_state);
        _denoise_state = nullptr;
    }
}

// Runs on the audio callback thread. pcm is 48 kHz mono float in [-1, 1]; rnnoise
// wants fixed 480-sample frames in S16 range, so decoder output (arbitrary
// sizes) is carried over between calls. Adds up to one frame (10 ms) of delay.
void pipeline_state::_denoise_and_queue(const vector<uint8_t>& pcm_flt_mono, float gain)
{
    if(!_denoise_was_on || _denoise_reset.exchange(false))
    {
        if(!_denoise_state)
            _denoise_state = rnnoise_create(nullptr);
        else rnnoise_init(_denoise_state, nullptr);
        _denoise_in.clear();
    }
    _denoise_was_on = true;

    if(!_denoise_state)
        return;

    auto samples = reinterpret_cast<const float*>(pcm_flt_mono.data());
    size_t n = pcm_flt_mono.size() / sizeof(float);
    for(size_t i = 0; i < n; ++i)
        _denoise_in.push_back(samples[i] * 32768.0f);

    const size_t frame_size = (size_t)rnnoise_get_frame_size();
    _denoise_frame.resize(frame_size);
    _denoise_out.clear();

    size_t consumed = 0;
    while(_denoise_in.size() - consumed >= frame_size)
    {
        rnnoise_process_frame(_denoise_state, _denoise_frame.data(), _denoise_in.data() + consumed);
        consumed += frame_size;

        for(size_t i = 0; i < frame_size; ++i)
        {
            int32_t v = (int32_t)(_denoise_frame[i] * gain);
            auto s = (int16_t)std::clamp(v, (int32_t)INT16_MIN, (int32_t)INT16_MAX);
            _denoise_out.push_back(s); // L
            _denoise_out.push_back(s); // R
        }
    }
    _denoise_in.erase(_denoise_in.begin(), _denoise_in.begin() + consumed);

    if(!_denoise_out.empty())
        SDL_QueueAudio(_sdl_audio_device, _denoise_out.data(), (Uint32)(_denoise_out.size() * sizeof(int16_t)));
}

void pipeline_state::resize(uint16_t w, uint16_t h)
{
    _w = w;
    _h = h;

    // Send our last video sample to the pipeline again, to resize it. Mark it
    // still so the staleness drop and presentation pacing don't suppress it.
    if(!_last_video_sample.is_null())
    {
        auto s = _last_video_sample.value();
        s.still = true;
        _process_q.post(s);
    }
}

static uint32_t _next_play_generation()
{
    static atomic<uint32_t> last {0};
    return ++last;
}

// What starts now may have no sound where the last one had: a camera's smaller stream has none. check_pane() would wait for
// it and call the pane dead. The first sound that arrives says that there is some.
void pipeline_state::_forget_sound()
{
    _has_audio = false;
    _last_a_pts = 0;
    _a_pts_at_check = 0;
}

void pipeline_state::play_live()
{
    _forget_sound();
    _denoise_reset.store(true);
    _last_play_time = steady_clock::now();
    _playback = false;
    _play_generation = _next_play_generation();
    _frames_since_play.store(0);
    _got_live_sample = false;
    _live = true;

    vector<r_arg> arguments;
    add_argument(arguments, "url", _si.rtsp_url);
    // buffer-mode none: pass the camera's RTP timestamps through unmodified.
    // The default ("auto") picks a jitterbuffer mode per connection, and its
    // "slave" mode restamps pts from smoothed arrival times — imprinting
    // delivery jitter onto the timestamps our presentation pacer paces by
    // (observed as run-to-run flips between clean and paired pts).
    add_argument(arguments, "buffer-mode", string("0"));
    // TCP, as playback uses: rtspsrc otherwise tries UDP first, and a
    // high-resolution keyframe is hundreds of RTP packets in a burst. Under
    // load the socket buffer overflows, and each lost packet shows as a
    // smeared, part-updated picture wherever there's motion until the next
    // keyframe. The restream is revere's own (usually on this machine), so
    // TCP costs nothing.
    add_argument(arguments, "protocols", string("TCP"));
    _add_rtsp_credentials(arguments, _si.rtsp_url);
    _source.set_args(arguments);

    _source.play();
}

// Revere's restream requires its RTSP credential (fetched once per host from
// the web API; see revere_api.h).
void pipeline_state::_add_rtsp_credentials(vector<r_arg>& arguments, const string& url)
{
    auto creds = get_rtsp_credentials(host_of_url(url));
    if(creds.is_null())
        return;
    add_argument(arguments, "username", creds.value().username);
    add_argument(arguments, "password", creds.value().password);
}

void pipeline_state::play()
{
    // Get the end time of the bar
    // Subtract the current playhead position from the end time to get the duration
    // of the bar.
    // copy the rtsp url to new string
    // Convert to the current playhead position to iso 8601 and append to url
    // add bar duration to playhead position and convert to iso 8601 and append to url.
    // set url on source and call play()

    play(_last_control_bar_pos, _range_end);
}

void pipeline_state::play(const system_clock::time_point& start, const system_clock::time_point& end)
{
    _last_control_bar_pos = start;
    _play_start = start;
    _play_end = end;
    _playback = true;
    _forget_sound();
    _play_generation = _next_play_generation();
    _denoise_reset.store(true);
    _frames_since_play.store(0);

    string url = r_string_utils::format(
        "%s_%s_%s",
        recorded_stream_url(_si.rtsp_url).c_str(),
        r_time_utils::tp_to_iso_8601(start, false).c_str(),
        r_time_utils::tp_to_iso_8601(end, false).c_str()
    );
    R_LOG_INFO("  Playback URL: %s", url.c_str());

    _last_play_time = steady_clock::now();
    _live = false;

    vector<r_arg> arguments;
    add_argument(arguments, "url", url);
    add_argument(arguments, "protocols", string("TCP"));
    _add_rtsp_credentials(arguments, url);
    _source.set_args(arguments);

    _source.play();
}

bool pipeline_state::codec_check_due()
{
    auto now = steady_clock::now();
    if(now - _last_codec_check < milliseconds(PLAYBACK_END_STALL_MS))
        return false;
    _last_codec_check = now;
    return true;
}

void pipeline_state::stop()
{
    _live = false;
    _source.stop();
    // Only now: a frame that arrives while the source is stopping still belongs to the play that ends.
    _play_generation = _next_play_generation();
}

void pipeline_state::request_poster()
{
    if(_poster_th.joinable())
        return;
    // Read here, on the UI thread, which is the one that changes the settings.
    auto maybe_revere_ipv4 = _cfg_state.get_revere_ipv4();
    if(maybe_revere_ipv4.is_null())
        return;
    _poster_th = thread(&pipeline_state::_poster_entry_point, this, maybe_revere_ipv4.value(), _w, _h);
}

void pipeline_state::_poster_entry_point(string revere_ip, uint16_t w, uint16_t h)
{
    // A short timeout: this only bridges the wait for live, and the pane can't
    // close until it returns.
    static const uint64_t POSTER_TIMEOUT_MS = 3000;

    try
    {
        // At now, revere answers with the newest key frame recorded in the last 5 minutes.
        auto now_s = r_time_utils::tp_to_iso_8601(system_clock::now(), false);
        auto reply = query_key(revere_ip, _si.camera_id, now_s, POSTER_TIMEOUT_MS);
        if(_closing)
            return;

        auto kf = r_vss::decode_key_frame_reply(reply, _ph->nv12_textures(), w, h);
        if(kf.pixels)
            _ph->post_poster(_si.name, kf);
    }
    catch(const std::exception& e)
    {
        R_LOG_WARNING("vision: no recorded picture for %s: %s", _si.name.c_str(), e.what());
    }
}

bool pipeline_state::_choose_video_decoder(const sample& s)
{
    // Said once, not for every sample of the stream.
    if(s.format && s.format == _no_decoder_for)
        return false;

    try
    {
        if(!s.format)
            _video_decoder.raw();
        else if(_video_decoder.use(*s.format))
            R_LOG_INFO("vision: decoding %s as %s", _si.name.c_str(), avcodec_get_name(s.format->codec_id));
        return true;
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
        _no_decoder_for = s.format;
        return false;
    }
}

void pipeline_state::control_bar(const system_clock::time_point& pos)
{
    _last_control_bar_pos = pos;

    auto maybe_revere_ipv4 = _cfg_state.get_revere_ipv4();
    if(maybe_revere_ipv4.is_null())
        return;

    try
    {
        auto time_s = r_time_utils::tp_to_iso_8601(pos, false);

        auto response = query_key(maybe_revere_ipv4.value(), _si.camera_id, time_s);

        if(response.size() > 0)
        {
            uint32_t version = 0;
            auto bt = r_blob_tree::deserialize((uint8_t*)response.data(), response.size(), version);

            if(bt.has_key("frames"))
            {
                if(bt["frames"][0].has_key("data"))
                {
                    auto frame = bt["frames"][0]["data"].get_blob();

                    // Where nothing was recorded, revere answers with a picture from before or after it. Its own time stands
                    // beside it, and Play goes on from it.
                    const auto ts = r_string_utils::s_to_int64(bt["frames"][0]["ts"].get_string());
                    if(ts > 0)
                        _last_control_bar_pos = system_clock::time_point(milliseconds(ts));

                    r_gst_buffer buffer(frame.data(), frame.size());

                    sample s;
                    s.pts = ts;
                    s.buffer = move(buffer);
                    s.media_type = VIDEO_MEDIA;
                    s.still = true;
                    s.play = _play_generation;
                    // As the recording says it is there, which may not be what live is, or what the last still was.
                    if(bt.has_key("video_codec_name"))
                    {
                        auto codec_parameters = bt.has_key("video_codec_parameters") ? bt["video_codec_parameters"].get_string() : string();
                        s.format = _make_video_format(str_to_encoding(bt["video_codec_name"].get_string()), codec_parameters);
                    }

                    // result here is a future, and we COULD call .get() on it to block until the frame is processed.
                    auto result = this->_process_q.post(s);
                }
            }
        }    
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }
}

void pipeline_state::_entry_point()
{
    // Only skip displaying a decoded frame when it is meaningfully behind the
    // newest sample the source has delivered. The old policy (skip whenever the
    // queue depth was >= 2) discarded frames on any transient burst — RTSP
    // packets arriving in clumps, playback fetch bursts — even though the
    // pipeline wasn't actually behind. Sized above the presentation buffer's
    // capacity (PRESENTATION_MAX_QUEUE frames) so this never discards a frame
    // the pacer could still present on time.
    static const int64_t MAX_DISPLAY_LAG_MS = 500;

    _running = true;
    while(this->_running)
    {
        auto maybe_sample = this->_process_q.poll(std::chrono::milliseconds(100));
        if(!maybe_sample.is_null())
        {
            if(maybe_sample.raw().first.media_type == VIDEO_MEDIA)
            {
                _last_video_sample.set_value(maybe_sample.value().first);

                int tries = (maybe_sample.raw().first.still) ? 10 : 1;
                if(!_choose_video_decoder(maybe_sample.raw().first))
                    tries = 0;

                auto m = maybe_sample.raw().first.buffer.map(r_gst_buffer::MT_READ);

                while(tries > 0)
                {
                    _video_decoder.raw().attach_buffer(m.data(), m.size());

                    r_av::r_codec_state decode_state = r_av::R_CODEC_STATE_INITIALIZED;

                    decode_state = _video_decoder.raw().decode();

                    if(decode_state == r_av::R_CODEC_STATE_HAS_OUTPUT)
                    {
                        tries = 0;
                        _last_picture_ms.store(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());

                        // If we are behind, drop the frame here (stills always display)
                        const auto& s = maybe_sample.raw().first;
                        int64_t display_lag_ms = _last_v_pts - s.pts;

                        if(s.still || display_lag_ms <= MAX_DISPLAY_LAG_MS)
                        {
                            uint16_t input_width = _video_decoder.raw().input_width();
                            uint16_t input_height = _video_decoder.raw().input_height();
                            uint16_t dest_width, dest_height;

                            aspect_correct_video_dimensions(
                                input_width,
                                input_height,
                                _w,
                                _h,
                                dest_width,
                                dest_height
                            );

                            // Use PTS directly - it should already be absolute from the sample callback

                            static int decode_log_count = 0;
                            if (decode_log_count++ < 5)
                            {
                                R_LOG_INFO("Decoding video frame: stream=%s, input=%dx%d, dest=%dx%d, pts=%lld",
                                    _si.name.c_str(), input_width, input_height, dest_width, dest_height, s.pts);
                            }

                            // NV12 when the renderer converts it on the GPU (even
                            // dimensions; see pipeline_host::nv12_textures). Otherwise
                            // BGRA, which matches SDL_PIXELFORMAT_ARGB8888 on
                            // little-endian: B G R A bytes = ARGB8888.
                            bool nv12 = _ph->nv12_textures() && dest_width >= 2 && dest_height >= 2;
                            if(nv12)
                            {
                                dest_width &= ~1;
                                dest_height &= ~1;
                            }
                            auto decoded_frame = _video_decoder.raw().get(nv12 ? AV_PIX_FMT_NV12 : AV_PIX_FMT_BGRA, dest_width, dest_height, 1);

                            static int pixel_log_count = 0;
                            if (decoded_frame && pixel_log_count++ < 5)
                            {
                                const uint8_t* data = decoded_frame->data();
                                R_LOG_INFO("Decoded frame data: size=%zu, first_pixels: B=%d G=%d R=%d A=%d",
                                    decoded_frame->size(), data[0], data[1], data[2], data[3]);
                            }

                            _ph->post_video_frame(
                                _si.name,
                                decoded_frame,
                                nv12,
                                dest_width,
                                dest_height,
                                input_width,
                                input_height,
                                s.pts,
                                s.play
                            );
                        }
                    }

                    --tries;
                }
            }
            maybe_sample.raw().second.set_value(true);
        }
    }
}