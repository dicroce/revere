
#ifndef __revere_utils_h
#define __revere_utils_h

#include <string>
#include <vector>
#include <map>

namespace revere
{

// Override the base data directory (db, video, logs, config). Must be called
// before the first top_dir()/sub_dir() use. Empty string = platform default
// (~/Documents/revere/revere etc.). Lets a headless/daemon install point storage
// at an explicit path (e.g. /var/lib/revere) and avoids the home/passwd lookup
// that fails under minimal/dynamic service users.
void set_data_dir(const std::string& dir);
std::string top_dir();
std::string sub_dir(const std::string& subdir);
std::string join_path(const std::string& path, const std::string& fileName);

// Why Revere can't keep its data in top_dir(), or empty when it can: it makes the directory if it's missing, and
// something can be made in it. Before anything else is: a --data-dir on a disk that isn't mounted, or that belongs to
// another user, used to end Revere in an uncaught exception.
std::string data_dir_problem();

// The web UI's and the local API's port: r_ws serves plain HTTP there, on 127.0.0.1 only.
constexpr int WEB_PORT = 8088;

// Why Revere couldn't listen on 127.0.0.1:port, or empty when it could: it binds and listens, then lets go. Usually
// another Revere on this machine has it (the desktop app, or the service, each with a data directory of its own).
std::string web_port_problem(int port);

// Open URL in default browser (cross-platform)
bool open_url_in_browser(const std::string& url);

}

#endif
