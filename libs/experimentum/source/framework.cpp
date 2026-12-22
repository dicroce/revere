
#include "framework.h"
#include <stdarg.h>
#include <stdlib.h>
#include <time.h>
#include <filesystem>
#include <mutex>
#include <random>
#include <string.h>

#ifdef _WIN32
#include <Windows.h>
#include <io.h>
#include <stdio.h>
#include <strsafe.h>
#include <tchar.h>
#include <process.h>
#else
#include <arpa/inet.h>
#include <dirent.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#endif

using namespace std;

static bool rtf_stdin_is_interactive() {
#ifdef _WIN32
  // _isatty() is not enough here: it reports true for NUL, which is a character
  // device, so a redirected run would still stop for a keypress. GetConsoleMode
  // succeeds only for a real console handle.
  DWORD mode = 0;
  return GetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), &mode) != 0;
#else
  return isatty(fileno(stdin)) != 0;
#endif
}

vector<shared_ptr<test_fixture>>& rtf_get_fixtures() {
  static vector<shared_ptr<test_fixture>> fixtures;
  return fixtures;
}

#ifdef _WIN32
int64_t GetSystemTimeAsUnixTime() {
  // Get the number of seconds since January 1, 1970 12:00am UTC
  // Code released into public domain; no attribution required.

  const int64_t UNIX_TIME_START =
      0x019DB1DED53E8000;  // January 1, 1970 (start of Unix epoch) in "ticks"
  const int64_t TICKS_PER_SECOND = 10000000;  // a tick is 100ns

  FILETIME ft;
  GetSystemTimeAsFileTime(&ft);  // returns ticks in UTC

  // Copy the low and high parts of FILETIME into a LARGE_INTEGER
  // This is so we can access the full 64-bits as an int64_t without causing an
  // alignment fault
  LARGE_INTEGER li;
  li.LowPart = ft.dwLowDateTime;
  li.HighPart = ft.dwHighDateTime;

  // Convert ticks since 1/1/1970 into seconds
  return (li.QuadPart - UNIX_TIME_START) / TICKS_PER_SECOND;
}
#endif

void rtf_usleep(unsigned int usec) {
#ifdef _WIN32
  Sleep(usec / 1000);
#else
  usleep(usec);
#endif
}

string rtf_format(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  const string result = rtf_format(fmt, args);
  va_end(args);
  return result;
}

string rtf_format(const char* fmt, va_list& args) {
  va_list newargs;
  va_copy(newargs, args);
  const int chars_written = vsnprintf(nullptr, 0, fmt, newargs);
  const int len = chars_written + 1;

  vector<char> str(len);

  va_end(newargs);

  va_copy(newargs, args);

  vsnprintf(&str[0], len, fmt, newargs);

  va_end(newargs);

  string formatted(&str[0]);

  return formatted;
}

void rtf_remove_file(const std::string& fileName) {
#ifdef _WIN32
  // Windows implementation
  if (!DeleteFileA(fileName.c_str())) {
    // Handle error if needed
    // GetLastError() can be used to get error details
  }
#else
  // Linux/Unix implementation
  if (unlink(fileName.c_str()) != 0) {
    // Handle error if needed
    // errno contains error details
  }
#endif
}

bool rtf_file_exists(const std::string& fileName) {
#ifdef _WIN32
  return (_access(fileName.c_str(), 0) == 0);
#else
  return (access(fileName.c_str(), 0) == 0);
#endif
}

// Whether nothing on this machine holds the TCP port. (Not on Windows, where this says yes: a port there is not
// checked, only started from a different place by each test process.)
static bool rtf_port_is_free(int port) {
#ifdef _WIN32
  (void)port;
  return true;
#else
  int s = ::socket(AF_INET, SOCK_STREAM, 0);
  if (s < 0)
    return true;
  sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_addr.s_addr = htonl(INADDR_ANY);
  addr.sin_port = htons((uint16_t)port);
  // No SO_REUSEADDR: a port that is listened on, or still closing, is not free.
  const bool free = ::bind(s, (sockaddr*)&addr, sizeof(addr)) == 0;
  ::close(s);
  return free;
#endif
}

