#ifndef __r_vss_r_export_jobs_h
#define __r_vss_r_export_jobs_h

#include "r_utils/r_macro.h"
#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>

namespace r_vss
{

// The exports clients asked for, by id: how far each one is, and the file it leaves for a client to download.
//
// A download can break off, so its file isn't removed with it. When a download begins, the file moves to a folder that is
// only for this (".revere-downloaded", in the exports folder), where its name is the export's id. It goes from there once its
// time is up, sooner when the disk is short of room, and at the latest when Revere stops or, if it couldn't then, starts
// again. Everything else stays: a file nobody downloaded, and whatever somebody put into these folders.
class r_export_jobs final
{
public:
    using time_point = std::chrono::steady_clock::time_point;

    // How long a file is kept after its last download ended: to be asked for again when not all of it was sent, and
    // shortly also when it was, since the last of it may still have been lost on its way.
    static constexpr std::chrono::minutes KEPT_TO_RETRY {60};
    static constexpr std::chrono::minutes KEPT_AFTER_DOWNLOAD {5};
    // Only while the disk has this much room.
    static constexpr uint64_t MIN_FREE_BYTES = 2ull * 1024 * 1024 * 1024;

    struct state
    {
        int percent_complete {0};
        bool failed {false};     // it ended without a file; percent_complete is 100 all the same
        std::string file_name;   // as the client named it
    };

    // free_bytes: the room on the exports folder's disk.
    R_API r_export_jobs(const std::string& exports_path, std::function<uint64_t()> free_bytes);
    R_API r_export_jobs(const r_export_jobs&) = delete;
    R_API r_export_jobs& operator=(const r_export_jobs&) = delete;

    // False when max_running are under way already.
    R_API bool admit(const std::string& id, const std::string& file_name, size_t max_running);

    // While it runs. 100 is left to finished(), once the file is written and renamed: a client that downloads at 100%
    // must find the file there.
    R_API void set_percent(const std::string& id, int percent, time_point now);
    // Also forgets the exports that ended a while ago and that nobody downloaded.
    R_API void finished(const std::string& id, bool failed, time_point now);

    R_API std::optional<state> find(const std::string& id) const;

    // The file to send, nothing when it's gone or the export failed. download_ended() follows, with `whole` when all of it
    // was sent.
    R_API std::optional<std::string> download_began(const std::string& id);
    R_API void download_ended(const std::string& id, bool whole, time_point now);

    // Removes the downloaded files that aren't kept any longer. set_percent() does it too: a file kept here is never why
    // an export finds no room.
    R_API void forget_old(time_point now);
    // With no download under way any more: Revere stops.
    R_API void forget_all_downloaded();

private:
    struct job : state
    {
        std::string path;
        time_point completed_at {};
        int downloads {0};                       // under way
        std::optional<time_point> keep_until;    // set when a download ends
    };
    using jobs = std::map<std::string, job>;
    void _forget_old(time_point now);
    void _remove_left_behind();
    uint64_t _forget(jobs::iterator it);

    const std::string _exports_path;
    const std::string _downloaded_path;
    const std::function<uint64_t()> _free_bytes;
    jobs _jobs;
    mutable std::mutex _mutex;
};

}

#endif
