#ifndef __revere_service_access_h
#define __revere_service_access_h

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// Whether the user the service runs as can reach what it needs: its program, its data directory and its secret
// directory. `revere --install-service` makes and owns the data directory, but a folder inside someone's home on a
// system whose homes are 0750 (Ubuntu 24.04's default) can't be reached through that home, and the service would fail
// at every start. main.cpp asks the system itself, as that user; this says where the way is blocked, from the mode
// bits, so the installer can tell the user why. Strings and numbers only, so it can be tested anywhere.
namespace revere
{

// What stat() says about one place on a path.
struct path_entry
{
    bool exists {false};
    bool is_dir {false};
    uint32_t mode {0};      // the permission bits (07777)
    uint32_t uid {0};
    uint32_t gid {0};
    std::string owner;      // the owner's name, or empty if it has none
};

// Who the service runs as: its user, its group and its supplementary groups.
struct service_identity
{
    std::string name;
    uint32_t uid {0};
    uint32_t gid {0};
    std::vector<uint32_t> groups;
};

enum access_want : unsigned
{
    want_read = 4,
    want_write = 2,
    want_search = 1   // a directory: pass through it; a file: run it
};

// Whether `who` may do `want` (want_read | want_write | want_search) to `e`, by its mode bits: the owner's bits when
// it owns it, else the group's when it is in the group, else everyone's.
bool service_may(const path_entry& e, const service_identity& who, unsigned want);

// Where the way to `path` is blocked for `who`, as a sentence, or empty when its mode bits let `who` through every
// directory above it and do `want` to `path` itself. A path that isn't there is judged by the nearest directory above
// it that is, which needs write and search, since the service makes what's missing. `path` is absolute.
std::string service_access_blocker(const std::string& path,
                                   unsigned want,
                                   const service_identity& who,
                                   const std::function<path_entry(const std::string&)>& stat_path);

// What the installer prints when the service user can't use `path` (what it is: "data folder", "secret folder" or
// "program"), with `blocker` from service_access_blocker (empty when the mode bits don't explain it, such as an ACL or
// a security module), and what to do about it.
std::string service_access_refusal(const std::string& what,
                                   const std::string& path,
                                   const std::string& blocker,
                                   const std::string& user);

}

#endif
