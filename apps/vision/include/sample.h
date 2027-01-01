
#ifndef __vision_sample_h
#define __vision_sample_h

#include "r_pipeline/r_gst_buffer.h"
#include "r_pipeline/r_stream_info.h"
#include "r_av/r_format_decoder.h"
#include <memory>

namespace vision
{

struct sample final
{
    r_pipeline::r_media media_type;
    r_pipeline::r_gst_buffer buffer;
    bool still {false};
    int64_t pts {0}; // absolute ms (stream start + sample pts); a still's is the time it was recorded, 0 when unknown
    uint32_t play {0}; // the play it came in (pipeline_state::play_generation)
    // What it has to be decoded as. It goes with the sample because samples of the last stream can still be waiting when
    // the next one, in another codec, begins. Null when a recording doesn't say: then as the sample before it.
    std::shared_ptr<const r_av::r_video_format> format;
};

}

#endif
