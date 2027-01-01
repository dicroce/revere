
#ifndef __vision_pipeline_state_h
#define __vision_pipeline_state_h

#include "r_pipeline/r_gst_source.h"
#include "r_utils/r_work_q.h"
#include "r_utils/r_nullable.h"
#include "r_av/r_format_decoder.h"
#include "r_av/r_audio_decoder.h"
#include <SDL.h>
#include <atomic>
#include <mutex>
#include <thread>
#include <chrono>
#include <cstdint>
#include <vector>
#include "stream_info.h"
#include "sample.h"
#include "pipeline_host.h"
#include "configure_state.h"

struct DenoiseState; // rnnoise.h

namespace vision
{

class pipeline_state final
{
public:
    pipeline_state(const stream_info& si, pipeline_host* ph, uint16_t w, uint16_t h, configure_state& cfg_state);
    ~pipeline_state();

    void resize(uint16_t w, uint16_t h);

    void play_live();
    void play();
    // Play the recorded range [start, end). Also used by the gap-skipping
    // auto-advance in pipeline_host, which picks its own range from /contents.
    void play(const std::chrono::system_clock::time_point& start, const std::chrono::system_clock::time_point& end);
    void stop();
    bool running() const {return _source.running();}

    // True when the last play was a recorded range (play()), false for live.
    inline bool is_playback() const {return _playback;}
    inline std::chrono::system_clock::time_point play_start() const {return _play_start;}
    inline std::chrono::system_clock::time_point play_end() const {return _play_end;}
    inline std::chrono::system_clock::duration range_width() const {return _range_end - _range_start;}

    // A new number with every play()/play_live()/stop(), never the same as another
    // pane's, so a caller that released the lock can tell whether the pipe it
    // inspected is still the one it sees, and a picture which play it's from.
    inline uint32_t play_generation() const {return _play_generation.load();}

    inline std::chrono::steady_clock::duration since_play() const {return std::chrono::steady_clock::now() - _last_play_time;}

    inline bool received_frame_since_play() const {return _frames_since_play.load() > 0;}

    // Time since the last video frame arrived from the source, or since play()
    // if none has yet. Used to detect the end of a playback range (no EOS is
    // surfaced by r_gst_source, so the end shows up as the stream going quiet).
    inline std::chrono::milliseconds since_last_video_frame() const
    {
        auto now = std::chrono::steady_clock::now();
        if(_frames_since_play.load() == 0)
            return std::chrono::duration_cast<std::chrono::milliseconds>(now - _last_play_time);
        auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(now.time_since_epoch()).count();
        return std::chrono::milliseconds(now_ms - _last_v_arrival_ms.load());
    }

    // Time since a picture was last decoded, or since the play's first frame if none was yet. It goes on growing when
    // frames arrive that can't be decoded.
    inline std::chrono::milliseconds since_last_picture() const
    {
        auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
        return std::chrono::milliseconds(now_ms - _last_picture_ms.load());
    }

    // The codec of the stream the source plays, as its SDP gives it.
    inline r_pipeline::r_encoding playing_encoding() const {return _playing_encoding.load();}

    // For pipeline_host, under its lock: true once in PLAYBACK_END_STALL_MS, so what it asks the recorder about frames
    // that can't be decoded isn't asked at every look.
    bool codec_check_due();

    // Gap-skip bookkeeping (pipeline_host, under its lock): consecutive
    // auto-advances that made no progress, and where the last one started.
    inline int auto_advance_streak() const {return _auto_advance_streak;}
    inline void set_auto_advance_streak(int n) {_auto_advance_streak = n;}
    inline std::chrono::system_clock::time_point last_auto_advance_pos() const {return _last_auto_advance_pos;}
    inline void set_last_auto_advance_pos(const std::chrono::system_clock::time_point& p) {_last_auto_advance_pos = p;}

    void control_bar(const std::chrono::system_clock::time_point& pos);

    inline std::string name() const {return _si.name;}
    inline std::string url() const {return _si.rtsp_url;}
    // Used from the next play_live() or play() on. Call with the host's lock held, as those are.
    inline void set_url(const std::string& url) {_si.rtsp_url = url;}
    inline uint16_t width() const {return _w;}
    inline uint16_t height() const {return _h;}

