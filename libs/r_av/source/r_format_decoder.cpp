#include "r_av/r_format_decoder.h"
#include "r_utils/r_exception.h"

using namespace r_av;
using namespace std;

r_format_decoder::r_format_decoder(r_hw_accel (*accel_for)(AVCodecID)) :
    _accel_for(accel_for)
{
}

r_format_decoder::~r_format_decoder() = default;

bool r_format_decoder::use(const r_video_format& format)
{
    if(_decoder && format.codec_id == _codec_id)
        return false;

    // The old one goes first: a graphics card can be short of room for two.
    _decoder.reset();
    auto fresh = make_unique<r_video_decoder>(format.codec_id, _accel_for(format.codec_id));
    fresh->set_extradata(format.extradata);
    _decoder = std::move(fresh);
    _codec_id = format.codec_id;
    return true;
}

r_video_decoder& r_format_decoder::raw()
{
    if(!_decoder)
        R_THROW(("No decoder yet."));
    return *_decoder;
}
