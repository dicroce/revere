#ifndef __vision_export_progress_h
#define __vision_export_progress_h

#include "r_utils/r_nullable.h"
#include "r_utils/3rdparty/json/json.h"

#include <string>

namespace vision
{

struct export_progress
{
    int percent {0};
    // There is no file, and there won't be one.
    bool failed {false};
};

// Revere's answer to /export_progress. An export that failed is at 100 percent too, and says so in "failed". A Revere that
// was started again meanwhile doesn't know the export any more (404). Null for an answer that says nothing about it.
inline r_utils::r_nullable<export_progress> parse_export_progress(int status, const std::string& body)
{
    r_utils::r_nullable<export_progress> result;
    export_progress p;
    if(status == 404)
    {
        p.failed = true;
        result.set_value(p);
        return result;
    }
    if(status < 200 || status > 299)
        return result;
    auto j = nlohmann::json::parse(body, nullptr, false);
    if(!j.is_object() || !j.contains("percent_complete") || !j["percent_complete"].is_number())
        return result;
    p.percent = j["percent_complete"].get<int>();
    p.failed = j.contains("failed") && j["failed"].is_boolean() && j["failed"].get<bool>();
    result.set_value(p);
    return result;
}

}

#endif