    inline bool has_audio() const {return _has_audio;}

    // Following live (play_live), not playback or a still from the timeline.
    inline bool live() const {return _live.load();}
    // The source has delivered video since live started.
    inline bool got_live_sample() const {return _got_live_sample.load();}

    // Fetch the camera's newest recorded key frame from revere, on a thread of
    // its own, and hand it to the host to show until live video arrives.
    void request_poster();
    inline int64_t last_v_pts() const {return _last_v_pts;}
    inline int64_t last_a_pts() const {return _last_a_pts;}

    inline int64_t v_pts_at_check() const {return _v_pts_at_check;}
    inline void set_v_pts_at_check(int64_t v_pts) {_v_pts_at_check = v_pts;}
    inline int64_t a_pts_at_check() const {return _a_pts_at_check;}
    inline void set_a_pts_at_check(int64_t a_pts) {_a_pts_at_check = a_pts;}

    // Before the first frame arrives use a short fuse — a stream that hasn't
    // produced anything in 3 s is almost certainly stuck and should be retried
    // immediately. Once frames are flowing use the original 15 s warmup so a
    // momentary stall doesn't trigger a spurious restart.
    inline bool ready_for_dead_check() const
    {
        auto elapsed = std::chrono::steady_clock::now() - _last_play_time;
        auto threshold = _received_first_frame.load()
            ? std::chrono::seconds(15)
            : std::chrono::seconds(8);
        return elapsed > threshold;
    }

    inline void update_range(std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end)
    {
        _range_start = start;
        _range_end = end;
    }

    bool playing() const
    {
        return _source.running();
    }

    void set_audio_active(bool active)
    {
        _audio_active.store(active);
        if(_sdl_audio_device != 0)
        {
            if(!active)
                SDL_ClearQueuedAudio(_sdl_audio_device);
            SDL_PauseAudioDevice(_sdl_audio_device, active ? 0 : 1);
        }
    }

    void set_volume_gain(float gain)
    {
        float prev = _volume_gain.exchange(gain);
        if(_sdl_audio_device != 0 && prev != gain)
            SDL_ClearQueuedAudio(_sdl_audio_device);
    }

    // Speech noise suppression (rnnoise) on the playing audio. Off by default:
    // it's tuned to keep voices, so non-speech sounds (glass, barking, engines)
    // get suppressed along with the noise.
    void set_denoise(bool on)
    {
        _denoise.store(on);
    }
    
    inline std::chrono::system_clock::time_point get_last_control_bar_pos() const 
    {
        return _last_control_bar_pos;
    }

    // Where the next play() starts from. Pause sets this to the time of the
    // frame left on screen so Resume (Play) continues from exactly there.
    inline void set_last_control_bar_pos(const std::chrono::system_clock::time_point& pos)
    {
        _last_control_bar_pos = pos;
    }

private:
    // Adds Revere's RTSP credential for url's host (revere_api.h), if available.
    void _add_rtsp_credentials(std::vector<r_pipeline::r_arg>& arguments, const std::string& url);

    void _forget_sound();
    void _entry_point();
    void _poster_entry_point(std::string revere_ip, uint16_t w, uint16_t h);

    stream_info _si;
    pipeline_host* _ph;
    uint16_t _w;
    uint16_t _h;
    r_pipeline::r_gst_source _source;
    bool _running;
    std::thread _process_th;
    r_utils::r_work_q<sample, bool> _process_q;
    r_utils::r_nullable<sample> _last_video_sample;
    // The decode thread's alone. Live and the recording can differ in their codec, and so can two parts of the
    // recording (the camera's main and smaller stream), so each sample says what it is (sample::format).
    r_av::r_format_decoder _video_decoder;
    // Before a sample is decoded: false when there's no decoder for it.
    bool _choose_video_decoder(const sample& s);
    std::shared_ptr<const r_av::r_video_format> _no_decoder_for;
    // The format of the stream the source plays, made again when its SDP says something else. The video callback's alone.
    std::shared_ptr<const r_av::r_video_format> _stream_format;
    r_pipeline::r_encoding _stream_encoding {};
    std::string _stream_codec_parameters;
    std::atomic<r_pipeline::r_encoding> _playing_encoding {r_pipeline::H264_ENCODING};
    r_utils::r_nullable<r_av::r_audio_decoder> _audio_decoder;
    SDL_AudioDeviceID _sdl_audio_device;
    std::atomic<float> _volume_gain;
    std::atomic<bool> _audio_active;

