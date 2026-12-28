
#ifndef __vision_frame_h
#define __vision_frame_h

#include <memory>
#include <vector>
#include <cstdint>
#include <chrono>

namespace vision
{

struct frame
{
    std::shared_ptr<std::vector<uint8_t>> buffer;
    bool nv12 {false};  // buffer is NV12 (see pipeline_host::nv12_textures), else BGRA
    uint16_t w;
    uint16_t h;
    uint16_t original_w;
    uint16_t original_h;
    int64_t pts;  // Presentation timestamp
    uint32_t play {0};       // the play it's from (pipeline_state::play_generation); 0 for a poster
    bool recorded {false};   // from a recording (playing, a still from the timeline, or a poster), not live
    std::chrono::steady_clock::time_point arrival; // when it reached post_video_frame
};

}

#endif
