
#include "r_utils/r_file.h"
#include "r_utils/r_string_utils.h"
#include <random>
#include <regex>
#include <algorithm>
#include <ctime>
#include <cerrno>
#include <cstring>
#ifdef IS_WINDOWS
#include <Windows.h>
#include <Io.h>
#include <direct.h>
#include <ShlObj.h>
#include <combaseapi.h>
#else
#if defined(IS_LINUX) || defined(IS_MACOS)
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <fnmatch.h>
#include <sys/types.h>
#include <unistd.h>
#include <errno.h>
#include <pwd.h>
#endif
#ifdef IS_MACOS
#include <mach-o/dyld.h>
#endif
#endif

using namespace r_utils;
using namespace std;

#ifdef IS_WINDOWS
//R_API const string r_utils::r_fs::PATH_SLASH = "\\";
#endif
#if defined(IS_LINUX) || defined(IS_MACOS)
//R_API const string r_utils::r_fs::PATH_SLASH = "/";
#endif

r_file::r_file(r_file&& obj) noexcept :
    _f(std::move(obj._f))
{
    obj._f = nullptr;
}

r_file::~r_file() noexcept
{
    if(_f)
        fclose(_f);
}

r_file& r_file::operator = (r_file&& obj) noexcept
{
    if(_f)
        fclose(_f);

    _f = std::move(obj._f);
    obj._f = nullptr;
    return *this;
}

string r_utils::r_fs::current_exe_path()
{
    string output;
#ifdef IS_WINDOWS
    WCHAR path[MAX_PATH];
    GetModuleFileNameW(NULL, path, MAX_PATH);
    output = r_string_utils::convert_wide_string_to_multi_byte_string(path);
#endif
#ifdef IS_LINUX
    char result[2048];
    ssize_t count = readlink("/proc/self/exe", result, 2048);
    output = string(result, (count > 0) ? count : 0);
#endif
#ifdef IS_MACOS
    char result[2048];
    uint32_t size = sizeof(result);
    if (_NSGetExecutablePath(result, &size) == 0) {
        output = string(result);
    }
#endif
    return output;
}

string r_utils::r_fs::platform_path(const string& path)
{
#ifdef IS_WINDOWS
    // convert forward slashes to backslashes
    auto s1 = regex_replace(path, regex("//"), "/");

    replace(begin(s1), end(s1), '/', '\\');
#endif
#if defined(IS_LINUX) || defined(IS_MACOS)
    // convert backslashes to forward slashes
    auto s1 = regex_replace(path, regex("\\\\"), "\\");

    replace(begin(s1), end(s1), '\\', '/');
#endif
    return s1;
}

string r_utils::r_fs::working_directory()
{
    string output;
    char buf[4096];
#ifdef IS_WINDOWS
    if(_getcwd(buf, sizeof(buf)) != nullptr)
        output = buf;
#endif
#if defined(IS_LINUX) || defined(IS_MACOS)
    if(getcwd(buf, sizeof(buf)) != nullptr)
        output = buf;
#endif
    return output;
}

void r_utils::r_fs::change_working_directory(const string& dir)
{
#ifdef IS_WINDOWS
    if(SetCurrentDirectory(dir.c_str()) == 0)
        R_STHROW(r_not_found_exception, ("Unable to change working directory to: %s", dir.c_str()));
#endif
#if defined(IS_LINUX) || defined(IS_MACOS)
    if(chdir(dir.c_str()) < 0)
        R_STHROW(r_not_found_exception, ("Unable to change working directory to: %s", dir.c_str()));
#endif
}


string r_utils::r_fs::path_join(const string& path, const string& filename)
{
#ifdef IS_WINDOWS
    return path + "\\" + filename;
#endif
#if defined(IS_LINUX) || defined(IS_MACOS)
    return path + "/" + filename;
#endif
}

int r_utils::r_fs::stat(const string& file_name, struct r_file_info* file_info)
{
#ifdef IS_WINDOWS
    struct __stat64 sfi;
    if( _wstat64( r_string_utils::convert_multi_byte_string_to_wide_string(file_name).data(), &sfi ) == 0 )
    {
        file_info->file_name = file_name;
        file_info->file_size = sfi.st_size;
        file_info->file_type = (sfi.st_mode & _S_IFDIR) ? R_DIRECTORY : R_REGULAR;
        return 0;
    }
    return -1;

#endif
#if defined(IS_LINUX) || defined(IS_MACOS)
    struct stat sfi;
    if(::stat(file_name.c_str(), &sfi) == 0)
    {
        file_info->file_name = file_name;
        file_info->file_size = sfi.st_size;
        file_info->file_type = (sfi.st_mode & S_IFDIR) ? R_DIRECTORY : R_REGULAR;
        return 0;
    }

    return -1;
#endif
}

