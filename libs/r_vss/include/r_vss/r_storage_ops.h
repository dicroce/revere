#ifndef __r_vss_r_storage_ops_h
#define __r_vss_r_storage_ops_h

#include "r_disco/r_camera.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace r_disco { class r_devices; }

namespace r_vss
{

class r_stream_keeper;

// The operations on a camera's recording files that the desktop's Camera
// properties (Move storage, Change retention) and Repair run, shared with the
// web UI's endpoints. Each runs on the caller's thread, suspends the camera's
// recording while it works, reports progress and a status line through
// r_storage_op, and resumes recording when it ends, whether it succeeded,
// failed or was cancelled.
struct r_storage_op
{
    std::atomic<float> progress {0.f};
    std::atomic<bool> running {false};
    std::atomic<bool> done {false};
    std::atomic<bool> error {false};
    std::atomic<bool> cancel_requested {false};   // honored while waiting, and by the copy in storage_move
    std::atomic<bool> waiting {false};            // for the camera's recording to end; nothing is changed yet
    std::mutex mtx;                               // guards status
    std::string status;

    void set_status(const std::string& s) { std::lock_guard<std::mutex> g(mtx); status = s; }
    std::string get_status() { std::lock_guard<std::mutex> g(mtx); return status; }
};

// Stops a camera's recording for `op` and waits up to `wait` until its files are closed: true. It takes a moment; a disk that
// can't keep up can need a minute, and one that has gone away never ends. `suspend` is r_stream_keeper::suspend for the camera.
// The camera records nothing meanwhile, which op's status says. False when op was cancelled first: it has ended then, with
// nothing changed. Throws what to tell the person when the files aren't closed by then.
R_API bool wait_for_recording_to_end(r_storage_op& op, const std::function<bool(std::chrono::milliseconds wait, const std::function<bool()>& give_up)>& suspend,
                                     std::chrono::milliseconds wait = std::chrono::minutes(5));

// A camera's storage path: record_file_path and motion_detection_file_path
// hold either a full path or, from older versions, a file name in
// <top_dir>/video.
R_API std::string storage_path(const std::string& top_dir, const std::string& file_path);

// The motion ring and analytics metadata files next to a recording; does
// nothing when motion_path exists. Makes what isn't there and leaves what is. When one can't be made, throws with what to
// tell the person, and takes away what it made.
R_API void create_motion_files(const std::string& motion_path);

// The files of a camera being added: its recording, its motion files (none when motion_path is ""), and its pictures for
// `days` of video, which it records without if they can't be made. All or none: when one can't be made, throws with what to
// tell the person adding it. So it does, before it makes any, when a file such a camera has is there already, whosever it is.
R_API void create_camera_files(const std::string& nts_path, int64_t block_size, int64_t blocks, double days, const std::string& motion_path);

// Another camera entry that uses a camera's recording or motion files. Removing a camera keeps its entry, with the paths
// of its files; set up again on its existing recording file, the camera then has a second entry with the same paths.
struct storage_sharing
{
    r_utils::r_nullable<r_disco::r_camera> live;   // one that is added, so it may be recording to them
    r_utils::r_nullable<r_disco::r_camera> old;    // one that isn't added any more
    bool any() const { return !live.is_null() || !old.is_null(); }
};

// Who else, in `all` (every entry, added or not), uses the recording file, its index or the motion file of `camera`.
// Paths are compared as the files they name: a bare name, other slashes, a link and, on Windows and macOS, other case.
R_API storage_sharing files_shared_with(const std::string& top_dir, const std::vector<r_disco::r_camera>& all, const r_disco::r_camera& camera);

// What a person is told about it; each is empty when it has nothing to say.
// Removing the camera: its files are kept, and which entry to forget first to have them deleted.
R_API std::string files_kept_note(const storage_sharing& shared);
// Starting fresh or a new retention: the old entry points at the recordings this deletes; with a live one, why it can't.
R_API std::string files_deleted_note(const storage_sharing& shared);

// What a person is told when deleting the camera's files leaves its recording: added with a name that doesn't end in .nts, it
// is in another file than its path names (r_utils::recording_file), which deleting doesn't know. "" for any other camera.
R_API std::string recording_stays_note(const std::string& top_dir, const r_disco::r_camera& camera);

// Whether a camera's smaller stream may be recorded to its ring's path (<name>_sub.nts, substream_ring_path), and when
// not, what a person is told ("" when it couldn't be found out).
struct substream_file_answer
{
    bool ok {false};
    std::string note;
};

// Not when that file is another entry's recording ("Front door" and a camera "Front door sub"), a recording no entry has any
// more, or the camera's own recording because of its name. Nothing is moved or renamed for it: the note says what a person can do.
R_API substream_file_answer substream_file_check(const std::string& top_dir, const std::vector<r_disco::r_camera>& all, const r_disco::r_camera& camera);

// Whether the file at the ring's path is gone, but there is an index of its name that isn't a ring's: another recording's,
// which making the ring would replace. Told by the blocks it lists: a ring has SUBSTREAM_RING_BLOCKS, so the index of a
// recording of just as many, 136 MB, would be taken for a ring's.
R_API bool ring_index_is_anothers(const std::string& ring_path);

// The file name a person typed for a new camera's recording, as it will be: with .nts at its end, which is where the
// recording is kept whatever the name (r_utils::recording_file). Throws with what to tell them for a name that can't be one,
// such as "Gate.pics": that is the pictures' file of a camera "Gate".
R_API std::string typed_recording_name(const std::string& typed);

// A name for a new camera's recording in dir: "<wanted>.nts", or with _1, _2 ... until it is free. What can't be in a file's
// name is replaced. Not free is one of which any file is there already (a recording, its index, its smaller stream, its
// pictures or motion files), and a name that clashes with an added camera's recording or smaller stream
// (r_disco::new_record_file_clash).
R_API std::string free_recording_name(const std::string& dir, const std::string& wanted, const std::vector<r_disco::r_camera>& assigned, const std::string& camera_id);

// The size and number of blocks a recording file was made with, from its header. False when it can't be read.
R_API bool recording_file_geometry(const std::string& path, uint32_t& block_size, uint32_t& blocks);

// The one place a camera's files are deleted: its recording, its smaller stream's ring, its pictures and its motion
// files. None of them are while another entry uses them; its ring is kept alone when it is another entry's recording.
// Returns why they were kept, recording_stays_note() when all but the recording were deleted, "" when all were. `all` is
// every entry, `camera` with them: without it the list wasn't read (r_devices::get_all_cameras gives an empty one then),
// and nothing is deleted.
R_API std::string delete_camera_files(const std::string& top_dir, const std::vector<r_disco::r_camera>& all, const r_disco::r_camera& camera);

// Moves the camera's files to new_dir (rename, or a chunked copy across
// filesystems, which cancel_requested stops) and points the camera at them.
// All or nothing: the camera is saved only once every file is in place, a
// copied file's source is deleted only after that save, and a cancel or a
// failure before it puts every file back where it was (move_storage_files).
// Before the save, what could be recorded to in the old folder has to be, with everything in its index, in the new one.
// Refused, as storage_reset and storage_change_retention are, while another added camera uses the files.
R_API void storage_move(const std::string& top_dir, r_stream_keeper& stream_keeper, r_disco::r_devices& devices, r_disco::r_camera camera, const std::string& new_dir, r_storage_op& op);

// storage_move, from when the camera has stopped recording until it may again: the moves, the check and the save. False
// when it has no files. Throws, with everything put back, when a move, the check or the save fails.
R_API bool move_camera_files(const std::string& top_dir, r_disco::r_camera camera, const std::string& new_dir, bool with_ring, r_storage_op& op,
                             const std::function<void(const r_disco::r_camera&)>& save,
                             const std::function<bool(const std::string&, const std::string&)>& try_rename = {});

// The save storage_move gives it: the camera's entry points at the moved files, and what else was changed in it since
// `before` was read stays. Throws when that couldn't be stored, or the camera was added or removed meanwhile.
R_API void save_moved_camera(r_disco::r_devices& devices, const r_disco::r_camera& before, const r_disco::r_camera& moved);

// What a recording has in its index, or null when it can't be recorded to where it is: opened as the recorder opens it, with no
// camera needed. Others may be reading the recording meanwhile.
R_API r_utils::r_nullable<std::vector<r_storage::r_storage_stretch>> recorded_stretches(const std::string& nts_path);

// Up to 0.0.58 a move left the index of a recording behind (recording_index_files): a camera's own when it had no motion
// file, and its smaller stream's always. For each camera whose recording has none, this looks in the folders the other
// entries record to and in Revere's own, and brings the index back when it is that recording's: its newest picture is
// read with it. An index that has anything in it is never replaced. Returns how many came back. For before the cameras
// start to record.
R_API size_t bring_back_indexes(const std::string& top_dir, const std::vector<r_disco::r_camera>& all) noexcept;

// The file moves under storage_move, on their own so they can be tested.
// Each (src, dst) pair is renamed, or, when rename fails (another filesystem),
// copied in chunks with the source kept. Then commit() runs (storage_move saves
// the camera there). Only once it returns are the copied sources deleted.
// A cancel, a failed copy (a source that couldn't be read whole is one) or a commit that throws undoes every move made so far
// (renames renamed back, copies deleted) and rethrows; the originals are never
// removed before the commit. try_rename defaults to std::filesystem::rename.
R_API void move_storage_files(
    const std::vector<std::pair<std::string, std::string>>& moves,
    r_storage_op& op,
    const std::function<void()>& commit,
    const std::function<bool(const std::string&, const std::string&)>& try_rename = {});

// Deletes the camera's recordings and creates empty files of the same size in
// new_dir (the current folder when empty). Refused when new_dir has a file of one of those names that isn't the camera's:
// making the new one would empty it.
R_API void storage_reset(const std::string& top_dir, r_stream_keeper& stream_keeper, r_disco::r_devices& devices, r_disco::r_camera camera, const std::string& new_dir, r_storage_op& op);

// Adopts an existing recording file (Repair, when the camera's is missing). Refused when another added camera records to
// it, or keeps its smaller stream in it.
R_API void storage_locate(const std::string& top_dir, r_stream_keeper& stream_keeper, r_disco::r_devices& devices, r_disco::r_camera camera, const std::string& nts_path, r_storage_op& op);

// Recreates the recording file with a new geometry (a new retention); the ring
// can't be resized in place, so the camera's recordings are deleted. Its thumbnail
// strip is made again with it, for the same retention_days.
R_API void storage_change_retention(const std::string& top_dir, r_stream_keeper& stream_keeper, r_disco::r_devices& devices, r_disco::r_camera camera, int64_t new_num_blocks, int64_t new_block_size, double retention_days, r_storage_op& op);

// Makes the thumbnail strip beside a recording file, at `blocks` blocks (r_storage::thumb_blocks_for_days of the days
// the recording is sized for): the setup and retention dialogs count the strip with the recording, and this is where
// it takes that room. One that is there already is left as it is. False, with a line in the log, when it couldn't be
// made: the camera records all the same, and the strip maker makes one when it can (r_thumb_maker.h).
R_API bool allocate_camera_strip(const std::string& nts_path, uint32_t blocks) noexcept;
// The same for the camera's event pictures (r_storage::event_picture_blocks_for_days), which a camera with motion
// detection keeps: if none can be made, the keeper makes one when it can (r_event_pictures.h).
R_API bool allocate_camera_event_pictures(const std::string& nts_path, uint32_t blocks) noexcept;
// Both, for a camera that keeps `days` of video: what r_storage::camera_pictures_bytes_for_days counted.
R_API bool allocate_camera_pictures(const std::string& nts_path, double days, bool motion_detection) noexcept;

}

#endif
