#ifndef r_storage_r_md_storage_file_h__
#define r_storage_r_md_storage_file_h__

// First: on Windows it defines _WINSOCKAPI_ before <windows.h>, so nanots.h's <Windows.h> brings no winsock.h to clash
// with winsock2.h (r_socket.h) wherever this header comes first.
#include "r_utils/r_macro.h"
#include "nanots.h"
#include <string>
#include <memory>
#include <map>
#include <mutex>

namespace r_storage
{

// Metadata storage file for general-purpose analytics data
// Stores JSON blobs organized by stream tags with timestamps
class r_md_storage_file final
{
public:
    // Opens/creates a nanots file for metadata storage
    R_API r_md_storage_file(const std::string& file_name);

    R_API r_md_storage_file(const r_md_storage_file&) = delete;
    R_API r_md_storage_file(r_md_storage_file&& other) noexcept = delete;

    R_API ~r_md_storage_file() noexcept;

    R_API r_md_storage_file& operator=(const r_md_storage_file&) = delete;
    R_API r_md_storage_file& operator=(r_md_storage_file&& other) noexcept = delete;

    // Write metadata to a specific stream
    // stream_tag: identifies the metadata stream (e.g., "person_metadata", "vehicle_metadata")
    // json_data: JSON-formatted metadata
    // timestamp_ms: milliseconds since epoch
    // Safe from any thread: a camera's one writer outlives its stream's reconnects (r_vss::r_md_writers), so the
    // plugins, the detection pass and the camera's own events may all write through it at once.
    R_API void write_metadata(const std::string& stream_tag, const std::string& json_data, int64_t timestamp_ms);

    // Pre-allocate storage space: <name>.mdnts and its index, <name>.mdnts.db. Making them empties what is there, so it throws
    // when either is, and touches nothing.
    R_API static void allocate(const std::string& file_name, size_t block_size, size_t num_blocks);

private:
    // Get or create a write context for a stream
    R_API write_context& _get_or_create_context(const std::string& stream_tag);

    std::string _file_name;
    std::unique_ptr<nanots_writer> _writer;
    std::map<std::string, std::unique_ptr<write_context>> _write_contexts;
    std::map<std::string, int64_t> _last_ts; // per-stream monotonicity clamp
    std::mutex _lock; // the writer, its contexts and _last_ts
};

}

#endif