#ifndef r_storage_r_thumb_storage_file_h__
#define r_storage_r_thumb_storage_file_h__

// First: on Windows it defines _WINSOCKAPI_ before <windows.h>, so nanots.h's <Windows.h> brings no winsock.h to clash
// with winsock2.h (r_socket.h) wherever this header comes first.
#include "r_utils/r_macro.h"
#include "nanots.h"
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace r_storage
{

// A camera's thumbnail strip: a small WebP every THUMB_INTERVAL_S of what it recorded, kept in a file of its own beside
// the recording ("front_door.nts" has "front_door.thumbs"), so a timeline's pictures are read, not decoded, and all of
// a span come in one answer.
//
// The file is a nanots file of a fixed size, allocated whole when it is made and never grown: it holds as many days of
// pictures as the camera's recording holds of video (at the budget below, up to THUMB_MAX_DAYS), and then writes over
// its oldest block, as the recording does. So a strip can never fill the disk. It may hold pictures a little older than
// the recording does; a reader that wants only what the recording still has says where to start.

constexpr int64_t THUMB_INTERVAL_S = 20;
constexpr uint16_t THUMB_WIDTH = 320;
// What a picture is budgeted at for sizing the file: a real camera's 320 px WebP is about 8 KB (a mean of 7.9 KB over
// 777 of them, 11.6 KB at the 90th percentile), so a day is about 34 MB.
constexpr uint32_t THUMB_BUDGET_BYTES = 8 * 1024;
// The budget is a mean, not a limit a picture is held to: the WebP encoder has no rate control, so a picture's size
// follows from the quality it is made at and what is in it. These are the quality (0 to 100) the mean was measured at,
// and the encoder's effort (0 fastest to 6 smallest) for every kept picture.
constexpr int THUMB_WEBP_QUALITY = 65;
constexpr int THUMB_WEBP_EFFORT = 2;
constexpr uint32_t THUMB_BLOCK_SIZE = 1024 * 1024;
constexpr int64_t THUMB_MAX_DAYS = 30;
// The most pictures one read gives.
constexpr size_t THUMB_READ_MAX = 600;
// How far back an opened strip looks for its newest picture.
constexpr int64_t THUMB_OPEN_LOOKBACK_MS = 15 * 60 * 1000;
// A read walks the span this much at a time, so one that reaches its cap stops there.
constexpr int64_t THUMB_READ_STEP_MS = 2 * 60 * 60 * 1000;

// A camera with motion detection also keeps its event pictures: a THUMB_EVENT_WIDTH WebP of frames its motion and object
// detection had already decoded, in a second file of the same kind ("front_door.pics"), for THUMB_EVENT_MAX_DAYS at
// most. A picture asked for at a time one of them was taken is read from there and not decoded again. The file is
// sized for a number of pictures a day (THUMB_EVENT_PER_DAY to start with), so a camera with more motion than that
// keeps fewer days.
constexpr uint16_t THUMB_EVENT_WIDTH = 640;
// What an event picture is budgeted at, as a mean: a 640 px WebP at THUMB_EVENT_WEBP_QUALITY.
constexpr uint32_t THUMB_EVENT_BUDGET_BYTES = 25 * 1024;
constexpr int THUMB_EVENT_WEBP_QUALITY = 55;
constexpr int64_t THUMB_EVENT_MAX_DAYS = 14;
constexpr uint32_t THUMB_EVENT_PER_DAY = 2000;
constexpr uint32_t THUMB_EVENT_PER_DAY_MIN = 250;
constexpr uint32_t THUMB_EVENT_PER_DAY_MAX = 4000;

// Why a picture was kept.
enum r_thumb_kind : uint8_t
{
    thumb_coverage = 0,   // the strip's: one every THUMB_INTERVAL_S, whatever the camera saw
    thumb_motion = 1,     // a frame of a motion event in which nothing was found
    thumb_event = 2       // a frame of a motion event in which something was found (its classes say what)
};

// "coverage", "motion" or "event".
R_API const char* thumb_kind_name(r_thumb_kind kind);

struct r_thumbnail
{
    int64_t ts_ms {0};
    // The picture as it is kept and given: a WebP (a JPEG in a file written before pictures were kept as WebP).
    std::vector<uint8_t> image;
    r_thumb_kind kind {thumb_coverage};
    // The frame the picture was made from: the camera's stream as it was decoded (0: not known). The picture's own
    // size is in its image (picture_size).
    uint16_t source_width {0};
    uint16_t source_height {0};
    // Motion and event pictures: when their motion event started (ms; 0: not known).
    int64_t event_start_ms {0};
    // Event pictures: what was found in the frame, comma separated ("person,car").
    std::string classes;
};

// What a picture's bytes are.
enum r_picture_format
{
    picture_unknown,
    picture_jpeg,
    picture_webp
};
R_API r_picture_format picture_format(const uint8_t* image, size_t size);
// "image/webp" or "image/jpeg"; "application/octet-stream" for neither.
R_API const char* picture_mime(r_picture_format format);

// A JPEG's width and height, from its header; false when it isn't one.
R_API bool jpeg_picture_size(const uint8_t* jpeg, size_t size, uint16_t& width, uint16_t& height);
// A WebP's (of any of its three kinds: lossy, lossless, extended); false when it isn't one.
R_API bool webp_picture_size(const uint8_t* webp, size_t size, uint16_t& width, uint16_t& height);
// Either's.
R_API bool picture_size(const uint8_t* image, size_t size, uint16_t& width, uint16_t& height);

// A picture as it is kept in a file: a short header (why it was kept, what it was made from) before its image. A
// record that is a bare image is a coverage picture with nothing more known of it.
R_API std::vector<uint8_t> thumb_record_pack(const r_thumbnail& picture);
// The reverse. False for a record that is neither.
R_API bool thumb_record_unpack(const uint8_t* data, size_t size, int64_t ts_ms, r_thumbnail& out);

// "front_door.nts" -> "front_door.thumbs" (a path without an extension gets ".thumbs" added).
R_API std::string thumb_file_path(const std::string& record_file_path);

// The files nanots keeps beside a strip (its catalog and the catalog's journals), with the strip itself first: what to
// delete, move and count with a camera.
R_API std::vector<std::string> thumb_file_siblings(const std::string& thumb_path);

// The blocks of a strip that holds `days` of pictures at the interval and the budget: at least a day's, at most
// THUMB_MAX_DAYS'.
R_API uint32_t thumb_blocks_for_days(double days);

// The size on disk of a strip of that many blocks.
R_API uint64_t thumb_file_bytes(uint32_t blocks);

// The size on disk of the strip made for a recording that keeps `days` of video (thumb_blocks_for_days): what a
// camera's strip adds to its recording file. What the setup and retention dialogs count with the recording, and what
// they allocate with it, so the size they show is the size that is taken.
R_API uint64_t thumb_bytes_for_days(double days);

// The size on disk of a strip that is there, with what nanots keeps beside it; 0 for none.
R_API uint64_t thumb_bytes_on_disk(const std::string& thumb_path);

// "front_door.nts" -> "front_door.pics": the camera's event pictures.
R_API std::string event_pictures_file_path(const std::string& record_file_path);

// The days of event pictures kept by a camera whose recording keeps `days` of video: as many, between one and
// THUMB_EVENT_MAX_DAYS.
R_API double event_picture_days(double days);

// The blocks of an event picture file that holds `days` (event_picture_days of it) at `per_day` pictures a day
// (held between THUMB_EVENT_PER_DAY_MIN and THUMB_EVENT_PER_DAY_MAX) and the budget.
R_API uint32_t event_picture_blocks_for_days(double days, uint32_t per_day = THUMB_EVENT_PER_DAY);

// The pictures a day a file of `blocks` holds when it keeps `days` (event_picture_days of it).
R_API uint32_t event_pictures_per_day(uint32_t blocks, double days);

// A camera whose events are described by a model also keeps the best frames of each event at full size: a JPEG up to
// BEST_FRAME_EDGE on its longer side, in a third file of the same kind ("front_door.best"). It is one fixed size
// whatever the recording holds: it is read soon after an event ends, so it need only hold the newest events (about
// 60 of them at 6 frames each); an older frame asked for is decoded from the recording, as before there was a file.
// The file is only made once keeping them is turned on, and stays (and is counted, moved and deleted with the
// camera's other files) after that.
constexpr uint16_t BEST_FRAME_EDGE = 1920;
constexpr uint32_t BEST_FRAME_BLOCKS = 128;
// "front_door.nts" -> "front_door.best".
R_API std::string best_frames_file_path(const std::string& record_file_path);

// What a camera's picture files add to its recording file when it keeps `days` of video: its strip, and with motion
// detection its event pictures at their starting size. What the setup and retention dialogs count with the recording,
// and what they allocate with it, so the size they show is the size that is taken.
R_API uint64_t camera_pictures_bytes_for_days(double days, bool motion_detection);

// The camera's picture files (its strip, its event pictures and its events' best frames) with what nanots keeps beside
// each: what to delete, move and count with its recording.
R_API std::vector<std::string> camera_picture_files(const std::string& record_file_path);

// The size on disk of the camera's picture files that are there (its strip, its event pictures and its best frames).
R_API uint64_t camera_pictures_bytes_on_disk(const std::string& record_file_path);

class r_thumb_storage_file final
{
public:
    // Opens the camera's strip. It must have been allocated.
    R_API r_thumb_storage_file(const std::string& thumb_path);
    R_API ~r_thumb_storage_file() noexcept;

    r_thumb_storage_file(const r_thumb_storage_file&) = delete;
    r_thumb_storage_file& operator=(const r_thumb_storage_file&) = delete;

    // Keeps a picture taken at ts_ms. False (and nothing written) for one that isn't newer than the last kept, or is
    // empty or too big for a block, or that the file wouldn't take (no block it could write into); then *why, when
    // given, says which. Safe from any thread.
    R_API bool write(int64_t ts_ms, const uint8_t* image, size_t size, std::string* why = nullptr);
    // The same, with what is known of the picture (thumb_record_pack).
    R_API bool write(const r_thumbnail& picture, std::string* why = nullptr);

    // The newest picture's time as far as this opening knows: of those it wrote, or found from the last
    // THUMB_OPEN_LOOKBACK_MS when it was opened; 0 for none. An older strip's newest picture is not looked for (that
    // would read the whole strip). The caller's pictures are of now, so they are newer than anything an old strip holds;
    // the look-back is for a recorder that restarts and is offered the key frame it kept a moment ago.
    R_API int64_t last_ts() const;

    // Makes the file, whole, at `blocks` blocks (thumb_blocks_for_days). Leaves one that is already there as it is.
    R_API static void allocate(const std::string& thumb_path, uint32_t blocks);

private:
    std::string _path;
    std::unique_ptr<nanots_writer> _writer;
    std::unique_ptr<write_context> _ctx;
    int64_t _last_ts {0};
    mutable std::mutex _lock;
};

// The strip's pictures from start_ms to end_ms, oldest first: at most one per every_ms (0 for all of them) and at most
// max_count. Empty when there is no strip, or none in the span.
R_API std::vector<r_thumbnail> read_thumbnails(const std::string& thumb_path, int64_t start_ms, int64_t end_ms,
                                               int64_t every_ms = 0, size_t max_count = THUMB_READ_MAX);

// How many blocks an existing strip file has (from its size); 0 for no file.
R_API uint32_t thumb_blocks_of_file(const std::string& thumb_path);

// Deletes a strip's files (it must not be open here). Returns false when one of them couldn't be deleted.
R_API bool thumb_remove_files(const std::string& thumb_path);

// Renames a strip's files (it must not be open here), in place of whatever is at the new name: its catalog first and
// the strip itself last. Stops at the first that can't be renamed, and returns false.
R_API bool thumb_rename_files(const std::string& from_thumb_path, const std::string& to_thumb_path);

// The time of the oldest picture the strip holds (ms), or 0 for no strip or an empty one. A recording has video from
// before its strip was first kept: a reader asks the strip from here on, and the recording itself before it.
R_API int64_t thumb_oldest_ts(const std::string& thumb_path);

// The picture nearest ts_ms in the file, no further from it than within_ms; false for none. Of two as near, the earlier.
R_API bool nearest_thumbnail(const std::string& thumb_path, int64_t ts_ms, int64_t within_ms, r_thumbnail& out);

// What is known of a picture, as JSON: {"why":"event","w":640,"h":360,"source_w":2560,"source_h":1440,
// "event_start":1764781200000,"classes":["person"]}. `why` is always there; the sizes when known; `event_start` and
// `classes` for motion and event pictures that have them.
R_API std::string thumbnail_about(const r_thumbnail& picture);

// Several pictures as one body: for each, its time (8 bytes, ms since the epoch, big-endian), the length of what is
// known of it (2 bytes, big-endian) and that (thumbnail_about), the length of its image (4 bytes, big-endian) and its
// image (a WebP, or a JPEG from an older file: its first bytes say which).
R_API std::vector<uint8_t> pack_thumbnails(const std::vector<r_thumbnail>& pictures);
// The reverse; stops at a record that is cut short. What is known of a picture is read back as far as this build
// knows it.
R_API std::vector<r_thumbnail> unpack_thumbnails(const uint8_t* data, size_t size);

}

#endif
