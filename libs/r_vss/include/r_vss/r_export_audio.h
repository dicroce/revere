#ifndef __r_vss_r_export_audio_h
#define __r_vss_r_export_audio_h

#include "r_av/r_muxer.h"
#include "r_av/r_audio_decoder.h"
#include "r_av/r_audio_encoder.h"
#include "r_utils/r_macro.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace r_vss
{

// A camera's recorded audio in an export. When the file's container can hold the camera's codec, the packets are
// copied as they are. When it can't (G.711 mu-law or A-law in an .mp4 or .mkv, the usual camera audio), they are decoded
// and encoded as AAC at the same rate. When neither works, the export has no audio, and why_dropped() says why: the
// header write would otherwise fail and the export would write nothing.
//
// A pause in G.711 is filled with silence, copied into a .mov or as AAC: what follows would otherwise play too early by
// its length. A .mov holds G.711 as one run of samples without times, and not every player waits for the time of an AAC
// packet.
class r_export_audio final
{
public:
    enum class mode { copy, aac, drop };

    // codec_name and codec_params as stored with the recording; file_name picks the container (by its extension).
    R_API r_export_audio(const std::string& codec_name, const std::string& codec_params, const std::string& file_name);
    R_API r_export_audio(const r_export_audio&) = delete;
    R_API r_export_audio& operator=(const r_export_audio&) = delete;
    R_API ~r_export_audio() noexcept;

    R_API mode what() const { return _mode; }
    R_API const std::string& why_dropped() const { return _why_dropped; }

    // Adds the audio stream (nothing when dropped). Before muxer.open().
    R_API void add_stream(r_av::r_muxer& muxer);

    // The recording's sound begins later than its first picture's piece: G.711 is silent from the export's start on.
    // Before the first write() and picture_at().
    R_API void begins_later();

    // One stored audio packet, ts in milliseconds from the start of the export.
    R_API void write(r_av::r_muxer& muxer, const uint8_t* data, size_t size, int64_t ts_ms);

    // The picture has got to ts_ms, in the same time: asked before each picture is written. When the sound has been away for
    // a while, its silence is written up to shortly before that, so that the file has it beside the picture it belongs to.
    // In one piece where the sound comes back, it would be further from its picture than a player reads ahead.
    R_API void picture_at(r_av::r_muxer& muxer, int64_t ts_ms);

    // The AAC encoder's last samples. Before the muxer is finalized.
    R_API void flush(r_av::r_muxer& muxer);

private:
    std::unique_ptr<r_av::r_audio_encoder> _new_encoder() const;
    void _encode_pending(r_av::r_muxer& muxer, bool pad);
    int64_t _sound_end() const;
    void _silence_to(r_av::r_muxer& muxer, int64_t at_sample);
    void _write(r_av::r_muxer& muxer);

    mode _mode {mode::copy};
    std::string _why_dropped;
    AVCodecID _codec_id {AV_CODEC_ID_NONE};
    int _rate {0};
    int _channels {0};
    bool _fills_pauses {false};                 // copied G.711

    std::unique_ptr<r_av::r_audio_decoder> _decoder;
    std::unique_ptr<r_av::r_audio_encoder> _encoder;
    std::vector<std::vector<float>> _pending;   // decoded samples not yet encoded, per channel
    bool _anchored {false};
    bool _in_pause {false};                     // picture_at() has written silence since the last packet
    int64_t _next_sample {0};                   // the next pending sample's time, in samples from the export's start
    bool _too_much {false};                     // sound is being left out until the export is back in time
    int64_t _packet_end {0};                    // where the last copied packet ends by its own time, in samples
};

// Whether the container a file name's extension picks can hold codec_id: 1 yes, 0 no, -1 not known.
R_API int export_container_holds(const std::string& file_name, AVCodecID codec_id);

}

#endif