uint64_t r_utils::r_fs::file_size(const std::string& fileName)
{
    struct r_file_info file_info;
    int err = r_utils::r_fs::stat(fileName, &file_info);
    if(err < 0)
        R_STHROW(r_not_found_exception, ("Unable to stat: %s",fileName.c_str()));
    return file_info.file_size;
}

int r_utils::r_fs::fileno(FILE* f)
{
#ifdef IS_WINDOWS
    return _fileno(f);
#endif
#if defined(IS_LINUX) || defined(IS_MACOS)
    return ::fileno(f);
#endif
}

vector<uint8_t> r_utils::r_fs::read_file(const string& path)
{
    struct r_file_info fi;
    if(r_utils::r_fs::stat(path, &fi) < 0)
        R_STHROW(r_not_found_exception, ("Unable to stat: %s", path.c_str()));

    vector<uint8_t> out(fi.file_size);
    if(fi.file_size == 0)
        return out;

    uint32_t numBlocks = (fi.file_size > 4096) ? (uint32_t)(fi.file_size / 4096) : 0;
    uint32_t remainder = (fi.file_size > 4096) ? (uint32_t)(fi.file_size % 4096) : (uint32_t)fi.file_size;

    uint8_t* writer = &out[0];

    auto f = r_file::open(path, "rb");

    while(numBlocks > 0)
    {
        auto blocksRead = fread(writer, 4096, numBlocks, f);
        writer += blocksRead * 4096;
        numBlocks -= (uint32_t)blocksRead;
    }

    if(remainder > 0)
    {
        auto remainder_items_read = fread(writer, 1, remainder, f);
        if(remainder_items_read != remainder)
            R_STHROW(r_io_exception, ("Unable to read file: %s", path.c_str()));
    }

    return out;
}

void r_utils::r_fs::write_file(const uint8_t* bytes, size_t len, const string& path)
{
    auto f = r_file::open(path, "w+b");
    struct r_file_info fi;
    r_utils::r_fs::stat(path, &fi);

    uint32_t numBlocks = (len > 4096) ? (uint32_t)(len / 4096) : (uint32_t)0;
    uint32_t remainder = (len > 4096) ? (uint32_t)(len % 4096) : (uint32_t)len;

    while(numBlocks > 0)
    {
        auto blocksWritten = fwrite(bytes, 4096, numBlocks, f);
        bytes += blocksWritten * 4096;
        numBlocks -= (uint32_t)blocksWritten;
    }

    if(remainder > 0)
    {
        auto remainder_items_written = fwrite(bytes, 1, remainder, f);
        if(remainder_items_written != remainder)
            R_STHROW(r_io_exception, ("Unable to write file: %s", path.c_str()));
    }
}

void r_utils::r_fs::atomic_rename_file(const string& oldPath, const string& newPath)
{
#ifdef IS_WINDOWS
    auto oldW = r_string_utils::convert_multi_byte_string_to_wide_string(oldPath);
    auto newW = r_string_utils::convert_multi_byte_string_to_wide_string(newPath);
    if(!MoveFileExW(oldW.c_str(), newW.c_str(), MOVEFILE_REPLACE_EXISTING))
        R_STHROW(r_internal_exception, ("Unable to rename %s to %s", oldPath.c_str(), newPath.c_str()));
#else
    if(rename(oldPath.c_str(), newPath.c_str()) < 0)
        R_STHROW(r_internal_exception, ("Unable to rename %s to %s", oldPath.c_str(), newPath.c_str()));
#endif
}

static void _atomic_write_file(const uint8_t* bytes, size_t len, const string& path, bool owner_only)
{
    using namespace r_utils;
    using namespace r_utils::r_fs;

    string dir, name;
    break_path(path, dir, name);
    auto tmp_path = temp_file_name(dir, name + ".tmp-");

    try
    {
        {
            auto f = r_file::open(tmp_path, "wb");
#ifndef IS_WINDOWS
            // Restrict before any bytes land, so a secret is never readable by
            // others even for an instant. (On Windows the per-user profile
            // directories these files live in are already private.)
            if(owner_only && fchmod(::fileno(f), S_IRUSR | S_IWUSR) != 0)
                R_STHROW(r_io_exception, ("Unable to restrict permissions on: %s", tmp_path.c_str()));
#else
            (void)owner_only;
#endif
            if(len > 0 && fwrite(bytes, 1, len, f) != len)
                R_STHROW(r_io_exception, ("Unable to write file: %s", tmp_path.c_str()));
            if(fflush(f) != 0)
                R_STHROW(r_io_exception, ("Unable to flush file: %s", tmp_path.c_str()));
#ifdef IS_WINDOWS
            if(_commit(_fileno(f)) != 0)
                R_STHROW(r_io_exception, ("Unable to sync file: %s", tmp_path.c_str()));
#elif defined(IS_MACOS)
            // fsync on macOS doesn't reach the platter; F_FULLFSYNC does. Some
            // filesystems refuse it, and fsync is the next best.
            if(fcntl(::fileno(f), F_FULLFSYNC) != 0 && fsync(::fileno(f)) != 0)
                R_STHROW(r_io_exception, ("Unable to sync file: %s", tmp_path.c_str()));
#else
            if(fsync(::fileno(f)) != 0)
                R_STHROW(r_io_exception, ("Unable to sync file: %s", tmp_path.c_str()));
#endif
        }
        atomic_rename_file(tmp_path, path);
    }
    catch(...)
    {
        if(file_exists(tmp_path))
            remove_file(tmp_path);
        throw;
    }
}

