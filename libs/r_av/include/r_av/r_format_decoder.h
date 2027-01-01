#ifndef r_av_r_format_decoder_h
#define r_av_r_format_decoder_h

#include "r_av/r_hw_accel.h"
#include "r_av/r_video_decoder.h"
#include "r_utils/r_macro.h"
#include <cstdint>
#include <memory>
#include <vector>

namespace r_av
{

// What a decoder is made for: the codec, and the parameter sets its stream's description gives (Annex-B, may be empty).
struct r_video_format
{
    AVCodecID codec_id {AV_CODEC_ID_NONE};
    std::vector<uint8_t> extradata;
};

// The decoder for pictures that don't all have the same codec. A camera's two streams often don't (H.265 on the main
// one, H.264 on the smaller), and its recording holds both once "Record from" has been changed. For one thread.
class r_format_decoder final
{
public:
    // accel_for: the hardware to decode a codec with (tests: none).
    R_API explicit r_format_decoder(r_hw_accel (*accel_for)(AVCodecID) = r_find_best_hw_accel);
    R_API ~r_format_decoder();

    R_API r_format_decoder(const r_format_decoder&) = delete;
    R_API r_format_decoder& operator=(const r_format_decoder&) = delete;

    // Before each picture: true when that needed another decoder, the first included. Only the codec counts. The same
    // codec in another size or with other parameters keeps its decoder, because Revere repeats the parameter sets in
    // front of every key frame. The next picture must then be a key frame, as the first of a stream or a still is.
    // Throws when there's no decoder for the codec, and has none then.
    R_API bool use(const r_video_format& format);

    // The one use() chose last. Throws when it has none.
    R_API r_video_decoder& raw();

private:
    r_hw_accel (*_accel_for)(AVCodecID);
    AVCodecID _codec_id {AV_CODEC_ID_NONE};
    std::unique_ptr<r_video_decoder> _decoder;
};

}

#endif
