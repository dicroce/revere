#ifndef __r_vss_r_playback_restream_h
#define __r_vss_r_playback_restream_h

// Recorded video over RTSP: the mounts that play a camera's recording back, at
// <camera>_<start>_<end>. They read storage only, so they don't depend on the
// camera being connected: a camera that is offline (or between reconnects)
// plays its recording back like any other.

#include "r_vss/r_recording_context.h"
#include "r_vss/r_query.h"
#include "r_disco/r_camera.h"
#include "r_disco/r_devices.h"
#include "r_pipeline/r_stream_info.h"
#include "r_utils/r_blocking_q.h"
#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
R_THIRD_PARTY_HEADERS_BEGIN
#include <gst/rtsp-server/rtsp-server.h>
R_THIRD_PARTY_HEADERS_END
#include <atomic>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace r_vss
{

// One viewer's playback session. Its media owns it (deleted when the media
// is): the thread that reads storage for it is joined before it goes, and holds
// no reference of its own.
struct playback_restreaming_state
{
    playback_restreaming_state(const std::string& top_dir, r_disco::r_devices& devices)
        : top_dir(top_dir)
        , devices(devices)
        , video_samples(PLAYBACK_RESTREAM_MAX_QUEUE_SIZE)
        , audio_samples(PLAYBACK_RESTREAM_MAX_QUEUE_SIZE)
    {}

    GstRTSPMedia* media {nullptr};
    // The mount the session came from (a ref on mounts, released at cleanup): removed with the session, if it is still
    // the one at url.
    GstRTSPMountPoints* mounts {nullptr};
    GstRTSPMediaFactory* factory {nullptr};
    std::string url;
    std::string top_dir;
    r_disco::r_devices& devices;

    std::string friendly_name;
    std::chrono::system_clock::time_point start_time;
    std::chrono::system_clock::time_point end_time;
    std::chrono::system_clock::time_point query_start;
    std::chrono::system_clock::time_point query_end;
    std::string camera_id;
    r_utils::r_nullable<int64_t> first_ts;

    contents con;
    std::chrono::milliseconds playback_duration {0};

    bool has_audio {false};
    std::string video_codec_name;
    std::string video_codec_parameters;
    std::string audio_codec_name;
    std::string audio_codec_parameters;
    r_pipeline::r_encoding video_encoding;
    r_utils::r_nullable<r_pipeline::r_encoding> maybe_audio_encoding;
    // Each 5s fetch starts at the keyframe BEFORE its query start, so
    // consecutive chunks overlap; these track the newest posted ts per stream
    // so the overlap isn't re-posted (re-posting rewound the client's timeline
    // by up to a GOP at every chunk boundary).
    int64_t last_posted_v_ts {-1}; // stored ts are epoch ms, always positive
    int64_t last_posted_a_ts {-1};
    // Start of the recording segment holding (or following) start_time. The
    // first fetch's keyframe-before lookup can reach back across a gap into the
    // previous segment; frames older than this are dropped so the stream
    // doesn't open with that segment's tail followed by a gap-long pause.
    int64_t min_ts {0};
    // Bounded queues - drop oldest frames when full to prevent memory exhaustion
    r_utils::r_blocking_q<struct _frame_context> video_samples;
    r_utils::r_blocking_q<struct _frame_context> audio_samples;
    std::thread playback_thread;
    // Set before the thread starts; cleared by the thread at the range's end,
    // or by the media's cleanup to stop it.
    std::atomic<bool> running {false};

    GstElement* v_appsrc {nullptr};
    GstElement* a_appsrc {nullptr};

    // The reader's last fetch: whether it stayed on its window (nothing was recorded past it), and the newest frame
    // recorded when it began (epoch ms, < 0 for none). See playback_reader_fetches().
    bool stayed {false};
    int64_t recorded_at_fetch_ms {-1};
};

// Of `cameras`, the one a playback URL names: `name` is its friendly name as
// friendly_mount_path() writes it, less the leading "/".
R_API r_utils::r_nullable<r_disco::r_camera> playback_camera(const std::vector<r_disco::r_camera>& cameras, const std::string& name);

// Mounts `url` to play camera_id's recording from start_ts to end_ts (epoch
// ms), from storage under top_dir. False, with nothing mounted, when nothing is
// recorded in that range, or nothing with a picture. Throws when the recording can't be read. The mount
// goes when a session played from it ends (each playback URL is mounted again by
// the next request for it: r_stream_keeper's OPTIONS handler), or, if no session
// ever uses it, UNUSED_PLAYBACK_MOUNT_MS after it was made: each call first
// removes those. now_ms (playback_mount_clock_ms(); < 0 for now) is for tests.
R_API bool add_playback_mount(GstRTSPMountPoints* mounts, const std::string& url, const std::string& top_dir, r_disco::r_devices& devices,
                              const std::string& camera_id, uint64_t start_ts, uint64_t end_ts, int64_t now_ms = -1);

// A playback mount no session has used goes this long after it was made.
enum { UNUSED_PLAYBACK_MOUNT_MS = 60000 };

// The clock playback mounts are timed by (steady, ms).
R_API int64_t playback_mount_clock_ms();

// Removes the playback mounts on mounts that no session has used and that were
// made UNUSED_PLAYBACK_MOUNT_MS or more before now_ms, unless a newer mount has
// taken the URL; how many it removed.
R_API size_t remove_unused_playback_mounts(GstRTSPMountPoints* mounts, int64_t now_ms);

// The playback sessions alive in this process: each from its media's configure
// until its reader is joined and it is freed.
R_API size_t playback_sessions_alive();

// Ends what is open on server before its loop stops: closes its clients and
// sessions, as their leaving would, then waits up to wait_ms for the playback
// sessions to go. A session still open when the loop stops is never closed, and
// its reader goes on reading storage (through its r_devices) after whatever
// stopped the server has moved on. The loop must still be running; not for the
// loop's own thread. True when no playback session is left.
R_API bool end_rtsp_sessions(GstRTSPServer* server, int wait_ms);

// How long a session's reader waits before its next fetch, in ms: nothing when
// the last fetch posted frames, or when something is recorded at or after its
// window's end (newest_recorded_ms: the newest frame recorded, epoch ms, < 0 for
// none), so a gap in the recording is still crossed at once. With nothing
// recorded past the window there is nothing more to read until more is recorded:
// the reader waits PLAYBACK_READER_IDLE_MS, rather than fetching again and again
// without a pause.
enum { PLAYBACK_READER_IDLE_MS = 50 };
R_API int playback_reader_wait_ms(size_t posted, std::chrono::system_clock::time_point window_end, int64_t newest_recorded_ms);

// Whether a reader fetches now. After a fetch that stayed on its window, the
// next can find nothing new until more is recorded: it fetches only once the
// newest frame recorded (newest_recorded_ms) is later than it was at that fetch
// (recorded_at_fetch_ms). Waiting for more to be recorded then costs a look at
// the newest frame's time, not a read of the newest GOP every time.
R_API bool playback_reader_fetches(bool stayed, int64_t newest_recorded_ms, int64_t recorded_at_fetch_ms);

// How many fetches the readers of this process have made (for tests).
R_API size_t playback_fetches_made();

// A reader's fetch covers PLAYBACK_READER_WINDOW_S of the recording.
enum { PLAYBACK_READER_WINDOW_S = 5 };

// The window a reader fetches next, after the one from start to end.
// newest_posted_ms is the newest video frame it has posted and newest_recorded_ms
// the newest frame recorded when that fetch began (epoch ms, < 0 for none). With
// something recorded at or after the window's end, the window is done: the next
// one follows it. Otherwise more may yet be recorded in it, so the reader stays
// on it, from the newest frame it posted (only that frame's GOP is read again).
// It used to move on whatever it found, and once past the newest frame nothing
// recorded later was ever read: playback that had caught up with a camera still
// recording stopped there.
R_API std::pair<std::chrono::system_clock::time_point, std::chrono::system_clock::time_point>
playback_next_window(std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end,
                     int64_t newest_posted_ms, int64_t newest_recorded_ms);

}

#endif