    // Denoise state; everything but the two atomics is touched only on the
    // audio callback thread (and the destructor, after the source stops).
    void _denoise_and_queue(const std::vector<uint8_t>& pcm_flt_mono, float gain);
    std::atomic<bool> _denoise {false};
    std::atomic<bool> _denoise_reset {false}; // set on play/seek: don't smear old noise estimate into new position
    bool _denoise_was_on {false};
    DenoiseState* _denoise_state {nullptr};
    std::vector<float> _denoise_in;   // 48 kHz mono, scaled to S16 range, awaiting a full rnnoise frame
    std::vector<float> _denoise_frame;
    std::vector<int16_t> _denoise_out; // S16 stereo for SDL
    bool _has_audio;
    std::atomic<bool> _received_first_frame;
    std::atomic<bool> _live {false};
    std::atomic<bool> _got_live_sample {false};
    std::atomic<bool> _closing {false};
    std::thread _poster_th;
    int64_t _last_v_pts;
    int64_t _last_a_pts;

    int64_t _v_pts_at_check;
    int64_t _a_pts_at_check;

    configure_state& _cfg_state;

    std::chrono::system_clock::time_point _last_control_bar_pos;
    std::chrono::system_clock::time_point _range_start;
    std::chrono::system_clock::time_point _range_end;
    std::chrono::steady_clock::time_point _last_play_time;

    // Playback-range / gap-skip state (see is_playback() and friends).
    bool _playback {false};
    std::chrono::system_clock::time_point _play_start;
    std::chrono::system_clock::time_point _play_end;
    std::atomic<uint32_t> _play_generation {0}; // read on the source's thread too
    std::atomic<uint32_t> _frames_since_play {0};
    std::atomic<int64_t> _last_v_arrival_ms {0}; // steady_clock ms, video callback thread
    std::atomic<int64_t> _last_picture_ms {0};   // steady_clock ms, decode thread and a play's first frame
    std::chrono::steady_clock::time_point _last_codec_check;
    int _auto_advance_streak {0};
    std::chrono::system_clock::time_point _last_auto_advance_pos;

    // Pre-decode arrival instrumentation (vision_net log line): measured in the
    // GStreamer video sample callback, before decode and before any vision
    // queueing, so upstream (camera/server/network) delivery jitter can be told
    // apart from jitter added inside vision. Compare against vision_stats
    // arr_jit, which is measured post-decode. Touched only on the callback thread.
    std::chrono::steady_clock::time_point _net_last_arrival;
    int64_t _net_last_pts {0};
    bool _net_have_last {false};
    uint32_t _net_n {0};
    uint32_t _net_nonmono {0};
    double _net_pts_d_sum {0.0};
    int64_t _net_pts_d_min {0};
    int64_t _net_pts_d_max {0};
    double _net_jit_sum {0.0};
    int64_t _net_jit_max {0};
    std::chrono::steady_clock::time_point _net_window_start;
    bool _net_window_started {false};
    // As stream_stats: logged when frames came out of order, else the first window
    // and then one every STATS_HEARTBEAT_SECONDS.
    std::chrono::steady_clock::time_point _net_last_logged;
    bool _net_logged_once {false};

    // TEMP DIAGNOSTIC (vision_pair log line): identify what the buffers in
    // <=2ms pts pairs actually are (SEI-only AU? duplicate picture? slice?).
    // Remove once the upstream timestamp pathology is fixed.
    uint32_t _diag_pair_logs {0};
    size_t _last_buf_size {0};
    std::string _last_nal_types;
    bool _last_buf_key {false};
};

}

#endif
