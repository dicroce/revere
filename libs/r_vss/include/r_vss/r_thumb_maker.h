#ifndef __r_vss_r_thumb_maker_h
#define __r_vss_r_thumb_maker_h

#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include "r_vss/r_live_key_frame.h"
#include "r_storage/r_thumb_storage_file.h"
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace r_vss
{

// A camera the maker keeps a strip for: its id, and where its recording is.
struct r_thumb_camera
{
    std::string camera_id;
    std::string record_file_path;
};

// A camera's recording as a strip is sized from it: its file's size, and the times of its oldest and newest frames
// (ms; 0 while it has none).
struct r_thumb_recording
{
    uint64_t file_bytes {0};
    int64_t oldest_ms {0};
    int64_t newest_ms {0};
};

// What the maker asks of the recorder.
struct r_thumb_maker_deps
{
    // The cameras recording now.
    std::function<std::vector<r_thumb_camera>()> cameras;
    // A camera's newest key frame as its stream delivered it; null while it has none.
    std::function<r_utils::r_nullable<r_live_key_frame>(const std::string& camera_id)> key_frame;
    // That key frame as a small WebP (one frame decoded, in software); empty when it can't be made.
    std::function<std::vector<uint8_t>(const r_live_key_frame&)> encode;
    // A camera's recording file and the span of video in it. Not cheap (the file's index is read): asked now and then.
    std::function<r_thumb_recording(const std::string& camera_id)> recording;
    // The bytes a second the camera's stream is bringing now, measured over a few seconds; 0 while that isn't known.
    std::function<int64_t(const std::string& camera_id)> bitrate;
    // The disk a path is on: its size and its free space, in bytes.
    std::function<void(const std::string& path, uint64_t& size, uint64_t& free)> disk;
    // Now, in ms. Any clock that only goes forward.
    std::function<int64_t()> now_ms;
    // Optional, for the tests: told as a bigger or smaller strip's file is about to be allocated, with no lock held.
    std::function<void(const std::string& camera_id)> on_making;
    // Optional, for the tests: told as a camera's strip is said to have stopped (with why), and again, with an empty
    // why, as it keeps a picture again (STALL_MS).
    std::function<void(const std::string& camera_id, const std::string& why)> on_stall;
};

// Keeps every recording camera's thumbnail strip (r_storage/r_thumb_storage_file.h): one small picture per camera every
// THUMB_INTERVAL_S, from the newest key frame the camera's stream delivered. One thread for all the cameras, apart from
// the streams' own: a picture is one frame's decode, and the streams never wait for it. A camera whose strip can't be
// written (a full disk) is left alone for a while and tried again; it never stops the others.
//
// A camera with no strip (a new camera, or a recorder just upgraded) gets one at once, allocated whole, and only when
// the disk keeps MARGIN_BYTES free after it. With less room
// the camera has no strip (its thumbnails are read from the recording as before), one line says so, and it is looked at
// again after RECHECK_MS.
//
// How big a strip is:
//  - A camera set up or given a new retention in a dialog (or by the API's equal) has its strip made there, with its
//    recording file, for the days asked for: the dialog shows the two as one size, and that is the room taken
//    (r_storage_ops.h allocate_camera_strip). The maker finds that strip and writes into it. What follows is for a
//    camera that has none: one from before strips were kept, or one whose strip couldn't be made then.
//  - It starts at STARTER_DAYS of pictures, whatever the camera: nothing is known of its recording yet, and a stream's
//    first seconds (which begin with a key frame) say nothing true of its bitrate.
//  - A recording that has filled (it is writing over its oldest video: its oldest frame moves on between two looks)
//    holds exactly the span from its oldest frame to its newest. Its strip is for that span. This is every camera of
//    a recorder that has run for a while, a just-upgraded one included, within minutes, and no bitrate is needed.
//  - A recording that hasn't filled yet (a new camera) is sized from the file's size over the camera's mean bitrate,
//    the maker's own mean over at least SAMPLE_MS of recording. A quiet ten minutes would still read low, so this
//    estimate is never more than ESTIMATE_MAX_DAYS (and never less than the span the recording already holds). Only a
//    strip still at its starting size is sized this way: once sized, an estimate never moves it again.
//  - When such a recording later fills, its real span is known, and a strip more than RESIZE_FACTOR off it is put right.
//  A strip is only made again when it is more than RESIZE_FACTOR off, either way, and when the disk has the room (the
//  old strip's room counted). The newest CARRY_MAX pictures (a day's) go over into the new one; older ones are lost,
//  and the timeline reads those from the recording. After one, the size is left alone for RECHECK_MS.
//
// A camera's strip is closed the moment the recorder says so (release): whatever stops a camera's stream may delete or
// move its files next, and an open file can't be deleted on Windows. A release waits for the one step the maker is at
// with a camera, and no step is long: a picture's decode; or, of making a strip again, reading the pictures to carry
// and deleting the old strip, or writing them into the new one. Allocating the new strip is what takes the time (most
// of a second for a big one), so that is done with no lock held, under a name of the maker's own (making_path), and the
// file takes the strip's name only if its camera wasn't released meanwhile.
//
// The bitrate samples of a camera whose stream stops are kept for SAMPLES_KEEP_MS, so a camera that reconnects now
// and then still comes to its ten minutes. A stream's first SAMPLE_EVERY_MS aren't sampled.
class r_thumb_maker final
{
public:
    static constexpr int64_t INTERVAL_MS = r_storage::THUMB_INTERVAL_S * 1000;
    // After a strip couldn't be opened or written, how long its camera is left alone.
    static constexpr int64_t RETRY_AFTER_MS = 10 * 60 * 1000;
    static constexpr int64_t TICK_MS = 2000;
    // The free space left on the disk after a strip is made. A set amount, not a share of the disk: a recorder whose
    // recordings are allocated whole fills its disk by design, and has only a few GB free however large the disk is.
    static constexpr uint64_t MARGIN_BYTES = 2ULL * 1024 * 1024 * 1024;
    // A camera that got no strip for want of room is looked at again after this long.
    static constexpr int64_t RECHECK_MS = 24LL * 60 * 60 * 1000;

    // The camera's bitrate is sampled this often, and a mean of at least this long sizes a strip.
    static constexpr int64_t SAMPLE_EVERY_MS = 10 * 1000;
    static constexpr int64_t SAMPLE_MS = 10 * 60 * 1000;
    static constexpr int64_t SAMPLES_MIN = 30;
    // The recording is looked at this often for the first WATCH_CLOSELY_MS a camera is known, and this often after.
    static constexpr int64_t WATCH_MS = 60 * 1000;
    static constexpr int64_t WATCH_CLOSELY_MS = 2 * SAMPLE_MS;
    static constexpr int64_t SETTLED_WATCH_MS = 60 * 60 * 1000;
    // A new strip is for this many days of pictures, until its camera's recording says more.
    static constexpr double STARTER_DAYS = 1.0;
    // When a strip is made again, this many of its newest pictures go over into the new one: a day's. They are held in
    // memory meanwhile (about 34 MB at the budgeted size).
    static constexpr size_t CARRY_MAX = 86400 / r_storage::THUMB_INTERVAL_S;
    // How long the bitrate samples of a camera whose stream stopped are kept for its return.
    static constexpr int64_t SAMPLES_KEEP_MS = 60 * 60 * 1000;
    // A strip sized from an estimate (a recording that hasn't filled) is for at most this many days.
    static constexpr double ESTIMATE_MAX_DAYS = 15.0;
    // A strip this many times bigger or smaller than its filled recording's span is made again.
    static constexpr double RESIZE_FACTOR = 1.5;
    // A strip file that can't be opened this many times running is deleted and made again.
    static constexpr int OPEN_FAILURES_MAX = 3;
    // A camera whose stream goes on bringing new key frames, but whose strip has kept no picture for this long, is
    // said to have stopped (a warning, with why its last picture wasn't kept), and said again once one is kept.
    static constexpr int64_t STALL_MS = 2 * 60 * 1000;

    // The room a disk of `disk_size` bytes must have free for a strip of `strip_bytes` to be made on it.
    R_API static uint64_t room_needed(uint64_t strip_bytes);

    // The days a camera's strip should be for, or 0 while that can't be said yet (see the rule above). `span_days`: the
    // recording's oldest frame to its newest. `mean_bps` over `sampled_ms` and `samples`: the maker's own measure.
    R_API static double strip_days(bool filled, double span_days, uint64_t file_bytes, double mean_bps, int64_t sampled_ms, int64_t samples);

    // Whether a strip of `strip_blocks` is the wrong size for a filled recording that holds `span_days`.
    R_API static bool wrong_size(uint32_t strip_blocks, double span_days);

    // The name a strip being made again is allocated under, before it takes the strip's own.
    R_API static std::string making_path(const std::string& thumb_path);

    R_API explicit r_thumb_maker(r_thumb_maker_deps deps);
    R_API ~r_thumb_maker() noexcept;

    r_thumb_maker(const r_thumb_maker&) = delete;
    r_thumb_maker& operator=(const r_thumb_maker&) = delete;

    R_API void start();
    R_API void stop();

    // One look at every camera: makes the pictures that are due. Returns how many it wrote. What the thread runs each
    // tick; public for the tests.
    R_API size_t run_once();

    // The camera's strip is closed now, before this returns, and what is known of the camera is dropped (but for its
    // bitrate samples, kept a while): its stream has stopped (suspended, removed, changed), and its files may be
    // deleted, moved or made again next. The pass under way leaves the camera alone; a camera still recording, or
    // recording again, is picked up afresh at the next pass. Any thread. Not to be called holding a lock the maker's
    // deps take.
    R_API void release(const std::string& camera_id);

    // Whether the camera's strip is open here (for the tests).
    R_API bool has_open(const std::string& camera_id);

    // The days of video the camera's recording holds, once it has filled (see above); 0 while that isn't known. What
    // the camera's other picture file is sized from (r_event_pictures.h). Any thread.
    R_API double recording_days(const std::string& camera_id);

private:
    struct camera_state
    {
        std::unique_ptr<r_storage::r_thumb_storage_file> file;
        std::string thumb_path;
        int64_t last_try_ms {-1};     // when a picture was last due and looked at (the first time: set back by its spread)
        int64_t retry_at_ms {0};      // after a failure: not before this
        int open_failures {0};        // times running the file couldn't be opened
        // The recording, as last looked at.
        int64_t watch_at_ms {0};      // the next look
        int64_t first_oldest_ms {0};  // its oldest frame at the first look
        bool filled {false};          // the oldest frame has moved on since: it writes over itself
        double span_days {0.0};
        uint64_t file_bytes {0};
        // The stream's bitrate, sampled.
        int64_t sample_at_ms {0};
        int64_t sample_first_ms {-1};
        double bps_sum {0.0};
        int64_t samples {0};
        // The strip's size is looked at again (made again if wrong) not before this.
        int64_t resize_at_ms {0};
        int64_t since_ms {-1};        // when the camera was first seen
        // Pictures missed while its stream goes on (see STALL_MS).
        int64_t kept_at_ms {-1};      // when a picture was last kept (or the camera first looked at)
        int64_t looked_key_ts {0};    // the key frame the last look was given
        bool keys_moved {false};      // a newer key frame came since the last picture was kept
        std::string why_not;          // why the last picture due wasn't kept
        bool stalled {false};         // said so (and said again once one is kept)
        // The pictures of a strip that was deleted to be made again at another size, when the new one couldn't be
        // made: they go into the strip the camera gets next.
        std::vector<r_storage::r_thumbnail> carry;
    };

    // A strip being made again at another size.
    struct remake
    {
        uint32_t blocks {0};
        uint64_t bytes {0};
        uint64_t old_bytes {0};
        double days {0.0};
        std::vector<r_storage::r_thumbnail> carried;   // the old strip's newest pictures
    };
    struct kept_samples
    {
        double bps_sum {0.0};
        int64_t samples {0};
        int64_t first_ms {-1};
        int64_t at_ms {0};            // when they were put by
    };

    void _loop();
    void _watch(camera_state& st, const std::string& camera_id, int64_t now);
    // Makes the camera's strip at its starting size if the disk has the room. True when the file is there after.
    bool _make(camera_state& st, const std::string& camera_id, int64_t now);
    // Making a strip again, in three steps. Under the lock: whether it is to be, and if so the pictures to carry are
    // read (those up to `upto_ms`) and the old strip is closed and deleted. With no lock: the new one is allocated
    // under making_path; returns why not, or nothing. Under the lock again: it takes the strip's name, is opened, and
    // gets the carried pictures.
    bool _resize_begin(camera_state& st, const std::string& camera_id, int64_t now, int64_t upto_ms, remake& plan);
    std::string _resize_allocate(const std::string& camera_id, const std::string& thumb_path, const remake& plan);
    void _resize_finish(camera_state& st, const std::string& camera_id, const remake& plan);
    static void _drop_carry(camera_state& st);
    // A picture that was due wasn't kept (why), or was (an empty why): says when the strip stops, and goes again.
    void _note_kept(camera_state& st, const std::string& camera_id, int64_t now, const std::string& why);
    void _keep_samples(const std::string& camera_id, const camera_state& st, int64_t now);

    r_thumb_maker_deps _deps;
    // _cameras and _let_go, and every strip file: held for one camera's work at a time, so release waits for no more.
    std::mutex _state_lock;
    std::map<std::string, camera_state> _cameras;
    // How many cameras have had their first look: each takes the next tick of the interval for its later pictures.
    size_t _spread {0};
    // Cameras released since the pass under way took its list: it leaves them alone.
    std::set<std::string> _let_go;
    // The bitrate samples of cameras whose stream stopped a little while ago (under _state_lock).
    std::map<std::string, kept_samples> _kept;
    std::thread _thread;
    std::mutex _lock;
    std::condition_variable _cv;
    bool _running {false};
};

}

#endif
