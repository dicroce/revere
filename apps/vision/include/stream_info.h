
#ifndef __vision_stream_info_h
#define __vision_stream_info_h

#include <string>
#include "r_utils/r_nullable.h"
#include "layouts.h"

namespace vision
{

struct stream_info
{
    std::string name;
    std::string rtsp_url;
    std::string camera_id;
    bool do_motion_detection;
};

// The address a camera's recordings are played from. A pane in a grid can show the camera's smaller stream live, at
// "<address>/sub", but there is one recording for both, at the camera's own address.
inline std::string recorded_stream_url(const std::string& rtsp_url)
{
    static const std::string SMALLER = "/sub";
    const auto host = rtsp_url.find("://");
    const auto path = rtsp_url.find('/', host == std::string::npos ? 0 : host + 3);
    // Not a camera that is itself called "sub".
    if(path == std::string::npos || rtsp_url.size() <= path + SMALLER.size() ||
       rtsp_url.compare(rtsp_url.size() - SMALLER.size(), SMALLER.size(), SMALLER) != 0)
        return rtsp_url;
    return rtsp_url.substr(0, rtsp_url.size() - SMALLER.size());
}

}

#endif
