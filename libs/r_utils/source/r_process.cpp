
#include "r_utils/r_process.h"
#include "r_utils/r_file.h"
#include <string.h>
#include <system_error>
#include <thread>
#include <vector>
#if defined(IS_LINUX) || defined(IS_MACOS)
#include <errno.h>
#include <spawn.h>
#endif
#ifdef IS_MACOS
#include <crt_externs.h>
#endif

using namespace r_utils;
using namespace std;
using namespace std::chrono;

#if defined(IS_LINUX) || defined(IS_MACOS)
static vector<string> _split_command(const string& cmd)
{
    vector<string> parts;

    // work left to right
    // if you see whitespace, make command part
    // if you see quote, find terminating quote and make command part

    size_t ps=0, pe=0, cmdLen = cmd.length();
    while(ps < cmdLen)
    {
        bool inQuote = false;

        while(cmd[ps] == ' ' && ps < cmdLen)
        {
            ++ps;
            pe=ps;
        }

        if(cmd[ps] == '"')
            inQuote = true;

        while((inQuote || cmd[pe] != ' ') && pe < cmdLen)
        {
            ++pe;
            if(cmd[pe] == '"')
            {
                if(inQuote)
                {
                    // push command ps+1 -> pe
                    parts.push_back(string(&cmd[ps+1],pe-(ps+1)));
                    inQuote = false;
                    ps = pe+1;
                    break;
                }
                else
                {
                    inQuote = true;
                }
            }
            else if((!inQuote && cmd[pe] == ' ') || pe == cmdLen)
            {
                // push command ps -> pe
                parts.push_back(string(&cmd[ps],pe-ps));
                ps = pe;
                break;
            }
        }
    }

    return parts;
}

// Starts the program and returns its pid; throws if it can't be started.
// posix_spawn and not fork: a forked copy of a program with threads has only
// the thread that forked, but the libraries' memory as it was. Whatever it
// runs of theirs can wait forever for the threads it doesn't have (Mesa's
// cleanup in exit() does), and if the program can't be started, the copy must
// not carry on as a second instance of this one. Here none of our code and none
// of the libraries' runs in the child.
static pid_t _spawn(const vector<string>& parts, bool own_session)
{
    if(parts.empty())
        R_THROW(("No program to start."));

    vector<char*> argv;
    for(auto& p : parts)
        argv.push_back(const_cast<char*>(p.c_str()));
    argv.push_back(nullptr);

#ifdef IS_MACOS
    char** env = *_NSGetEnviron();
#else
    char** env = environ;
#endif

    posix_spawnattr_t attr;
    int res = posix_spawnattr_init(&attr);
    if(res != 0)
        R_THROW(("Unable to start %s: %s", parts[0].c_str(), strerror(res)));

    pid_t pid = -1;
    if(own_session)
        res = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID);
    if(res == 0)
        res = posix_spawn(&pid, argv[0], nullptr, &attr, argv.data(), env);
    posix_spawnattr_destroy(&attr);

    if(res != 0)
        R_THROW(("Unable to start %s: %s", parts[0].c_str(), strerror(res)));
    return pid;
}