// A port for a test to listen on, different for each call. Test processes run at the same time on one machine (several
// people, several checkouts, a build server), so each starts from a place of its own, and a port something already
// holds is skipped: a counter that every process started at 5000 had them all use the same ports, and a test then
// failed to listen, or talked to another process's server.
int rtf_next_port() {
  static std::mutex m;
  static int next = 0;
  std::lock_guard<std::mutex> g(m);
  if (next == 0)
    next = 10000 + (int)(std::random_device()() % 16000);
  while (true) {
    int port = next++;
    if (next > 40000)
      next = 10000;
    if (rtf_port_is_free(port))
      return port;
  }
}

void handle_terminate() {
  printf("\nuncaught exception terminate handler called!\n");
  fflush(stdout);

  std::exception_ptr p = std::current_exception();

  if (p) {
    try {
      std::rethrow_exception(p);
    } catch (std::exception& ex) {
      printf("caught an exception in custom terminate handler: %s, %s:%d\n",
             ex.what(), __FILE__, __LINE__);
    } catch (...) {
      printf("caught an unknown exception in custom terminate handler.\n");
    }
  }
}

bool rtf_ends_with(const string& a, const string& b) {
  if (b.size() > a.size())
    return false;
  return std::equal(a.begin() + a.size() - b.size(), a.end(), b.begin());
}