void r_utils::r_fs::atomic_write_file(const uint8_t* bytes, size_t len, const string& path)
{
    _atomic_write_file(bytes, len, path, false);
}

void r_utils::r_fs::atomic_write_private_file(const uint8_t* bytes, size_t len, const string& path)
{
    _atomic_write_file(bytes, len, path, true);
}

string r_utils::r_fs::quarantine_file(const string& path)
{
    auto now = time(nullptr);
    struct tm tm_now;
#ifdef IS_WINDOWS
    localtime_s(&tm_now, &now);
#else
    localtime_r(&now, &tm_now);
#endif
    char stamp[32];
    strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", &tm_now);

    auto bad_path = path + ".bad-" + stamp;
    for(int i = 2; file_exists(bad_path); ++i)
        bad_path = path + ".bad-" + stamp + "-" + to_string(i);

    atomic_rename_file(path, bad_path);
    return bad_path;
}

bool r_utils::r_fs::file_exists(const string& path)
{
    struct r_utils::r_fs::r_file_info rfi;
    return (r_utils::r_fs::stat(path, &rfi) == 0) ? true : false;
}

bool r_utils::r_fs::is_reg(const string& path)
{
    struct r_utils::r_fs::r_file_info rfi;
    if(r_utils::r_fs::stat(path, &rfi) == 0)
    {
        if(rfi.file_type == r_utils::r_fs::R_REGULAR)
            return true;
    }

    return false;
}

bool r_utils::r_fs::is_dir(const string& path)
{
    struct r_utils::r_fs::r_file_info rfi;
    if(r_utils::r_fs::stat(path, &rfi) == 0)
    {
        if(rfi.file_type == r_utils::r_fs::R_DIRECTORY)
            return true;
    }

    return false;
}

int r_utils::r_fs::fallocate(FILE* file, uint64_t size)
{
#ifdef IS_WINDOWS
    LARGE_INTEGER li;
    li.QuadPart = size;
    auto moved = SetFilePointerEx(
        (HANDLE)_get_osfhandle(r_fs::fileno(file)),
        li,
        nullptr,
        FILE_BEGIN
    );
    if(moved == INVALID_SET_FILE_POINTER)
        return -1;
    SetEndOfFile((HANDLE)_get_osfhandle(r_fs::fileno(file)));
    return 0;
    //return ( _chsize_s( r_fs::fileno( file ), size ) == 0) ? 0 : -1;
#endif
#ifdef IS_LINUX
    return posix_fallocate64(r_fs::fileno(file), 0, size);
#endif
#ifdef IS_MACOS
    // macOS doesn't have posix_fallocate64, use ftruncate instead
    return ftruncate(r_fs::fileno(file), size);
#endif
}

void r_utils::r_fs::break_path(const string& path, string& dir, string& fileName)
{
    auto p = path;
    while(r_utils::r_string_utils::ends_with(p, PATH_SLASH))
        p = p.substr(0, p.length() - 1);

    size_t rslash = p.rfind(PATH_SLASH);
    if(rslash == string::npos)
    {
        dir = "";
        fileName = p;
    }
    else
    {
        dir = p.substr(0, p.rfind(PATH_SLASH));
        fileName = p.substr(p.rfind(PATH_SLASH) + 1);
    }
}

string r_utils::r_fs::temp_file_name(const string& dir, const string& baseName)
{
    random_device rd;
    mt19937 mersenne_twister_rng(rd());
    uniform_int_distribution<int> uid(65, 90);

    string foundPath;

    while(true)
    {
        foundPath = (!dir.empty())? dir + PATH_SLASH : string(".") + PATH_SLASH;

        if(!baseName.empty())
            foundPath += baseName;

        for(int i = 0; i < 8; ++i)
            foundPath += (char)uid(mersenne_twister_rng);

        if(!r_utils::r_fs::file_exists(foundPath))
            return foundPath;
    }
}