// Nobody waits for a detached program, so a thread does: once the program has
// ended, it would stay in the process list until this process ends.
static void _reap_when_done(pid_t pid)
{
    try
    {
        thread([pid](){
            int status;
            while(waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        }).detach();
    }
    catch(const system_error&)
    {
        // No thread to be had. The program runs all the same.
    }
}
#endif

r_process::r_process(const string& cmd, bool detached) :
    _pid(),
    _cmd(cmd),
    _detached(detached)
{
}

r_process::~r_process() noexcept
{
    if(_pid.valid())
    {
#if defined(IS_LINUX) || defined(IS_MACOS)
        int status;
        waitpid(_pid.pid, &status, 0);
#endif
#ifdef IS_WINDOWS
        WaitForSingleObject(_pid.pi.hProcess, INFINITE);
        CloseHandle(_pid.pi.hProcess);
        CloseHandle(_pid.pi.hThread);
#endif
    }
}

void r_process::start()
{
#if defined(IS_LINUX) || defined(IS_MACOS)
#ifdef IS_MACOS
    // On macOS, if using 'open' command, just use system() - it handles detachment perfectly
    if(_detached && _cmd.find("open ") == 0) {
        // Append & to run in background and redirect output to /dev/null to fully detach
        string cmd = _cmd + " > /dev/null 2>&1 &";
        system(cmd.c_str());
        _pid.clear(); // Can't track this process
        return;
    }
#endif
    auto parts = _split_command(_cmd);
#ifdef IS_MACOS
    // On macOS, if the command starts with "open", use sh -c to execute it
    if(!parts.empty() && parts[0] == "open")
        parts = {"/bin/sh", "-c", _cmd};
#endif
    pid_t pid = _spawn(parts, _detached);
    if(_detached)
        _reap_when_done(pid);
    else _pid.pid = pid;
#endif
#ifdef IS_WINDOWS
    STARTUPINFO si;
    ZeroMemory( &si, sizeof(si) );
    si.cb = sizeof(si);
    ZeroMemory( &_pid.pi, sizeof(_pid.pi) );

    // CreateProcess may write to the command line, so give it a copy.
    std::vector<char> cmd_line(_cmd.begin(), _cmd.end());
    cmd_line.push_back('\0');

    if(!CreateProcess(
        NULL,           // No module name (use command line)
        cmd_line.data(),     // Command line
        NULL,           // Process handle not inheritable
        NULL,           // Thread handle not inheritable
        FALSE,          // Set handle inheritance to FALSE
        0,              // No creation flags
        NULL,           // Use parent's environment block
        NULL,           // Use parent's starting directory 
        &si,            // Pointer to STARTUPINFO structure
        &_pid.pi        // Pointer to PROCESS_INFORMATION structure
    ))
    {
        R_THROW(( "CreateProcess failed (%d).\n", GetLastError()));
        return;
    }

    if(_detached)
    {
        // Let it take the foreground (a window it opens comes to the front
        // rather than flashing in the taskbar behind ours), then let it go: no
        // handles kept, so nothing waits on it, as on Linux/macOS.
        AllowSetForegroundWindow(_pid.pi.dwProcessId);
        CloseHandle(_pid.pi.hProcess);
        CloseHandle(_pid.pi.hThread);
        _pid.clear();
    }
#endif
}

r_pid r_process::get_current_pid()
{
    r_pid p;
#ifdef IS_WINDOWS
    p.pi.dwProcessId = GetCurrentProcessId();
#else
    p.pid = getpid();
#endif
    return p;
}

bool r_process::running()
{
    if (_detached)
    {
        return false; // Cannot check status of detached processes
    }
    
    if(_pid.valid())
    {
        int code;
        wait_for(code, milliseconds(1));
        return _pid.valid();
    }
    return false;
}

r_wait_status r_process::wait_for(int& code, milliseconds timeout)
{
#if defined(IS_LINUX) || defined(IS_MACOS)
    auto remaining = timeout;
    while(duration_cast<milliseconds>(remaining).count() > 0)
    {
        auto before = steady_clock::now();

        int status;
        int res = waitpid(_pid.pid, &status, WNOHANG);
        if( res > 0 )
        {
            code = WEXITSTATUS(status);
            _pid.clear();
            return R_PROCESS_EXITED;
        }

        if( res < 0 )
            R_THROW(("Unable to waitpid()."));

        usleep(250000);

        auto after = steady_clock::now();

        auto delta = duration_cast<milliseconds>(after - before);

        if( remaining > delta )
            remaining -= delta;
        else remaining = milliseconds::zero();
    }
#endif
#ifdef IS_WINDOWS
    auto result = WaitForSingleObject(_pid.pi.hProcess, (DWORD)duration_cast<milliseconds>(timeout).count());
    if(result == WAIT_OBJECT_0)
    {
        CloseHandle(_pid.pi.hProcess);
        CloseHandle(_pid.pi.hThread);
        _pid.clear();
        return R_PROCESS_EXITED;
    }
#endif

    return R_PROCESS_WAIT_TIMEDOUT;
}

r_wait_status r_process::wait(int& code)
{
#if defined(IS_LINUX) || defined(IS_MACOS)
    int status;
    waitpid(_pid.pid, &status, 0);
#endif
#ifdef IS_WINDOWS
    WaitForSingleObject(_pid.pi.hProcess, INFINITE);
    CloseHandle(_pid.pi.hProcess);
    CloseHandle(_pid.pi.hThread);
#endif
    _pid.clear();
    return R_PROCESS_EXITED;
}

void r_process::kill()
{
#if defined(IS_LINUX) || defined(IS_MACOS)
    ::kill(-_pid.pid, SIGKILL); //negated pid means kill entire process group id
#endif
#ifdef IS_WINDOWS
    TerminateProcess(_pid.pi.hProcess, 0);
    CloseHandle(_pid.pi.hProcess);
    CloseHandle(_pid.pi.hThread);
#endif
    _pid.clear();
}