vector<string> rtf_regular_files_in_dir(const string& dir) {
  vector<string> names;

#ifdef _WIN32
  WIN32_FIND_DATA ffd;
  TCHAR szDir[1024];
  HANDLE hFind;

  StringCchCopyA(szDir, 1024, dir.c_str());
  StringCchCatA(szDir, 1024, "\\*");

  // Find the first file in the directory.

  hFind = FindFirstFileA(szDir, &ffd);

  if (INVALID_HANDLE_VALUE == hFind)
    throw std::runtime_error("Unable to open directory");

  do {
    if (!(ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
      names.push_back(string(ffd.cFileName));
  } while (FindNextFileA(hFind, &ffd) != 0);

  FindClose(hFind);
#else
  DIR* d = opendir(dir.c_str());
  if (!d)
    throw std::runtime_error("Unable to open directory");

  struct dirent* e = readdir(d);

  if (e) {
    do {
      string name(e->d_name);
      if (e->d_type == DT_REG && name != "." && name != "..")
        names.push_back(name);
      e = readdir(d);
    } while (e);
  }

  closedir(d);
#endif

  return names;
}

static std::string g_starting_folder;

std::string rtf_starting_folder() { return g_starting_folder; }

// Prepends `dir` to the search path in the environment variable `name`.
static void rtf_prepend_to_path(const char* name, const std::string& dir) {
#ifdef _WIN32
  const char sep = ';';
#else
  const char sep = ':';
#endif
  const char* was = getenv(name);
  std::string value = dir;
  if (was && *was)
    value += sep + std::string(was);
#ifdef _WIN32
  // The C runtime's copy, and the process's own, which GLib reads.
  _putenv_s(name, value.c_str());
  SetEnvironmentVariableA(name, value.c_str());
#else
  setenv(name, value.c_str(), 1);
#endif
}

// What a test finds in the working directory but must find in the starting
// folder, now that the run works elsewhere: GStreamer's plugins. Revere loads
// them from gstreamer_plugins in its working directory, else from
// GST_PLUGIN_PATH, which gst_init scans too; a build puts them beside the
// test programs on Windows.
static void rtf_point_at_the_starting_folder(const std::filesystem::path& start) {
  std::error_code ec;
  auto gst = start / "gstreamer_plugins";
  if (!std::filesystem::is_directory(gst, ec))
    return;
  rtf_prepend_to_path("GST_PLUGIN_PATH", gst.string());
  // gst_init reads this one instead when it's set.
  if (getenv("GST_PLUGIN_PATH_1_0"))
    rtf_prepend_to_path("GST_PLUGIN_PATH_1_0", gst.string());
}

// Each run works in a folder of its own, made in the folder it was started
// in, and removed at the end. Tests write files by fixed names (true_north.mp4,
// test.db), so two runs side by side in one folder (two copies of one test
// program, or two programs in one build folder) would overwrite and remove
// each other's files. If the folder can't be made, the run works where it
// was started, as before.
class rtf_run_folder {
 public:
  rtf_run_folder() {
    namespace fs = std::filesystem;
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = (int)getpid();
#endif
    std::error_code ec;
    _was = fs::current_path(ec);
    if (ec)
      return;
    g_starting_folder = _was.string();
    rtf_point_at_the_starting_folder(_was);
    for (int i = 0; i < 100; ++i) {
      auto path = _was / rtf_format("ut_run_%d_%d", pid, i);
      if (!fs::create_directory(path, ec)) {
        if (ec)
          return;
        continue;  // left by an earlier run that didn't finish
      }
      fs::current_path(path, ec);
      if (ec) {
        fs::remove(path, ec);
        return;
      }
      _path = path;
      return;
    }
  }
  ~rtf_run_folder() {
    if (_path.empty())
      return;
    std::error_code ec;
    std::filesystem::current_path(_was, ec);
    std::filesystem::remove_all(_path, ec);
    if (ec)
      printf("Couldn't remove this run's folder %s: %s\n",
             _path.string().c_str(), ec.message().c_str());
  }
  rtf_run_folder(const rtf_run_folder&) = delete;
  rtf_run_folder& operator=(const rtf_run_folder&) = delete;

 private:
  std::filesystem::path _was;
  std::filesystem::path _path;
};

int main(int argc, char* argv[]) {
  set_terminate(handle_terminate);
  rtf_run_folder run_folder;

  std::string fixture_name = "";
  std::string test_name = "";
  std::string full_test_name = "";

  // Parse command line arguments
  if (argc > 1) {
    std::string arg1 = argv[1];
    
    // Check if it's in "fixture::test" format
    size_t pos = arg1.find("::");
    if (pos != std::string::npos) {
      fixture_name = arg1.substr(0, pos);
      test_name = arg1.substr(pos + 2);
      // The test names in the framework are stored as "fixture::method"
      full_test_name = arg1;
    } else {
      fixture_name = arg1;
      // Check for separate test name argument
      if (argc > 2) {
        test_name = argv[2];
        full_test_name = fixture_name + "::" + test_name;
      }
    }
  }

  // Print usage info if both fixture and test specified
  if (!fixture_name.empty() && !test_name.empty()) {
    printf("Running specific test: %s::%s\n", fixture_name.c_str(), test_name.c_str());
  } else if (!fixture_name.empty()) {
    printf("Running fixture: %s\n", fixture_name.c_str());
  } else {
    printf("Running all tests\n");
  }

#ifdef _WIN32
  srand((unsigned int)GetSystemTimeAsUnixTime());
#else
  srand(time(0));
#endif

  bool something_failed = false;
  int total_tests_run = 0;

  for (auto& tf : rtf_get_fixtures()) {
    if (!fixture_name.empty())
      if (tf->get_name() != fixture_name)
        continue;

    // Pass the full test name for specific test execution
    int tests_run = tf->run_tests(full_test_name);
    total_tests_run += tests_run;

    if (tf->something_failed()) {
      something_failed = true;
      tf->print_failures();
    }
  }

  // Only print Success/Failure if at least one test was run
  if (total_tests_run > 0) {
    if (!something_failed)
      printf("\nSuccess.\n");
    else
      printf("\nFailure.\n");
  } else {
    printf("\nNo tests were run.\n");
    // Exit with error code if a specific test was requested but not found
    if (!fixture_name.empty() || !test_name.empty()) {
      printf("Error: Requested test not found.\n");
      return 1;
    }
  }

  // Only wait on a keypress when a human is watching; an unattended run (CI,
  // redirected stdin) must never block here.
  if (something_failed && rtf_stdin_is_interactive()) {
#ifdef _WIN32
    if (system("pause") < 0) {
      printf("system() failure.\n");
    }
#else
    if (system("/bin/bash -c 'read -p \"Press Any Key\"'") < 0) {
      printf("system() failure.\n");
    }
#endif
  }

  return something_failed ? 1 : 0;
}
