#ifndef _r_vss_r_talk_audio_h
#define _r_vss_r_talk_audio_h

#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace r_vss
{

// Talking to a camera: the audio a person sends, made into what the camera's ONVIF backchannel takes.

// G.711 (ITU-T G.711): one 16-bit linear sample as mu-law (PCMU) or A-law (PCMA).
R_API uint8_t linear_to_ulaw(int16_t sample);
R_API uint8_t linear_to_alaw(int16_t sample);

// The backchannel a camera offers: the audio track its DESCRIBE answer marks sendonly (sent by us, played by the
// camera) once asked with "Require: www.onvif.org/ver20/backchannel".
struct r_backchannel_track
{
    std::string control;    // the track's own address, for SETUP
    int payload_type {0};
    std::string codec;      // "PCMU" or "PCMA"
    int rate {8000};
    // The packet time the camera asks for (its a=ptime, within a=maxptime), in ms: 20 when it names none. A whole number
    // of 10 ms, from 10 to 60.
    int ptime_ms {20};
};

// The backchannel track in a DESCRIBE answer, base_url the answer's Content-Base (or the address described) for a
// relative control. Null when there's no sendonly audio track in a codec we can send (PCMU, then PCMA, at any rate
// the SDP names; a static payload type 0 or 8 without an rtpmap is PCMU or PCMA at 8000).
R_API r_utils::r_nullable<r_backchannel_track> pick_backchannel_track(const std::string& sdp, const std::string& base_url);

// A person's audio as backchannel payloads: decoded, resampled to the track's rate, mono, and G.711-encoded, in
// payloads of ptime_ms (20 unless the track asks otherwise). One thread at a time.
class r_talk_encoder final
{
public:
    // codec and rate as the track names them ("PCMU" or "PCMA"). Throws for any other codec.
    R_API r_talk_encoder(const std::string& codec, int rate, int ptime_ms = 20);
    r_talk_encoder(const r_talk_encoder&) = delete;
    r_talk_encoder& operator=(const r_talk_encoder&) = delete;
    R_API ~r_talk_encoder() noexcept;

    // Input audio, in one of:
    //   "opus": one Opus packet (RTP payload) as WebRTC sends it, rate 48000 (rate is ignored);
    //   "s16le": 16-bit little-endian mono samples at rate.
    // Returns false (and keeps nothing) for another codec, a bad rate, or data the decoder refuses.
    R_API bool push(const std::string& input_codec, int rate, const uint8_t* data, size_t size);

    // The whole payloads made so far, oldest first.
    R_API std::vector<std::vector<uint8_t>> take();

    // Samples in one payload: ptime_ms at the track's rate.
    size_t samples_per_payload() const { return _samples_per_payload; }

    // Whether we can send codec on a backchannel.
    R_API static bool can_send(const std::string& codec);

    struct impl;

private:
    std::unique_ptr<impl> _impl;
    size_t _samples_per_payload {160};
};

}

#endif