void r_utils::r_fs::get_fs_usage(const string& path, uint64_t& size, uint64_t& free)
{
#ifdef IS_WINDOWS
    ULARGE_INTEGER winFree, winTotal;
    if (!GetDiskFreeSpaceExW(r_string_utils::convert_multi_byte_string_to_wide_string(path).data(), &winFree, &winTotal, 0))
        R_THROW(("Unable to get disk usage info."));
    size = winTotal.QuadPart;
    free = winFree.QuadPart;
#else
    struct statvfs stat;
    if (statvfs(path.c_str(), &stat) < 0)
        R_STHROW(r_not_found_exception, ("Unable to statvfs() path."));

    size = (uint64_t)stat.f_blocks * (uint64_t)stat.f_frsize;
    free = (uint64_t)stat.f_bavail * (uint64_t)stat.f_bsize;
#endif
}

// The directory made the way mkdir() and mkdir_p() make one: 0 or the errno of the failure.
static int _make_dir(const std::string& path)
{
#ifdef IS_WINDOWS
    return _mkdir(path.c_str()) < 0 ? errno : 0;
#else
    return ::mkdir(path.c_str(), S_IRWXU | S_IRWXG | S_IROTH | S_IXOTH) < 0 ? errno : 0;
#endif
}

void r_utils::r_fs::mkdir(const std::string& path)
{
    // With the reason: "Permission denied" and "Read-only file system" call for different fixes.
    if(int e = _make_dir(path))
        R_STHROW(r_internal_exception, ("Unable to make directory: %s (%s)", path.c_str(), strerror(e)));
}

void r_utils::r_fs::mkdir_p(const std::string& path)
{
    if(path.empty())
        return;

    // If it already exists, we're done
    if(is_dir(path))
        return;

    // Find the parent directory
    std::string dir, filename;
    break_path(path, dir, filename);

    // Recursively create parent if needed
    if(!dir.empty() && !is_dir(dir))
        mkdir_p(dir);

    // Now create this directory. Another process or thread may make it between
    // the check above and here; that's fine, as long as what's there is a
    // directory and not a file.
    int e = _make_dir(path);
    if(e != 0 && (e != EEXIST || !is_dir(path)))
        R_STHROW(r_internal_exception, ("Unable to make directory: %s (%s)", path.c_str(), strerror(e)));
}

void r_utils::r_fs::rmdir(const std::string& path)
{
#ifdef IS_WINDOWS
    if(RemoveDirectoryA(path.c_str()) == 0)
        R_STHROW(r_internal_exception, ("Unable to remove directory: %s",path.c_str()));
#else
    if(::rmdir(path.c_str()) < 0)
        R_STHROW(r_internal_exception, ("Unable to remove directory: %s",path.c_str()));
#endif
}

void r_utils::r_fs::remove_file(const std::string& path)
{
#ifdef IS_WINDOWS
    if(DeleteFileA(path.c_str()) == 0)
        R_STHROW(r_internal_exception, ("Unable to remove file: %s",path.c_str()));
#else
    if(unlink(path.c_str()) != 0)
        R_STHROW(r_internal_exception, ("Unable to remove file: %s",path.c_str()));
#endif
}

#ifdef IS_WINDOWS
static string _known_folder(REFKNOWNFOLDERID id, const char* what)
{
    wchar_t* p = nullptr;
    if(SHGetKnownFolderPath(id, 0, NULL, &p) != S_OK)
    {
        if(p)
            CoTaskMemFree(p);
        R_THROW(("Could not get the path to the %s folder.", what));
    }
    auto out = r_string_utils::convert_wide_string_to_multi_byte_string(p);
    CoTaskMemFree(p);
    return out;
}
#endif

string r_utils::r_fs::home_dir()
{
#ifdef IS_WINDOWS
    return _known_folder(FOLDERID_Profile, "home");
#else
    auto res = sysconf(_SC_GETPW_R_SIZE_MAX);
    vector<char> buffer(res > 0 ? (size_t)res : (size_t)16384);
    passwd pwd;
    passwd* result = nullptr;
    if(getpwuid_r(getuid(), &pwd, buffer.data(), buffer.size(), &result) != 0 || !result || !pwd.pw_dir)
        R_THROW(("Could not get the path to the home folder."));
    return string(pwd.pw_dir);
#endif
}

string r_utils::r_fs::local_app_data_dir()
{
#if defined(IS_WINDOWS)
    return _known_folder(FOLDERID_LocalAppData, "local application data");
#elif defined(IS_MACOS)
    return home_dir() + "/Library/Application Support";
#else
    auto xdg = getenv("XDG_DATA_HOME");
    if(xdg && xdg[0] == '/')
        return string(xdg);
    return home_dir() + "/.local/share";
#endif
}
