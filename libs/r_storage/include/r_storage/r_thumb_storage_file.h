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
// The file is a nanots file that grows as it is written, up to THUMB_MAX_DAYS of pictures, and then writes over its
// oldest block. It takes no space ahead of time. Pictures older than the recording itself are freed by the caller
// (free_before), a block at a time, so the strip never outlives the video by more than a block.

constexpr int64_t THUMB_INTERVAL_S = 20;
constexpr uint16_t THUMB_WIDTH = 320;
// What a picture is budgeted at for sizing the file (a 320 px JPEG is about 10 KB).
constexpr uint32_t THUMB_BUDGET_BYTES = 12 * 1024;
constexpr uint32_t THUMB_BLOCK_SIZE = 1024 * 1024;
constexpr int64_t THUMB_MAX_DAYS = 60;
// The most pictures one read gives.
constexpr size_t THUMB_READ_MAX = 600;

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

// The blocks a strip may grow to: `days` of pictures at the interval and the budget.
R_API uint32_t thumb_max_blocks(int64_t days = THUMB_MAX_DAYS);

class r_thumb_storage_file final
{
public:
    // Opens the camera's strip, making it first if it isn't there.
    R_API r_thumb_storage_file(const std::string& thumb_path);
    R_API ~r_thumb_storage_file() noexcept;

    r_thumb_storage_file(const r_thumb_storage_file&) = delete;
    r_thumb_storage_file& operator=(const r_thumb_storage_file&) = delete;

    // Keeps a picture taken at ts_ms. False (and nothing written) for one that isn't newer than the last kept, or is
    // empty or too big for a block. Safe from any thread.
    R_API bool write(int64_t ts_ms, const uint8_t* jpeg, size_t size);

    // The newest picture's time, or 0 before any (a strip opened again starts from what it already holds).
    R_API int64_t last_ts() const;

    // Makes the file if it isn't there. Nothing is allocated ahead of time.
    R_API static void create(const std::string& thumb_path);

    // Frees the blocks that hold only pictures from before ts_ms (the recording's oldest frame).
    R_API static void free_before(const std::string& thumb_path, int64_t ts_ms);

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

// Several pictures as one body: for each, its time (8 bytes, ms since the epoch, big-endian), its length (4 bytes,
// big-endian) and its JPEG.
R_API std::vector<uint8_t> pack_thumbnails(const std::vector<r_thumbnail>& pictures);
// The reverse; stops at a record that is cut short.
R_API std::vector<r_thumbnail> unpack_thumbnails(const uint8_t* data, size_t size);

}

#endif
