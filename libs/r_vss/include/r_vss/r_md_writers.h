#ifndef r_vss_r_md_writers_h__
#define r_vss_r_md_writers_h__

#include "r_utils/r_macro.h"
#include "r_storage/r_md_storage_file.h"
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>

namespace r_vss
{

// Each camera's analytics writer (its .mdnts), kept by the stream keeper across the camera's stream reconnects.
//
// The analytics store is a fixed ring of blocks, and every new writer starts a new segment in a fresh block, however
// few events it then writes. A writer made per recording context cost a block per reconnect, so a camera whose stream
// restarts often (dozens of times a day) cycled through the whole ring in about a day and lost its older analytics.
// With one writer per camera, a reconnect keeps writing into the segment it had open.
//
// The writer is made again when the camera records to a different file (its storage moved, or it records from its
// smaller stream), and released when the camera stops for anything other than a reconnect (removed, changed,
// suspended for a storage operation, the keeper stopping), so no file is held open behind those.
class r_md_writers final
{
public:
    R_API r_md_writers() = default;
    R_API r_md_writers(const r_md_writers&) = delete;
    R_API r_md_writers& operator=(const r_md_writers&) = delete;

    // The camera's writer for `record_file_path` (its recording, .nts; the writer opens the .mdnts beside it): the one
    // it has when that's for the same file, otherwise a new one.
    R_API std::shared_ptr<r_storage::r_md_storage_file> get(const std::string& camera_id, const std::string& record_file_path);

    // The camera is stopping for something other than a reconnect: the next get() makes a new writer. A recording
    // context still holding this one keeps it until it is destroyed (open() says so meanwhile).
    R_API void release(const std::string& camera_id);

    // Lets go of every camera's writer but these (the cameras still assigned): a camera forgotten while its stream was
    // down never passes through release().
    R_API void release_except(const std::set<std::string>& camera_ids);

    // Whether the camera's writer, or one let go of, is still open anywhere (a recording context still being torn down
    // may hold one). Its files may be deleted only once this is false.
    R_API bool open(const std::string& camera_id);

    R_API void clear();

    R_API size_t size() const;

private:
    struct entry
    {
        std::string record_file_path;
        std::shared_ptr<r_storage::r_md_storage_file> writer;
    };

    // Keeps a released writer's weak reference, so open() sees it until the last holder lets go.
    void _forget(const std::string& camera_id, const std::shared_ptr<r_storage::r_md_storage_file>& writer);

    mutable std::mutex _lock;
    std::map<std::string, entry> _writers;
    std::multimap<std::string, std::weak_ptr<r_storage::r_md_storage_file>> _released;
};

}

#endif
