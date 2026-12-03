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

// A camera's thumbnail strip: a small JPEG every THUMB_INTERVAL_S of what it recorded, kept in a file of its own beside
// the recording ("front_door.nts" has "front_door.thumbs"), so a timeline's pictures are read, not decoded, and all of
// a span come in one answer.
//
// The file is a nanots file of a fixed size, allocated whole when it is made and never grown: it holds as many days of
// pictures as the camera's recording holds of video (at the budget below, up to THUMB_MAX_DAYS), and then writes over
// its oldest block, as the recording does. So a strip can never fill the disk. It may hold pictures a little older than
// the recording does; a reader that wants only what the recording still has says where to start.

constexpr int64_t THUMB_INTERVAL_S = 20;
constexpr uint16_t THUMB_WIDTH = 320;
// What a picture is budgeted at for sizing the file: a 320 px JPEG is about 10 KB, so a day is about 43 MB.
constexpr uint32_t THUMB_BUDGET_BYTES = 10 * 1024;
constexpr uint32_t THUMB_BLOCK_SIZE = 1024 * 1024;
constexpr int64_t THUMB_MAX_DAYS = 60;
// The most pictures one read gives.
constexpr size_t THUMB_READ_MAX = 600;
// How far back an opened strip looks for its newest picture.
constexpr int64_t THUMB_OPEN_LOOKBACK_MS = 15 * 60 * 1000;
// A read walks the span this much at a time, so one that reaches its cap stops there.
constexpr int64_t THUMB_READ_STEP_MS = 2 * 60 * 60 * 1000;

struct r_thumbnail
{
    int64_t ts_ms {0};
    std::vector<uint8_t> jpeg;
};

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

class r_thumb_storage_file final
{
public:
    // Opens the camera's strip. It must have been allocated.
    R_API r_thumb_storage_file(const std::string& thumb_path);
    R_API ~r_thumb_storage_file() noexcept;

    r_thumb_storage_file(const r_thumb_storage_file&) = delete;
    r_thumb_storage_file& operator=(const r_thumb_storage_file&) = delete;

    // Keeps a picture taken at ts_ms. False (and nothing written) for one that isn't newer than the last kept, or is
    // empty or too big for a block. Safe from any thread.
    R_API bool write(int64_t ts_ms, const uint8_t* jpeg, size_t size);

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

// Several pictures as one body: for each, its time (8 bytes, ms since the epoch, big-endian), its length (4 bytes,
// big-endian) and its JPEG.
R_API std::vector<uint8_t> pack_thumbnails(const std::vector<r_thumbnail>& pictures);
// The reverse; stops at a record that is cut short.
R_API std::vector<r_thumbnail> unpack_thumbnails(const uint8_t* data, size_t size);

}

#endif
