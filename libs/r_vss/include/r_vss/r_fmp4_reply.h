#ifndef __r_vss_r_fmp4_reply_h
#define __r_vss_r_fmp4_reply_h

// What /transcode_fmp4 answers when the storage read is refused (r_storage_file_reader::query).

#include "r_vss/r_fmp4_window.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_http/r_server_response.h"
#include "r_http/r_http_exception.h"
#include "r_utils/r_string_utils.h"

namespace r_vss
{

// A window ending this close to now is a live view's, for the replies below. Wider than FMP4_LIVE_SLACK_MS: the web
// player's live windows end at the newest recorded frame, which trails the clock.
constexpr int64_t FMP4_LIVE_WAIT_SLACK_MS = 60000;

// The storage read of one request (read_fmp4_window). false: nothing to build, send refusal:
//  - all requests together hold too much (the shared budget): 503, try again;
//  - the key frame is too far back, live: an empty reply marked X-Revere-Wait, as for a window with no whole GOP yet.
//    The next key frame ends the wait, so the player keeps asking and does not count it as a failure;
//  - the same in the past, where waiting changes nothing: 400.
template<typename stopping_t, typename read_t>
bool read_fmp4_or_refuse(const r_utils::r_socket_base& conn, const stopping_t& stopping, int64_t start_ms, int64_t end_ms, int64_t now_ms,
                         bool passthrough, r_fmp4_window& w, std::vector<uint8_t>& buffer, r_http::r_server_response& refusal, const read_t& read)
{
    try
    {
        buffer = read_fmp4_window(conn, stopping, start_ms, end_ms, now_ms, passthrough, w, read);
        return true;
    }
    catch(const r_storage::r_storage_busy_exception& ex)
    {
        refusal = r_http::r_server_response(r_http::response_service_unavailable, "text/plain");
        refusal.add_additional_header("Retry-After", "1");
        refusal.set_body(std::string(ex.what()));
    }
    catch(const r_storage::r_storage_too_large_exception& ex)
    {
        if(end_ms < now_ms - FMP4_LIVE_WAIT_SLACK_MS)
            R_STHROW(r_http::r_http_400_exception, ("%s", ex.what()));
        refusal = r_http::r_server_response(r_http::response_ok, "video/mp4");
        refusal.add_additional_header("X-Revere-Next-Start", r_utils::r_string_utils::int64_to_s(w.start_ms));
        refusal.add_additional_header("X-Revere-Wait", "key-frame");
    }
    return false;
}

}

#endif
