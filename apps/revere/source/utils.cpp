
#include "utils.h"
#include "browser_url.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_file.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_local_api_token.h"
#include "r_utils/r_socket.h"

#include "r_utils/r_desktop.h"

#include <deque>
#include <filesystem>
#include <numeric>
#include <system_error>
#include <iterator>
#include <thread>

using namespace std;
using namespace r_utils;

static string g_data_dir_override;

void revere::set_data_dir(const string& dir)
{
    g_data_dir_override = dir;
}

// Makes the data folder when it isn't there. A new one is its user's alone (0700): the recordings, the settings and
// the keys are inside, and a new directory is otherwise open to every account on the computer to look through. One
// that is already there keeps the permissions it has, as do the folders above it. mkdir_p: another process may make
// it at the same moment.
static void _make_data_dir(const string& path)
{
    if(r_fs::file_exists(path))
        return;
    r_fs::mkdir_p(path);
#ifndef IS_WINDOWS
    error_code ec;
    filesystem::permissions(filesystem::u8path(path), filesystem::perms::owner_all, filesystem::perm_options::replace, ec);
    if(ec)
        R_LOG_WARNING("Could not make %s private to its user: %s", path.c_str(), ec.message().c_str());
#endif
}

string revere::top_dir()
{
    // Explicit override (--data-dir) wins and bypasses the home/passwd lookup
    // below — important for daemon/service users that may have no usable home.
    if(!g_data_dir_override.empty())
    {
        _make_data_dir(g_data_dir_override);
        return g_data_dir_override;
    }

    // The folder Revere, Vision and revere_mcp share for this user.
    auto path = r_local_api_token::default_top_dir();
    if(path.empty())
        R_THROW(("Could not get the path to this user's data folder."));
    _make_data_dir(path);
    return path;
}

string revere::sub_dir(const string& subdir)
{
    auto top = top_dir();
    auto sd = top + PATH_SLASH + subdir + PATH_SLASH;

    // mkdir_p, not mkdir: two processes starting at once (two View windows, say)
    // both see it missing, and the second mkdir would throw on the first's dir.
    r_fs::mkdir_p(sd);

    return sd;
}

string revere::data_dir_problem()
{
    string dir;
    try
    {
        dir = top_dir();
    }
    catch(const exception& e)
    {
        // An r_exception's what() is its message, then the stack.
        return "Revere can't make its data directory. " + r_string_utils::split(string(e.what()), '\n').front();
    }

    // The lock file, the logs and the database are made in it next. A directory is made and removed rather than a
    // file, for the reason the OS gives.
    const auto probe = filesystem::u8path(dir) / ".revere_write_check";
    error_code ec;
    filesystem::remove(probe, ec);
    if(!filesystem::create_directory(probe, ec) && ec)
        return "Revere can't write in its data directory, " + dir + " (" + ec.message() + ").";
    filesystem::remove(probe, ec);
    return string();
}

string revere::web_port_problem(int port)
{
    try
    {
        // As r_server_threaded does: the same options, so this fails where it would and nowhere else.
        r_socket s;
        s.bind(port, "127.0.0.1");
        s.listen();
        s.close();
        return string();
    }
    catch(const exception& e)
    {
        return r_string_utils::format("Revere can't listen on 127.0.0.1:%d for its web UI and local API, so nothing could "
                                      "reach it: %s Another Revere on this machine, the desktop app or the service, "
                                      "may be using the port: stop it, then start this one.",
                                      port, r_string_utils::split(string(e.what()), '\n').front().c_str());
    }
}

std::string revere::join_path(const std::string& path, const std::string& fileName)
{
    return path + PATH_SLASH + fileName;
}

bool revere::open_url_in_browser(const std::string& url)
{
    if(!is_web_url(url))
    {
        R_LOG_ERROR("Not opening a link that isn't an http(s) URL");
        return false;
    }
    R_LOG_INFO("Opening URL in browser: %s", url.c_str());
    r_desktop::open(url);
    return true;
}

