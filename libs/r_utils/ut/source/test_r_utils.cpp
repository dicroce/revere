
#include "test_r_utils.h"
#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/resource.h>
#endif
#include "r_utils/r_nullable.h"
#include <type_traits>
#include <filesystem>
#include <algorithm>
#include "r_utils/r_string_utils.h"
#include "r_utils/r_weekly_schedule.h"
#include "r_utils/r_stack_trace.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_file.h"
#include "r_utils/r_file_lock.h"
#include "r_utils/r_malloc_tuning.h"
#include "r_utils/r_instance_lock.h"
#include "r_utils/r_app_instance.h"
#include "r_utils/r_direct_file.h"
#include "r_utils/r_dynamic_library.h"
#include "r_utils/r_platform.h"
#include "r_utils/r_process.h"
#include "r_utils/r_std_utils.h"
#include "r_utils/r_restart.h"
#include "r_utils/r_md5.h"
#include "r_utils/r_sha1.h"
#include "r_utils/r_socket.h"
#include "r_utils/r_server_threaded.h"
#include "r_utils/r_ssl_socket.h"
#include "r_utils/r_ssl_server_socket.h"
extern "C" {
#include <mbedtls/ssl_ticket.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
}
#include "r_utils/r_local_api_token.h"
#include "r_utils/r_recorder_id.h"
#include "r_utils/r_tls_fingerprint.h"
#include "r_utils/r_udp_receiver.h"
#include "r_utils/r_udp_sender.h"
#include "r_utils/r_udp_socket.h"
#include "r_utils/r_byte_ptr.h"
#include "r_utils/r_time_utils.h"
#include "r_utils/r_uuid.h"
#include "r_utils/r_blob_tree.h"
#include "r_utils/r_work_q.h"
#include "r_utils/r_timer.h"
#include "r_utils/r_avg.h"
#include "r_utils/r_algorithms.h"
#include "r_utils/r_ring_buffer.h"
#include "r_utils/r_qr_code.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_startup.h"
#include <chrono>
#include <thread>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <vector>
#include <climits>
#include <numeric>
#include <cstdint>
#include <algorithm>
#ifdef IS_WINDOWS
#include <windows.h>
#include <shellapi.h>
#else
#include <unistd.h>
#include <sys/stat.h>
#endif

using namespace std;
using namespace std::chrono;
using namespace r_utils;

REGISTER_TEST_FIXTURE(test_r_utils);

#ifdef WIN32
#pragma warning(push)
#pragma warning(disable: 4127)
#endif

void test_r_utils::setup()
{
    r_raw_socket::socket_startup();
}

void test_r_utils::teardown()
{
    r_raw_socket::socket_cleanup();
}

void test_r_utils::test_string_utils_split()
{
    {
        auto parts = r_string_utils::split("This is a test string.", "test");
        RTF_ASSERT(parts.size() == 2);
        RTF_ASSERT(parts[0] == "This is a ");
        RTF_ASSERT(parts[1] == " string.");
    }
    {
        auto parts = r_string_utils::split("This is a test string.", "BOOM");
        RTF_ASSERT(parts.size() == 1);
        RTF_ASSERT(parts[0] == "This is a test string.");
    }
    {
        auto parts = r_string_utils::split("This is a test string.", ' ');
        RTF_ASSERT(parts.size() == 5);
        RTF_ASSERT(parts[0] == "This");
        RTF_ASSERT(parts[1] == "is");
        RTF_ASSERT(parts[2] == "a");
        RTF_ASSERT(parts[3] == "test");
        RTF_ASSERT(parts[4] == "string.");
    }
    {
        auto parts = r_string_utils::split("foo-bar-baz", "foo-bar-baz");
        RTF_ASSERT(parts.size() == 0);
    }
    {
        auto parts = r_string_utils::split("---This---is---a---test---string.", "---");
        RTF_ASSERT(parts.size() == 5);
        RTF_ASSERT(parts[0] == "This");
        RTF_ASSERT(parts[1] == "is");
        RTF_ASSERT(parts[2] == "a");
        RTF_ASSERT(parts[3] == "test");
        RTF_ASSERT(parts[4] == "string.");

        parts = r_string_utils::split("This---is---a---test---string.---", "---");
        RTF_ASSERT(parts.size() == 5);
        RTF_ASSERT(parts[0] == "This");
        RTF_ASSERT(parts[1] == "is");
        RTF_ASSERT(parts[2] == "a");
        RTF_ASSERT(parts[3] == "test");
        RTF_ASSERT(parts[4] == "string.");

        parts = r_string_utils::split("---This---is---a---test---string.---", "---");
        RTF_ASSERT(parts.size() == 5);
        RTF_ASSERT(parts[0] == "This");
        RTF_ASSERT(parts[1] == "is");
        RTF_ASSERT(parts[2] == "a");
        RTF_ASSERT(parts[3] == "test");
        RTF_ASSERT(parts[4] == "string.");
    }
}

void test_r_utils::test_string_utils_basic_format()
{
    auto str = r_string_utils::format( "I am %d years old and my name is %s.", 44, "Sam");
    RTF_ASSERT(str == "I am 44 years old and my name is Sam.");
}

void test_r_utils::test_string_utils_basic_format_buffer()
{
    char buffer[4096];
    auto truncated = r_string_utils::format_buffer(buffer, 4096, "I am %d years old and my name is %s.", 41, "Sam");
    RTF_ASSERT(truncated == false);
    RTF_ASSERT(string(buffer) == "I am 41 years old and my name is Sam.");
}

void test_r_utils::test_string_utils_numeric_conversion()
{
    {
        // int
        RTF_ASSERT(r_string_utils::s_to_int("-32768") == -32768);
        RTF_ASSERT(r_string_utils::int_to_s(-32768) == "-32768");
        RTF_ASSERT(r_string_utils::s_to_int("32767") == 32767);
        RTF_ASSERT(r_string_utils::int_to_s(32767) == "32767");
    }

    {
        // 8 bit
        RTF_ASSERT(r_string_utils::s_to_uint8("0") == 0);
        RTF_ASSERT(r_string_utils::uint8_to_s(0) == "0");
        RTF_ASSERT(r_string_utils::s_to_uint8("255") == 255);
        RTF_ASSERT(r_string_utils::uint8_to_s(255) == "255");
        RTF_ASSERT(r_string_utils::s_to_int8("-128") == -128);
        RTF_ASSERT(r_string_utils::int8_to_s(-128) == "-128");
        RTF_ASSERT(r_string_utils::s_to_int8("127") == 127);
        RTF_ASSERT(r_string_utils::int8_to_s(127) == "127");
    }

    {
        // 16 bit
        RTF_ASSERT(r_string_utils::s_to_uint16("0") == 0);
        RTF_ASSERT(r_string_utils::uint16_to_s(0) == "0");
        RTF_ASSERT(r_string_utils::s_to_uint16("65535") == 65535);
        RTF_ASSERT(r_string_utils::uint16_to_s(65535) == "65535");
        RTF_ASSERT(r_string_utils::s_to_int16("-32768") == -32768);
        RTF_ASSERT(r_string_utils::int16_to_s(-32768) == "-32768");
        RTF_ASSERT(r_string_utils::s_to_int16("32767") == 32767);
        RTF_ASSERT(r_string_utils::int16_to_s(32767) == "32767");
    }

    {
        // 32 bit
        RTF_ASSERT(r_string_utils::s_to_uint32("0") == 0);
        RTF_ASSERT(r_string_utils::uint32_to_s(0) == "0");
        RTF_ASSERT(r_string_utils::s_to_uint32("4294967295") == 4294967295);
        RTF_ASSERT(r_string_utils::uint32_to_s(4294967295) == "4294967295");
#ifdef IS_WINDOWS
        RTF_ASSERT(r_string_utils::s_to_int32("-2147483648") == -2147483647 - 1);
        RTF_ASSERT(r_string_utils::int32_to_s(-2147483647 - 1) == "-2147483648");
#else
        RTF_ASSERT(r_string_utils::s_to_int32("-2147483648") == -2147483648);
        RTF_ASSERT(r_string_utils::int32_to_s(-2147483648) == "-2147483648");
#endif
        RTF_ASSERT(r_string_utils::s_to_int32("2147483647") == 2147483647);
        RTF_ASSERT(r_string_utils::int32_to_s(2147483647) == "2147483647");
    }

    {
        // 64 bit
        RTF_ASSERT(r_string_utils::s_to_uint64("0") == 0);
        RTF_ASSERT(r_string_utils::uint64_to_s(0) == "0");
        RTF_ASSERT(r_string_utils::s_to_uint64("18446744073709551615") == 18446744073709551615LLU);
        RTF_ASSERT(r_string_utils::uint64_to_s(18446744073709551615LLU) == "18446744073709551615");

#ifdef IS_WINDOWS
        RTF_ASSERT(r_string_utils::s_to_int64("-9223372036854775808") == LLONG_MIN);
        RTF_ASSERT(r_string_utils::int64_to_s(LLONG_MIN) == "-9223372036854775808");
        RTF_ASSERT(r_string_utils::s_to_int64("9223372036854775807") == LLONG_MAX);
        RTF_ASSERT(r_string_utils::int64_to_s(LLONG_MAX) == "9223372036854775807");
#else
        RTF_ASSERT(r_string_utils::s_to_int64("-9223372036854775808") == LONG_LONG_MIN);
        RTF_ASSERT(r_string_utils::int64_to_s(LONG_LONG_MIN) == "-9223372036854775808");
        RTF_ASSERT(r_string_utils::s_to_int64("9223372036854775807") == LONG_LONG_MAX);
        RTF_ASSERT(r_string_utils::int64_to_s(LONG_LONG_MAX) == "9223372036854775807");
#endif
    }
}

void test_r_utils::test_string_utils_base64_encode()
{
    uint8_t buf[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };
    const string encodedData = r_string_utils::to_base64(&buf[0], sizeof(buf));

    RTF_ASSERT(encodedData == "AQIDBAUGBwgJCg==");
}

void test_r_utils::test_string_utils_base64_decode()
{
    uint8_t buf[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10 };

    const string encodedData = "AQIDBAUGBwgJCg==";
    auto decoded = r_string_utils::from_base64(encodedData);

    RTF_ASSERT(memcmp(buf, &decoded[0], 10) == 0);
}

void test_r_utils::test_stack_trace()
{
    auto s = r_stack_trace::get_stack();
    RTF_ASSERT(!s.empty());
}

// get_stack() runs inside every r_exception constructor, so it has to be
// cheap: no per-frame subprocess (atos/addr2line) unless explicitly enabled.
// 200 captures well under a second is the budget; the old popen path took
// seconds for ONE capture.
void test_r_utils::test_stack_trace_is_cheap()
{
    RTF_ASSERT(!r_stack_trace::symbolize_enabled());

    auto start = std::chrono::steady_clock::now();
    std::string s;
    for(int i = 0; i < 200; ++i)
        s = r_stack_trace::get_stack();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    RTF_ASSERT(ms < 1000);

    // Still useful: frames carry the function name plus image/offset so they
    // can be symbolized offline.
    RTF_ASSERT(s.find("test_stack_trace_is_cheap") != std::string::npos);
    RTF_ASSERT(s.find("[base 0x") != std::string::npos);
}

// What test_stack_trace_concurrent's traces name. Outside a lambda, not static
// and not inlined: on Linux and macOS a trace's names come from dladdr(), which
// on Linux sees only exported symbols.
#ifdef IS_WINDOWS
__declspec(noinline)
#else
__attribute__((noinline))
#endif
void r_utils_ut_concurrent_throw()
{
    R_THROW(("concurrent"));
}

// Exceptions are thrown on many threads at once. On Windows the trace goes
// through DbgHelp, which is single-threaded; unserialized SymInitialize /
// SymCleanup pairs corrupted the heap (0xc0000374) in production.
void test_r_utils::test_stack_trace_concurrent()
{
    std::atomic<int> named{0};
    std::vector<std::thread> threads;
    for(int t = 0; t < 8; ++t)
    {
        threads.emplace_back([&](){
            for(int i = 0; i < 100; ++i)
            {
                try { r_utils_ut_concurrent_throw(); }
                catch(const r_exception& ex)
                {
                    if(std::string(ex.what()).find("r_utils_ut_concurrent_throw") != std::string::npos)
                        ++named;
                }
            }
        });
    }
    for(auto& th : threads)
        th.join();
    RTF_ASSERT(named == 800);
}

void test_1()
{
    R_THROW(("Hey, some shiz went wrong!"));
}

void test_2(){test_1();}
void test_3(){test_2();}
void test_4(){test_3();}
void test_5(){test_4();}
void test_6(){test_5();}
void test_7(){test_6();}
void test_8(){test_7();}
void test_9(){test_8();}
void test_10(){test_9();}
void test_11(){test_10();}
void test_12(){test_11();}
void test_13(){test_12();}
void test_14(){test_13();}
void test_15(){test_14();}

void test_r_utils::test_stack_trace_exception()
{
    string what;
    try
    {
        test_15();
    }
    catch(const std::exception& e)
    {
        what = e.what();
    }

    RTF_ASSERT(what.length() > 0);
}

void test_r_utils::test_read_file()
{
    {
        auto f = r_file::open("foo.txt", "w+");
        //can use libc file calls on f
        fprintf(f, "Hello %s!\n", "World");
    }

    {
        auto fb = r_fs::read_file("foo.txt");
        string s((char*)&fb[0], fb.size());
        RTF_ASSERT(r_string_utils::contains(s, "Hello World!"));
    }

    r_fs::remove_file("foo.txt");
}

void test_r_utils::test_mkdir_p_concurrent()
{
    // Many threads making the same new directory at once (like two vision
    // windows starting together): none throws, and it exists afterwards.
    for(int round = 0; round < 20; ++round)
    {
        auto top = r_fs::temp_file_name(".", "mkd_");
        auto dir = top + PATH_SLASH + "logs" + PATH_SLASH;
        atomic<int> failures {0};
        atomic<bool> go {false};
        vector<thread> threads;
        for(int i = 0; i < 8; ++i)
        {
            threads.emplace_back([&](){
                while(!go) {}
                try { r_fs::mkdir_p(dir); }
                catch(...) { ++failures; }
            });
        }
        go = true;
        for(auto& t : threads)
            t.join();
        RTF_ASSERT(failures == 0);
        RTF_ASSERT(r_fs::is_dir(dir));
        r_fs::rmdir(top + PATH_SLASH + "logs");
        r_fs::rmdir(top);
    }
}

void test_r_utils::test_mkdir_p_over_file()
{
    // A file where the directory should be is still an error.
    auto path = r_fs::temp_file_name(".", "mkf_");
    {
        auto f = r_file::open(path, "w+");
        fprintf(f, "not a directory");
    }
    bool threw = false;
    string msg;
    try { r_fs::mkdir_p(path); }
    catch(const exception& e) { threw = true; msg = r_string_utils::split(string(e.what()), '\n').front(); }
    RTF_ASSERT(threw);
    // It says which directory, and why: the OS's reason in brackets after the path.
    RTF_ASSERT(msg.find("Unable to make directory: " + path + " (") != string::npos);
    RTF_ASSERT(msg.size() > msg.find(path) + path.size() + 3 && msg.back() == ')');

    // A directory under the file fails the same way, from the deepest one it gets to.
    threw = false;
    try { r_fs::mkdir_p(path + PATH_SLASH + "logs"); }
    catch(const exception& e) { threw = true; msg = r_string_utils::split(string(e.what()), '\n').front(); }
    RTF_ASSERT(threw);
    RTF_ASSERT(msg.find("Unable to make directory: ") != string::npos && msg.back() == ')');
    r_fs::remove_file(path);
}

// Files in dir, by name.
static vector<string> _files_in(const string& dir)
{
    vector<string> names;
    for(auto& e : std::filesystem::directory_iterator(dir))
        names.push_back(e.path().filename().string());
    sort(names.begin(), names.end());
    return names;
}

void test_r_utils::test_atomic_write_file()
{
    auto dir = r_fs::temp_file_name(".", "awf_");
    r_fs::mkdir(dir);
    auto path = dir + PATH_SLASH + "cfg.json";

    // New file.
    string first = "{\"a\": 1}";
    r_fs::atomic_write_file((const uint8_t*)first.data(), first.size(), path);
    auto fb = r_fs::read_file(path);
    RTF_ASSERT(string((char*)fb.data(), fb.size()) == first);

    // Replacing a longer file with a shorter one leaves exactly the new bytes.
    string longer(10000, 'x');
    r_fs::atomic_write_file((const uint8_t*)longer.data(), longer.size(), path);
    string shorter = "{}";
    r_fs::atomic_write_file((const uint8_t*)shorter.data(), shorter.size(), path);
    fb = r_fs::read_file(path);
    RTF_ASSERT(string((char*)fb.data(), fb.size()) == shorter);

    // No temp file is left behind.
    RTF_ASSERT(_files_in(dir) == vector<string>{"cfg.json"});

    // A write that can't happen (no such directory) throws and leaves nothing.
    auto missing = dir + PATH_SLASH + "nope" + PATH_SLASH + "cfg.json";
    bool threw = false;
    try { r_fs::atomic_write_file((const uint8_t*)first.data(), first.size(), missing); }
    catch(const exception&) { threw = true; }
    RTF_ASSERT(threw);
    RTF_ASSERT(_files_in(dir) == vector<string>{"cfg.json"});

    std::filesystem::remove_all(dir);
}

void test_r_utils::test_quarantine_file()
{
    auto dir = r_fs::temp_file_name(".", "qf_");
    r_fs::mkdir(dir);
    auto path = dir + PATH_SLASH + "cfg.json";

    string bad = "{\"camera_answers\": {\"cam";
    r_fs::write_file((const uint8_t*)bad.data(), bad.size(), path);
    auto moved = r_fs::quarantine_file(path);
    RTF_ASSERT(!r_fs::file_exists(path));
    RTF_ASSERT(r_string_utils::starts_with(moved, path + ".bad-"));
    auto fb = r_fs::read_file(moved);
    RTF_ASSERT(string((char*)fb.data(), fb.size()) == bad);

    // A second bad file in the same second doesn't replace the first.
    r_fs::write_file((const uint8_t*)bad.data(), bad.size(), path);
    auto moved2 = r_fs::quarantine_file(path);
    RTF_ASSERT(moved2 != moved);
    RTF_ASSERT(r_fs::file_exists(moved) && r_fs::file_exists(moved2));

    std::filesystem::remove_all(dir);
}

void test_r_utils::test_stat()
{
    {
        auto f = r_file::open("foo.txt", "w+");
        //can use libc file calls on f
        fprintf(f, "Hello %s!\n", "World");
    }

    {
        r_fs::r_file_info rfi;
        r_fs::stat("foo.txt", &rfi);
#ifdef IS_WINDOWS
        RTF_ASSERT(rfi.file_size == 14); // windows has CR/LF for \n so it needs one more byte
#else
        RTF_ASSERT(rfi.file_size == 13);
#endif
    }

    r_fs::remove_file("foo.txt");
}

void test_r_utils::test_file_lock()
{
    {
        auto lockFile = r_file::open("lockfile", "w+");
        fprintf(lockFile, "Hello %s!\n", "World");
    }

    {
        auto lockFile = r_file::open("lockfile", "r+");
        auto otherFile = r_file::open("lockfile", "r+");

        int state = 42;

        r_file_lock fileLock(r_fs::fileno(lockFile));

        thread t;

        {
            r_file_lock_guard g(fileLock);

            t = thread([&](){
                    r_file_lock newLock(r_fs::fileno(otherFile));
                    r_file_lock_guard g(newLock);
                    state = 43;
                });

            std::this_thread::sleep_for(std::chrono::microseconds(250000));

            RTF_ASSERT(state == 42);
        }

        std::this_thread::sleep_for(std::chrono::microseconds(100000));

        RTF_ASSERT(state == 43);

        t.join();
    }

    r_fs::remove_file("lockfile");
}

void test_r_utils::test_shared_file_lock()
{
    {
        auto lockFile = r_file::open("lockfile", "w+");
        fprintf(lockFile, "Hello %s!\n", "World");
    }

    {
        auto lockFile = r_file::open("lockfile", "r+");

        auto otherFileA = r_file::open( "lockfile", "r+" );
        auto otherFileB = r_file::open( "lockfile", "r+" );

        int state = 42;  // initially state is 42,

        // But then we fire up two threads with a shared lock

        thread t1([&](){
                r_file_lock newLock( r_fs::fileno( otherFileA ) );
                r_file_lock_guard g( newLock, false );
                ++state;
                std::this_thread::sleep_for(std::chrono::microseconds(500000));
            });

        thread t2([&](){
                r_file_lock newLock( r_fs::fileno( otherFileB ) );
                r_file_lock_guard g( newLock, false );
                ++state;
                std::this_thread::sleep_for(std::chrono::microseconds(500000));
            });

        std::this_thread::sleep_for(std::chrono::microseconds(250000));

        {
            r_file_lock newLock( r_fs::fileno( lockFile ) );
            r_file_lock_guard g( newLock );
            // since the above shared locks must be let go before an exclusive can be acquired, then we know at this point
            // state should be 44.
            RTF_ASSERT( state == 44 );
        }

        t2.join();
        t1.join();
    }

    r_fs::remove_file("lockfile");
}

void test_r_utils::test_md5_basic()
{
    r_md5 md5;
    string msg = "Beneath this mask there is an idea, Mr. Creedy, and ideas are bulletproof.";
    md5.update((uint8_t*)msg.c_str(), msg.length());
    md5.finalize();
    auto output = md5.get_as_string();
    RTF_ASSERT(output == "68cc4c2cbf04714ffd2b4306376410b8");
}

void test_r_utils::test_client_server()
{
    const vector<string> addrs = {"127.0.0.1"};

    int port = RTF_NEXT_PORT();

    for( auto addr : addrs )
    {
        thread t([&](){
            r_socket server_sok;
            server_sok.bind( port, addr );
            server_sok.listen();
            auto connected = server_sok.accept();

            unsigned int val = 0;
            connected.recv(&val, 4);
            val+=1;
            connected.send(&val, 4);
        });

        std::this_thread::sleep_for(std::chrono::microseconds(250000));

        unsigned int val = 41;
        r_socket client_sok;

        client_sok.connect(addr, port);

        // Test get_peer_ip()
        RTF_ASSERT_NO_THROW( client_sok.get_peer_ip() );
        RTF_ASSERT( client_sok.get_peer_ip() != "0.0.0.0" );

        // Test get_local_ip()
        RTF_ASSERT_NO_THROW( client_sok.get_local_ip() );
        RTF_ASSERT( client_sok.get_local_ip() != "0.0.0.0" );

        client_sok.send( &val, 4 );
        client_sok.recv( &val, 4 );

        RTF_ASSERT( val == 42 );
        t.join();
    }
}

void test_r_utils::test_socket_move_constructable()
{
    r_socket sokA;
    sokA.connect( "www.google.com", 80 );
    string query = "GET /\r\n\r\n";
    r_socket sokB = std::move(sokA); // move ctor
    r_networking::r_send(sokB, query.c_str(), query.length());
    char buffer[1024];
    memset( buffer, 0, 1024 );
    r_networking::r_recv(sokB, buffer, 1023);
    sokB.close();
    string response = buffer;
    RTF_ASSERT( r_string_utils::contains(response, "google") );
    RTF_ASSERT( sokA._sok._sok == -1 );
}

void test_r_utils::test_socket_move_assignable()
{
    r_socket sokA;
    sokA.connect( "www.google.com", 80 );
    string query = "GET /\r\n\r\n";
    r_socket sokB;
    sokB = std::move(sokA); // move assignment
    r_networking::r_send(sokB, query.c_str(), query.length());
    char buffer[1024];
    memset( buffer, 0, 1024 );
    r_networking::r_recv(sokB, buffer, 1023);
    sokB.close();
    string response = buffer;
    RTF_ASSERT( r_string_utils::contains(response, "google") );
    RTF_ASSERT( sokA._sok._sok == -1 );
}

void test_r_utils::test_socket_close_warm_socket()
{
    int port = RTF_NEXT_PORT();

    thread t([&](){
        r_socket serverSocket;

        serverSocket.bind( port, "127.0.0.1" );

        serverSocket.listen();

        auto clientSocket = serverSocket.accept();

        uint32_t val = 0;
        clientSocket.recv( &val, 4 );

        val = val + 1;

        clientSocket.send( &val, 4 );
    });

    std::this_thread::sleep_for(std::chrono::microseconds(250000));
    r_socket socket;

    RTF_ASSERT_NO_THROW( socket.connect( "127.0.0.1", port ) );

    uint32_t val = 41;

    socket.send( &val, 4 );

    socket.recv( &val, 4 );

    RTF_ASSERT( val == 42 );

    socket.close();

    RTF_ASSERT( socket._sok._sok == -1 );

    t.join();
}

void test_r_utils::test_socket_wont_block()
{
    int port = RTF_NEXT_PORT();

    thread t([&](){
        r_socket server_sok;
        server_sok.bind( port );
        server_sok.listen();
        auto connected = server_sok.accept();
        unsigned int val = 13;
        uint64_t timeout = 5000;
        if( connected.wait_till_send_wont_block( timeout ) )
            connected.send( &val, 4 );
    });

    std::this_thread::sleep_for(std::chrono::microseconds(250000));

    bool read_thirteen = false;

    r_socket client_sok;
    client_sok.connect( "127.0.0.1", port );
    uint64_t timeout = 5000;
    if( client_sok.wait_till_recv_wont_block( timeout ) )
    {
        unsigned int val = 0;
        client_sok.recv( &val, 4 );
        if( val == 13 )
            read_thirteen = true;
    }
    
    RTF_ASSERT( read_thirteen == true );

    t.join();
}

// A recorder with a few dozen cameras has more than 1024 descriptors open. select() cannot wait on those (FD_SET past the
// end of its set smashed the stack), so connecting and waiting must work on a descriptor above that.
// Raises the descriptor limit and opens descriptors up to 1100 so the next sockets get numbers above FD_SETSIZE (1024).
// When the limit can't be raised it says so on stderr and returns false: a test that quietly checked nothing would
// look like a pass.
// Windows has no such limit to test: a SOCKET is a handle, not a small number, and its select() counts sockets.
#ifdef IS_WINDOWS
static bool fill_descriptors_past_select_limit(std::vector<int>&, const char*)
{
    return false;
}
static void close_descriptors(const std::vector<int>&)
{
}
#else
static void close_descriptors(const std::vector<int>& filler)
{
    for(int fd : filler)
        ::close(fd);
}
static bool fill_descriptors_past_select_limit(std::vector<int>& filler, const char* test_name)
{
    struct rlimit lim;
    RTF_ASSERT( getrlimit(RLIMIT_NOFILE, &lim) == 0 );
    const rlim_t wanted = 1300;
    if(lim.rlim_cur < wanted)
    {
        lim.rlim_cur = (lim.rlim_max < wanted) ? lim.rlim_max : wanted;
        setrlimit(RLIMIT_NOFILE, &lim);
        getrlimit(RLIMIT_NOFILE, &lim);
    }
    if(lim.rlim_cur < wanted)
    {
        fprintf(stderr, "SKIPPED %s: the descriptor limit is %llu and cannot be raised to %llu, so no descriptor above 1024 can be made; "
                        "this test checked nothing\n", test_name, (unsigned long long)lim.rlim_cur, (unsigned long long)wanted);
        return false;
    }
    for(int fd = ::open("/dev/null", O_RDONLY); fd >= 0; fd = (fd < 1100) ? ::open("/dev/null", O_RDONLY) : -1)
        filler.push_back(fd);
    return true;
}
#endif

void test_r_utils::test_socket_with_a_descriptor_past_select_limit()
{
    std::vector<int> filler;
    if(!fill_descriptors_past_select_limit(filler, "test_socket_with_a_descriptor_past_select_limit"))
        return;

    int port = RTF_NEXT_PORT();

    thread t([&](){
        r_socket server_sok;
        server_sok.bind( port );
        server_sok.listen();
        auto connected = server_sok.accept();
        unsigned int val = 13;
        uint64_t timeout = 5000;
        if( connected.wait_till_send_wont_block( timeout ) )
            connected.send( &val, 4 );
    });

    std::this_thread::sleep_for(std::chrono::microseconds(250000));

    bool read_thirteen = false;
    {
        r_socket client_sok;
        client_sok.connect( "127.0.0.1", port );
        uint64_t timeout = 5000;
        if( client_sok.wait_till_recv_wont_block( timeout ) )
        {
            unsigned int val = 0;
            client_sok.recv( &val, 4 );
            read_thirteen = (val == 13);
        }
    }

    t.join();
    close_descriptors(filler);

    RTF_ASSERT( read_thirteen == true );
}

// shutdown() from another thread ends a wait_till_recv_wont_block() that has a long timeout, whichever platform: on
// Windows select() is not woken by it, so the wait checks the shutdown between short slices.
void test_r_utils::test_raw_socket_shutdown_wakes_a_waiting_recv()
{
    using namespace std::chrono;

    int port = RTF_NEXT_PORT();
    std::atomic<bool> stop_server(false);

    thread server([&](){
        r_raw_socket listener;
        listener.bind( port, "127.0.0.1" );
        listener.listen();
        auto connected = listener.accept();
        // Holds the connection open and says nothing.
        while(!stop_server)
            std::this_thread::sleep_for(milliseconds(10));
    });

    std::this_thread::sleep_for(milliseconds(250));

    r_raw_socket client;
    client.connect( "127.0.0.1", port );

    std::atomic<bool> woke_to_read(false);
    std::atomic<int64_t> waited_ms(-1);
    thread waiter([&](){
        uint64_t millis = 20000;
        auto start = steady_clock::now();
        woke_to_read = client.wait_till_recv_wont_block( millis );
        waited_ms = duration_cast<milliseconds>( steady_clock::now() - start ).count();
    });

    std::this_thread::sleep_for(milliseconds(300));
    RTF_ASSERT( waited_ms == -1 );          // nothing to read: still waiting
    client.shutdown();
    RTF_ASSERT( client._shut );             // what the Windows wait looks at between its slices
    waiter.join();

    // Woken long before the 20 s (slices of 100 ms on Windows and macOS), and told it won't block: its recv() sees the end.
    RTF_ASSERT( woke_to_read );
    RTF_ASSERT( waited_ms >= 0 && waited_ms < 3000 );
    char c = 0;
    RTF_ASSERT( client.recv( &c, 1 ) <= 0 );

    // A shut down socket answers at once, every time.
    uint64_t again = 20000;
    RTF_ASSERT( client.wait_till_recv_wont_block( again ) );

    client.close();
    stop_server = true;
    server.join();
}

// close() from another thread ends a long wait too, and the wait says false (the socket is gone): on Windows and
// macOS the wait looks at whether its socket is still the object's between its slices.
void test_r_utils::test_raw_socket_close_ends_a_waiting_recv()
{
    using namespace std::chrono;

    int port = RTF_NEXT_PORT();
    std::atomic<bool> stop_server(false);

    thread server([&](){
        r_raw_socket listener;
        listener.bind( port, "127.0.0.1" );
        listener.listen();
        auto connected = listener.accept();
        while(!stop_server)
            std::this_thread::sleep_for(milliseconds(10));
    });

    std::this_thread::sleep_for(milliseconds(250));

    r_raw_socket client;
    client.connect( "127.0.0.1", port );

    std::atomic<bool> will_not_block(true);
    std::atomic<int64_t> waited_ms(-1);
    thread waiter([&](){
        uint64_t millis = 20000;
        auto start = steady_clock::now();
        will_not_block = client.wait_till_recv_wont_block( millis );
        waited_ms = duration_cast<milliseconds>( steady_clock::now() - start ).count();
    });

    std::this_thread::sleep_for(milliseconds(300));
    RTF_ASSERT( waited_ms == -1 );
    client.close();
    waiter.join();

    RTF_ASSERT( !will_not_block );
    RTF_ASSERT( waited_ms >= 0 && waited_ms < 3000 );

    stop_server = true;
    server.join();
}

// A shutdown belongs to the socket it was made on: a new socket from create() on the same object waits normally, a
// socket accepted from a listener starts clean, and a moved socket takes the shutdown with it.
void test_r_utils::test_raw_socket_shutdown_belongs_to_the_socket()
{
    using namespace std::chrono;

    int port = RTF_NEXT_PORT();
    std::atomic<int> accepted(0);
    std::atomic<bool> stop_server(false);

    thread server([&](){
        r_raw_socket listener;
        listener.bind( port, "127.0.0.1" );
        listener.listen();
        std::vector<r_raw_socket> held;
        while(accepted < 2)
        {
            held.push_back(listener.accept());
            ++accepted;
        }
        while(!stop_server)
            std::this_thread::sleep_for(milliseconds(10));
    });

    std::this_thread::sleep_for(milliseconds(250));

    r_raw_socket sok;
    sok.connect( "127.0.0.1", port );
    sok.shutdown();
    uint64_t t0 = 5000;
    RTF_ASSERT( sok.wait_till_recv_wont_block( t0 ) );

    // Moved: the shutdown goes with the socket, and the one moved from has none left.
    r_raw_socket moved( std::move(sok) );
    uint64_t t1 = 5000;
    RTF_ASSERT( moved.wait_till_recv_wont_block( t1 ) );
    RTF_ASSERT( !sok._shut );

    // Closed and connected again on the same object: a new socket, not shut down, so it waits out its timeout.
    moved.close();
    moved.connect( "127.0.0.1", port );
    RTF_ASSERT( !moved._shut );
    uint64_t t2 = 300;
    auto start = steady_clock::now();
    RTF_ASSERT( !moved.wait_till_recv_wont_block( t2 ) );
    auto waited = duration_cast<milliseconds>( steady_clock::now() - start ).count();
    RTF_ASSERT( waited >= 250 );

    moved.close();
    stop_server = true;
    server.join();
}

void test_r_utils::test_socket_connect_timeout()
{
    using namespace std::chrono;

    // A host that never answers (a TEST-NET-1 address: reserved, unroutable).
    // A blocking connect waited ~21 s for this on Windows.
    {
        r_socket sok;
        sok.set_io_timeout( 1000 );
        auto start = steady_clock::now();
        bool threw = false;
        try { sok.connect( "192.0.2.1", 80 ); }
        catch( r_socket_connect_exception& ) { threw = true; }
        auto elapsed = duration_cast<milliseconds>( steady_clock::now() - start ).count();
        RTF_ASSERT( threw );
        RTF_ASSERT( elapsed < 3000 );
    }

    // Nothing listening: refused at once, not after the timeout.
    {
        int port = RTF_NEXT_PORT();
        r_socket sok;
        sok.set_io_timeout( 5000 );
        auto start = steady_clock::now();
        bool threw = false;
        try { sok.connect( "127.0.0.1", port ); }
        catch( r_socket_connect_exception& ) { threw = true; }
        auto elapsed = duration_cast<milliseconds>( steady_clock::now() - start ).count();
        RTF_ASSERT( threw );
        RTF_ASSERT( elapsed < 4500 );
    }

    // A listener: connects, and the socket is blocking again for send/recv.
    {
        int port = RTF_NEXT_PORT();
        r_socket server_sok;
        server_sok.bind( port );
        server_sok.listen();

        thread t([&](){
            auto connected = server_sok.accept();
            unsigned int val = 13;
            connected.send( &val, 4 );
        });

        r_socket client_sok;
        client_sok.set_io_timeout( 2000 );
        client_sok.connect( "127.0.0.1", port );
        unsigned int val = 0;
        int got = 0;
        while( got < 4 )
        {
            int n = client_sok.recv( ((char*)&val) + got, 4 - got );
            if( n <= 0 )
                break;
            got += n;
        }
        RTF_ASSERT( got == 4 && val == 13 );
        t.join();
    }
}

void test_r_utils::test_buffered()
{
    r_socket sok;
    sok.connect( "www.google.com", 80 );

    string query = "GET /\r\n\r\n";
    r_networking::r_send(sok, query.c_str(), query.length());

    char buffer[1024];
    memset( buffer, 0, 1024 );
    r_networking::r_recv(sok, buffer, 1023);

    sok.close();
    string response = buffer;
    RTF_ASSERT( r_string_utils::contains(response, "google") );
}

void test_r_utils::test_ssl_socket_connect_to_example_com()
{
    r_utils::r_ssl_socket sock(true);

    sock.connect("example.com", 443);

    RTF_ASSERT(sock.valid());

    const std::string request =
        "GET / HTTP/1.1\r\n"
        "Host: example.com\r\n"
        "Connection: close\r\n"
        "\r\n";

    r_networking::r_send(sock, request.data(), request.size());

    uint8_t buffer[4096] = {0};
    int received = r_networking::r_recv(sock, buffer, 1024);

    printf("buffer: %s\n", buffer);

    std::string response((char*)buffer);

    // Basic validation that we got an HTTP response
    RTF_ASSERT(response.find("HTTP/1.1") != std::string::npos);
    RTF_ASSERT(response.find("200 OK") != std::string::npos);
}

void test_r_utils::test_ssl_socket_connect_to_google()
{
    r_utils::r_ssl_socket sock(true);

    sock.connect("www.google.com", 443);

    RTF_ASSERT(sock.valid());

    const std::string request =
        "GET / HTTP/1.1\r\n"
        "Host: www.google.com\r\n"
        "Connection: close\r\n"
        "\r\n";

    r_networking::r_send(sock, request.data(), request.size());

    uint8_t buffer[4096] = {0};
    int received = r_networking::r_recv(sock, buffer, 1024);

    std::string response((char*)buffer);

    // Basic validation that we got an HTTP response
    RTF_ASSERT(response.find("HTTP/1.1") != std::string::npos);
    // Google might return various status codes (200, 301, etc.) but should at least be HTTP
    RTF_ASSERT(r_string_utils::contains(response, "google"));
}

// The decision after a Windows handshake: only a certificate that is good but for its root not being one held may
// be accepted, and only when the operating system says it trusts it.
void test_r_utils::test_ssl_socket_accepts_verify_result()
{
    int asked = 0;
    auto yes = [&]() { ++asked; return true; };
    auto no = [&]() { ++asked; return false; };

    // Verified in every way: accepted without asking the system.
    RTF_ASSERT(r_ssl_socket::accepts_verify_result(0, no));
    RTF_ASSERT_EQUAL(asked, 0);

    // Only "not trusted": the system decides.
    RTF_ASSERT(r_ssl_socket::accepts_verify_result(MBEDTLS_X509_BADCERT_NOT_TRUSTED, yes));
    RTF_ASSERT(!r_ssl_socket::accepts_verify_result(MBEDTLS_X509_BADCERT_NOT_TRUSTED, no));
    RTF_ASSERT_EQUAL(asked, 2);

    // Anything else is refused, whatever the system says, and it isn't even asked: expired, a name that doesn't match,
    // revoked, a weak algorithm, never verified, and not-trusted together with any of them.
    asked = 0;
    const uint32_t others[] = {
        MBEDTLS_X509_BADCERT_EXPIRED, MBEDTLS_X509_BADCERT_CN_MISMATCH, MBEDTLS_X509_BADCERT_REVOKED,
        MBEDTLS_X509_BADCERT_BAD_MD, MBEDTLS_X509_BADCERT_BAD_PK, MBEDTLS_X509_BADCERT_FUTURE,
        MBEDTLS_X509_BADCERT_SKIP_VERIFY, MBEDTLS_X509_BADCERT_OTHER, 0xFFFFFFFFu,
        MBEDTLS_X509_BADCERT_NOT_TRUSTED | MBEDTLS_X509_BADCERT_EXPIRED,
        MBEDTLS_X509_BADCERT_NOT_TRUSTED | MBEDTLS_X509_BADCERT_CN_MISMATCH,
        MBEDTLS_X509_BADCERT_NOT_TRUSTED | MBEDTLS_X509_BADCERT_BAD_MD,
    };
    for(auto f : others)
        RTF_ASSERT(!r_ssl_socket::accepts_verify_result(f, yes));
    RTF_ASSERT_EQUAL(asked, 0);

    // No system check to ask at all: refused.
    RTF_ASSERT(!r_ssl_socket::accepts_verify_result(MBEDTLS_X509_BADCERT_NOT_TRUSTED, std::function<bool()>()));
}

namespace
{

// How a connection with authentication on ended: taken; refused for its certificate, with the connection closed; or
// never made (no network, the site down, a timeout), which says nothing about certificates. `error` gets the reason.
// Both ways a certificate is refused say so: the handshake's "X509 - Certificate verification failed", and the check
// after it (Windows) "Certificate verification failed".
enum class tls_outcome { accepted, certificate_refused, not_connected };

tls_outcome tls_connect_with_auth(const string& host, int port, string& error)
{
    r_ssl_socket sock(true);
    try
    {
        sock.connect(host, port);
    }
    catch(const std::exception& e)
    {
        error = e.what();
        const bool certificate = error.find("erification failed") != string::npos;
        // The reason only: what() goes on with the stack trace.
        error = error.substr(0, error.find('\n'));
        if(!certificate)
            return tls_outcome::not_connected;
        return sock.valid() ? tls_outcome::accepted : tls_outcome::certificate_refused;
    }
    return tls_outcome::accepted;
}

}

// Bad certificates stay refused with authentication on, however the roots are looked up: expired, the wrong name,
// self-signed, and a root nobody trusts (badssl.com, end to end), and a local server with its own self-signed
// certificate. A refusal closes the connection. A bad certificate taken always fails the test; a site that can't be
// reached is skipped, with the reason, once the others are checked.
void test_r_utils::test_ssl_socket_still_refuses_bad_certificates()
{
    auto refused = [](const char* host, int port) {
        string error;
        return tls_connect_with_auth(host, port, error) == tls_outcome::certificate_refused;
    };

    // A local server with a self-signed certificate: not trusted by anything, a certificate for 127.0.0.1.
    {
        auto pems = r_ssl_server_config::generate_self_signed();
        auto cfg = make_shared<r_ssl_server_config>(pems.first, pems.second);
        r_ssl_server_socket listener(cfg);
        int port = 0;
        for(int i = 0; i < 10 && port == 0; ++i)
        {
            int p = RTF_NEXT_PORT();
            try { listener.bind(p, "127.0.0.1"); port = p; } catch(...) {}
        }
        RTF_ASSERT(port != 0);
        listener.listen();
        atomic<bool> done{false};
        thread server([&]() {
            try
            {
                auto conn = listener.accept();
                uint64_t ms = 3000;
                conn.wait_till_recv_wont_block(ms);
                while(!done)
                    this_thread::sleep_for(chrono::milliseconds(20));
            }
            catch(...) {}
        });
        bool local_refused = refused("127.0.0.1", port);
        done = true;
        server.join();
        RTF_ASSERT(local_refused);
    }

    // The network, end to end: each bad certificate refused for its certificate. One taken fails at once.
    string unreached;
    for(auto host : {"expired.badssl.com", "wrong.host.badssl.com", "self-signed.badssl.com", "untrusted-root.badssl.com"})
    {
        string error;
        auto outcome = tls_connect_with_auth(host, 443, error);
        RTF_ASSERT(outcome != tls_outcome::accepted);
        if(outcome == tls_outcome::not_connected)
            unreached += string(unreached.empty() ? "" : "; ") + host + ": " + error;
    }
    if(!unreached.empty())
        RTF_SKIP("the local check passed, but these couldn't be reached, so their refusal wasn't checked: " + unreached);
}

namespace
{

// A TLS server on a free local port with its own self-signed certificate, which answers one connection by adding one
// to the number it is sent (what `serve` returns is joined by the caller). `port` is set when it is listening.
struct one_shot_tls_server
{
    shared_ptr<r_ssl_server_config> cfg;
    unique_ptr<r_ssl_server_socket> listener;
    thread worker;
    int port {0};
    string error;

    one_shot_tls_server()
    {
        auto pems = r_ssl_server_config::generate_self_signed();
        cfg = make_shared<r_ssl_server_config>(pems.first, pems.second);
        listener = make_unique<r_ssl_server_socket>(cfg);
        for(int i = 0; i < 10 && port == 0; ++i)
        {
            int p = RTF_NEXT_PORT();
            try { listener->bind(p, "127.0.0.1"); port = p; } catch(...) {}
        }
        listener->listen();
    }
    void serve_adding_one()
    {
        worker = thread([this]() {
            try
            {
                auto conn = listener->accept();
                uint32_t val = 0;
                uint64_t ms = 5000;
                if(!conn.wait_till_recv_wont_block(ms))
                    return;
                r_networking::r_recv(conn, &val, 4);
                val += 1;
                r_networking::r_send(conn, &val, 4);
            }
            catch(const std::exception& ex) { error = ex.what(); }
        });
    }
    void serve_silently()
    {
        worker = thread([this]() {
            try { auto conn = listener->accept(); uint64_t ms = 3000; conn.wait_till_recv_wont_block(ms); }
            catch(...) {}
        });
    }
    ~one_shot_tls_server() { if(worker.joinable()) worker.join(); }
};

}

namespace
{

// A plain listener on a free local port, for tests that read or change the bytes of a handshake.
struct raw_listener
{
    r_raw_socket sok;
    int port {0};
    raw_listener()
    {
        for(int i = 0; i < 10 && port == 0; ++i)
        {
            int p = RTF_NEXT_PORT();
            try { sok.bind(p, "127.0.0.1"); port = p; } catch(...) {}
        }
        sok.listen();
    }
};

// One TLS record, header and all: a type (22 is a handshake message, 21 an alert), a version, the length of the rest.
vector<uint8_t> read_tls_record(r_raw_socket& sok)
{
    vector<uint8_t> rec(5);
    r_networking::r_recv(sok, rec.data(), 5);
    const size_t len = ((size_t)rec[3] << 8) | rec[4];
    rec.resize(5 + len);
    r_networking::r_recv(sok, rec.data() + 5, len);
    return rec;
}

// Where a ClientHello's signature algorithms (IANA numbers, two bytes each) start, and how many there are.
pair<size_t, size_t> find_offered_signatures(const vector<uint8_t>& hello)
{
    auto u16 = [&](size_t at) { return ((size_t)hello.at(at) << 8) | hello.at(at + 1); };
    size_t at = 5 + 4 + 2 + 32;             // the record and message headers, the version, the random
    at += 1 + hello.at(at);                 // the session id
    at += 2 + u16(at);                      // the cipher suites
    at += 1 + hello.at(at);                 // the compression methods
    const size_t end = at + 2 + u16(at);
    for(at += 2; at < end; at += 4 + u16(at + 2))
    {
        if(u16(at) == 13)                   // signature_algorithms
            return {at + 6, u16(at + 4) / 2};
    }
    return {0, 0};
}

vector<uint16_t> offered_signatures(bool enable_auth)
{
    raw_listener listener;
    RTF_ASSERT(listener.port != 0);
    vector<uint8_t> hello;
    thread server([&]() {
        try { auto conn = listener.sok.accept(); hello = read_tls_record(conn); } catch(...) {}
    });
    r_ssl_socket client(enable_auth);
    client.set_io_timeout(5000);
    try { client.connect("127.0.0.1", listener.port); } catch(...) {}    // the server hangs up after the hello
    server.join();

    RTF_ASSERT(!hello.empty());
    auto where = find_offered_signatures(hello);
    vector<uint16_t> out;
    for(size_t i = 0; i < where.second; ++i)
        out.push_back((uint16_t)(((unsigned)hello.at(where.first + 2 * i) << 8) | hello.at(where.first + 2 * i + 1)));
    return out;
}

}

// Some older cameras speak TLS 1.2 and sign the handshake with SHA-1, though it isn't offered. A connection that doesn't
// check certificates (what a camera gets) takes that signature and goes on. The camera here is a server that is told
// SHA-1 is all the client offers, by changing the client's hello on its way. That change also means the handshake can't
// finish, so what counts is the client's answer to the signature: its key exchange, and not an alert.
void test_r_utils::test_ssl_socket_accepts_a_sha1_signature_without_authentication()
{
    static const uint16_t sha1_only[] = { MBEDTLS_TLS1_3_SIG_ECDSA_SHA1, MBEDTLS_TLS1_3_SIG_NONE };

    raw_listener listener;
    RTF_ASSERT(listener.port != 0);
    one_shot_tls_server camera;
    RTF_ASSERT(camera.port != 0);
    mbedtls_ssl_conf_max_tls_version(camera.cfg->conf(), MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_sig_algs(camera.cfg->conf(), sha1_only);
    camera.serve_silently();

    uint16_t signed_with = 0;
    vector<uint8_t> answer;
    string error;
    thread between([&]() {
        try
        {
            auto client_side = listener.sok.accept();
            r_raw_socket camera_side;
            camera_side.connect("127.0.0.1", camera.port);

            auto hello = read_tls_record(client_side);
            auto where = find_offered_signatures(hello);
            for(size_t i = 0; i < where.second; ++i)
            {
                hello.at(where.first + 2 * i) = (uint8_t)(sha1_only[0] >> 8);
                hello.at(where.first + 2 * i + 1) = (uint8_t)(sha1_only[0] & 0xff);
            }
            r_networking::r_send(camera_side, hello.data(), hello.size());

            // The camera's messages, one to a record, up to its "hello done" (14).
            for(uint8_t message = 0; message != 14;)
            {
                auto rec = read_tls_record(camera_side);
                message = rec.at(0) == 22 ? rec.at(5) : 14;
                if(message == 12)       // its key exchange: a named curve (3 bytes), a point, and the signature's algorithm
                {
                    const size_t alg = 5 + 4 + 3 + 1 + rec.at(5 + 4 + 3);
                    signed_with = (uint16_t)(((unsigned)rec.at(alg) << 8) | rec.at(alg + 1));
                }
                r_networking::r_send(client_side, rec.data(), rec.size());
            }
            answer = read_tls_record(client_side);
        }
        catch(const std::exception& ex) { error = ex.what(); }
    });

    r_ssl_socket client(false);
    client.set_io_timeout(5000);
    try { client.connect("127.0.0.1", listener.port); } catch(...) {}
    between.join();

    RTF_ASSERT_EQUAL(error, string());
    RTF_ASSERT_EQUAL(signed_with, sha1_only[0]);
    RTF_ASSERT(answer.size() > 5);
    RTF_ASSERT_EQUAL((int)answer[0], 22);   // a handshake message, not an alert
    RTF_ASSERT_EQUAL((int)answer[5], 16);   // the client's key exchange
}

// The list a connection that doesn't check certificates has of its own is Mbed TLS's (which one that checks them uses)
// but for SHA-1, and SHA-1 is never offered: servers are sent the same list, in the same order, by both.
void test_r_utils::test_ssl_socket_offers_the_same_signatures_with_and_without_authentication()
{
    auto checked = offered_signatures(true);
    RTF_ASSERT(checked.size() > 4);
    for(uint16_t sha1 : {MBEDTLS_TLS1_3_SIG_ECDSA_SHA1, MBEDTLS_TLS1_3_SIG_RSA_PKCS1_SHA1})
        RTF_ASSERT(std::find(checked.begin(), checked.end(), sha1) == checked.end());
    RTF_ASSERT(offered_signatures(false) == checked);
}

// One r_ssl_socket used for two connections in a row: the second one does its own handshake (a finished session from
// the first would skip it), so the second server really is spoken to, and answers.
void test_r_utils::test_ssl_socket_reused_object_handshakes_again()
{
    one_shot_tls_server first, second;
    first.serve_adding_one();
    second.serve_adding_one();

    r_ssl_socket client(false);
    client.set_io_timeout(3000);

    client.connect("127.0.0.1", first.port);
    uint32_t val = 41;
    r_networking::r_send(client, &val, 4);
    r_networking::r_recv(client, &val, 4);
    RTF_ASSERT(val == 42);
    client.close();
    RTF_ASSERT(!client.valid());

    bool second_ok = false;
    uint32_t val2 = 1;
    try
    {
        client.connect("127.0.0.1", second.port);
        r_networking::r_send(client, &val2, 4);
        r_networking::r_recv(client, &val2, 4);
        second_ok = true;
    }
    catch(const std::exception&) {}
    client.close();
    first.worker.join();
    second.worker.join();
    RTF_ASSERT(second_ok);
    RTF_ASSERT(val2 == 2);
    RTF_ASSERT(first.error.empty());
    RTF_ASSERT(second.error.empty());
}

// With authentication on: a good server, then the same object to one with a certificate nobody trusts. The second must be
// refused, not taken for the first (whose result the object would otherwise still hold).
void test_r_utils::test_ssl_socket_reused_object_refuses_a_bad_certificate_after_a_good_one()
{
    one_shot_tls_server bad;

    r_ssl_socket client(true);
    client.set_io_timeout(3000);
    try { client.connect("www.google.com", 443); }
    catch(const std::exception&)
    {
        // Nothing is waiting on the bad server yet: it only accepts once the good one has answered.
        fprintf(stderr, "[ssl_socket] no network: the reuse after a good server was not checked\n");
        return;
    }
    RTF_ASSERT(client.valid());
    client.close();

    bad.serve_silently();
    bool threw = false;
    try { client.connect("127.0.0.1", bad.port); }
    catch(const std::exception&) { threw = true; }
    const bool valid_after = client.valid();
    client.close();
    bad.worker.join();
    RTF_ASSERT(threw);
    RTF_ASSERT(!valid_after);
}

// A server that accepts the connection and never says a word: the TLS handshake gives up after the I/O timeout (a bit
// more, for the wait that was running), throws, and leaves the socket closed, instead of retrying for ever.
void test_r_utils::test_ssl_socket_handshake_times_out_against_a_silent_server()
{
    using namespace std::chrono;

    int port = 0;
    r_raw_socket listener;
    for(int i = 0; i < 10 && port == 0; ++i)
    {
        int p = RTF_NEXT_PORT();
        try { listener.bind(p, "127.0.0.1"); port = p; } catch(...) {}
    }
    RTF_ASSERT(port != 0);
    listener.listen();

    atomic<bool> done{false};
    thread server([&]() {
        try
        {
            auto held = listener.accept();      // accepted, and held open without a word
            while(!done)
                this_thread::sleep_for(milliseconds(20));
        }
        catch(...) {}
    });

    r_ssl_socket client(false);
    client.set_io_timeout(1000);
    auto start = steady_clock::now();
    bool threw = false;
    try { client.connect("127.0.0.1", port); }
    catch(const std::exception&) { threw = true; }
    auto elapsed = duration_cast<milliseconds>(steady_clock::now() - start).count();
    const bool valid_after = client.valid();

    done = true;
    server.join();
    RTF_ASSERT(threw);
    RTF_ASSERT(!valid_after);
    RTF_ASSERT(elapsed >= 900);     // it did wait for the timeout
    RTF_ASSERT(elapsed < 3500);
}

// A server that never goes quiet for the whole I/O timeout: it sends the start of a long TLS record and then a byte
// every 150 ms. Each wait ends with data, so nothing times out by itself, and mbedtls stays inside one call waiting for
// the rest of the record: the handshake's own deadline has to end it, from the read.
void test_r_utils::test_ssl_socket_handshake_times_out_against_a_trickling_server()
{
    using namespace std::chrono;

    int port = 0;
    r_raw_socket listener;
    for(int i = 0; i < 10 && port == 0; ++i)
    {
        int p = RTF_NEXT_PORT();
        try { listener.bind(p, "127.0.0.1"); port = p; } catch(...) {}
    }
    RTF_ASSERT(port != 0);
    listener.listen();

    atomic<bool> done{false};
    thread server([&]() {
        try
        {
            auto held = listener.accept();
            // A handshake record (type 22, version 3.3) 16 KB long: its header, then its body one byte at a time.
            const unsigned char header[5] = {22, 3, 3, 0x40, 0x00};
            held.send(header, sizeof(header));
            const unsigned char one = 0x01;
            for(int i = 0; i < 100 && !done; ++i)     // up to 15 s
            {
                if(held.send(&one, 1) <= 0)
                    break;
                this_thread::sleep_for(milliseconds(150));
            }
        }
        catch(...) {}
    });

    r_ssl_socket client(false);
    client.set_io_timeout(1000);
    auto start = steady_clock::now();
    bool threw = false;
    try { client.connect("127.0.0.1", port); }
    catch(const std::exception&) { threw = true; }
    auto elapsed = duration_cast<milliseconds>(steady_clock::now() - start).count();
    const bool valid_after = client.valid();

    done = true;
    server.join();
    RTF_ASSERT(threw);
    RTF_ASSERT(!valid_after);
    RTF_ASSERT(elapsed < 3500);
}

// With authentication on, a certificate nothing trusts is refused and a good one is taken; with it off, the untrusted
// one is taken too. The untrusted one is a local server's self-signed certificate: it shows "untrusted" is refused, not
// why else one could be (expiry and the wrong name are checked end to end in test_ssl_socket_still_refuses_bad_certificates,
// and their verdicts in test_ssl_socket_accepts_verify_result). The good one is a live site: if it can't be reached, the
// test is skipped with the reason, after the local checks.
void test_r_utils::test_ssl_socket_certificate_validation()
{
    // Untrusted, authentication on: refused for its certificate, and the connection closed.
    {
        one_shot_tls_server untrusted;
        RTF_ASSERT(untrusted.port != 0);
        untrusted.serve_silently();
        string error;
        auto outcome = tls_connect_with_auth("127.0.0.1", untrusted.port, error);
        untrusted.worker.join();
        RTF_ASSERT(outcome == tls_outcome::certificate_refused);
    }

    // Untrusted, authentication off: taken, and it answers.
    {
        one_shot_tls_server untrusted;
        RTF_ASSERT(untrusted.port != 0);
        untrusted.serve_adding_one();
        r_ssl_socket sock(false);
        sock.set_io_timeout(3000);
        uint32_t val = 41;
        bool spoke = false;
        try
        {
            sock.connect("127.0.0.1", untrusted.port);
            spoke = sock.valid();
            r_networking::r_send(sock, &val, 4);
            r_networking::r_recv(sock, &val, 4);
        }
        catch(const std::exception&) { spoke = false; }
        untrusted.worker.join();
        RTF_ASSERT(spoke && val == 42);
    }

    // Nothing listening: not a certificate refused, so a site that can't be reached is skipped, not counted as refused.
    {
        string error;
        RTF_ASSERT(tls_connect_with_auth("127.0.0.1", RTF_NEXT_PORT(), error) == tls_outcome::not_connected);
    }

    // A good certificate, authentication on: a live site, taken.
    string error;
    auto outcome = tls_connect_with_auth("www.google.com", 443, error);
    if(outcome == tls_outcome::not_connected)
        RTF_SKIP("the local checks passed, but www.google.com couldn't be reached, so a good certificate wasn't checked: " + error);
    RTF_ASSERT(outcome == tls_outcome::accepted);
}

// Without authentication, the server's certificate isn't checked: a local server with its own self-signed certificate,
// which nothing trusts, is spoken to and answers. (It used badssl.com, so it failed now and then with the network.)
void test_r_utils::test_ssl_socket_no_auth()
{
    one_shot_tls_server server;
    RTF_ASSERT(server.port != 0);
    server.serve_adding_one();

    r_utils::r_ssl_socket sock(false);
    sock.set_io_timeout(3000);
    uint32_t val = 41;
    bool spoke = false;
    try
    {
        sock.connect("127.0.0.1", server.port);
        spoke = sock.valid();
        r_networking::r_send(sock, &val, 4);
        r_networking::r_recv(sock, &val, 4);
    }
    catch(const std::exception&) { spoke = false; }
    server.worker.join();
    RTF_ASSERT(spoke);
    RTF_ASSERT(val == 42);
    RTF_ASSERT(server.error.empty());

    sock.close();
    RTF_ASSERT(!sock.valid());
}

void test_r_utils::test_ssl_socket_destructor()
{
    // Test that destructor properly cleans up resources
    {
        r_utils::r_ssl_socket sock(false);
        sock.connect("example.com", 443);
        RTF_ASSERT(sock.valid());
        // Socket should be cleaned up when going out of scope
    }
    
    // Test destructor on unconnected socket
    {
        r_utils::r_ssl_socket sock(false);
        // Should not crash
    }
}

void test_r_utils::test_ssl_socket_send_recv()
{
    r_utils::r_ssl_socket sock(false);
    sock.connect("httpbin.org", 443);

    RTF_ASSERT(sock.valid());

    // Test sending data
    const std::string request =
        "GET /get HTTP/1.1\r\n"
        "Host: httpbin.org\r\n"
        "Connection: close\r\n"
        "\r\n";

    int sent = r_networking::r_send(sock, request.data(), request.size());
    RTF_ASSERT(sent == static_cast<int>(request.size()));

    // Test receiving data
    uint8_t buffer[4096] = {0};
    int received = r_networking::r_recv(sock, buffer, sizeof(buffer));
    RTF_ASSERT(received > 0);

    std::string response((char*)buffer, received);
    RTF_ASSERT(response.find("HTTP/1.1 200 OK") != std::string::npos);

    // Test partial receives (may be 0 if server closed connection after first response)
    uint8_t small_buffer[64];
    int small_received = r_networking::r_recv(sock, small_buffer, sizeof(small_buffer));
    RTF_ASSERT(small_received >= 0 && small_received <= static_cast<int>(sizeof(small_buffer)));
}

void test_r_utils::test_ssl_socket_invalid_connection()
{
    // Test operations on unconnected socket
    {
        r_utils::r_ssl_socket sock(false);
        uint8_t buffer[100];
        RTF_ASSERT(sock.send(buffer, sizeof(buffer)) < 0);
        RTF_ASSERT(sock.recv(buffer, sizeof(buffer)) < 0);
        RTF_ASSERT(!sock.valid());
    }
    
    // Test connection to likely closed port
    {
        r_utils::r_ssl_socket sock(false);
        try {
            sock.connect("127.0.0.1", 54321); // Unlikely to be open
            // If it connects, just close it
            sock.close();
        } catch (const std::exception&) {
            // Expected to fail
            RTF_ASSERT(!sock.valid());
        }
    }
}

void test_r_utils::test_ssl_socket_wait_wont_block()
{
    r_utils::r_ssl_socket sock(false);
    sock.connect("httpbin.org", 443);
    
    // Test wait_till_send_wont_block - should return true immediately for send
    uint64_t send_timeout = 1000; // 1 second
    bool can_send = sock.wait_till_send_wont_block(send_timeout);
    RTF_ASSERT(can_send); // Should be able to send immediately
    
    // Send request
    const std::string request =
        "GET /get HTTP/1.1\r\n"
        "Host: httpbin.org\r\n"
        "Connection: close\r\n"
        "\r\n";
    sock.send(request.data(), request.size());
    
    // Test wait_till_recv_wont_block - wait for response
    uint64_t recv_timeout = 5000; // 5 seconds
    bool can_recv = sock.wait_till_recv_wont_block(recv_timeout);
    RTF_ASSERT(can_recv); // Should have data available within 5 seconds
    
    // Now we should be able to receive
    uint8_t buffer[1024];
    int received = sock.recv(buffer, sizeof(buffer));
    RTF_ASSERT(received > 0);
    
    // Verify we got HTTP response
    std::string response((char*)buffer, received);
    RTF_ASSERT(response.find("HTTP/1.1") != std::string::npos);
}

void test_r_utils::test_ssl_socket_get_ip_methods()
{
    r_utils::r_ssl_socket sock(false);
    sock.connect("example.com", 443);
    
    RTF_ASSERT(sock.valid());
    
    // Test get_peer_ip
    std::string peer_ip = sock.get_peer_ip();
    RTF_ASSERT(!peer_ip.empty());
    RTF_ASSERT(peer_ip != "0.0.0.0");
    RTF_ASSERT(peer_ip.find('.') != std::string::npos || peer_ip.find(':') != std::string::npos); // IPv4 or IPv6
    
    // Test get_local_ip
    std::string local_ip = sock.get_local_ip();
    RTF_ASSERT(!local_ip.empty());
    RTF_ASSERT(local_ip != "0.0.0.0");
    RTF_ASSERT(local_ip.find('.') != std::string::npos || local_ip.find(':') != std::string::npos); // IPv4 or IPv6
}

void test_r_utils::test_ssl_socket_multiple_close()
{
    r_utils::r_ssl_socket sock(false);
    sock.connect("example.com", 443);
    
    RTF_ASSERT(sock.valid());
    
    // First close
    sock.close();
    RTF_ASSERT(!sock.valid());
    
    // Multiple close calls should not crash
    RTF_ASSERT_NO_THROW(sock.close());
    RTF_ASSERT_NO_THROW(sock.close());
    
    // Operations after close should fail gracefully
    uint8_t buffer[100];
    RTF_ASSERT(sock.send(buffer, sizeof(buffer)) < 0);
    RTF_ASSERT(sock.recv(buffer, sizeof(buffer)) < 0);
}

void test_r_utils::test_udp_socket_send_recv()
{
    r_udp_socket rx, tx;
    rx.bind(9393, "127.0.0.1");
    // Fail rather than hang if nothing arrives.
    rx.set_recv_timeout(std::chrono::milliseconds(2000));

    r_socket_address rx_addr(9393, "127.0.0.1");
    const uint8_t out[4] = {1, 2, 3, 4};
    RTF_ASSERT(tx.sendto(out, sizeof(out), rx_addr) == 4);

    uint8_t in[16] = {};
    r_socket_address from(0);
    RTF_ASSERT(rx.recvfrom(in, sizeof(in), from) == 4);
    RTF_ASSERT(!rx.timed_out());
    RTF_ASSERT(memcmp(in, out, sizeof(out)) == 0);
    RTF_ASSERT(((struct sockaddr_in*)from.get_sock_addr())->sin_addr.s_addr == htonl(INADDR_LOOPBACK));
    RTF_ASSERT_EQUAL(from.address(), string("127.0.0.1"));
}

// A destroyed r_udp_socket gives its descriptor back: the next one opened is
// the same as before it. (Measured after a first one, in case first use opens
// a descriptor that stays open.)
void test_r_utils::test_udp_socket_releases_fd()
{
#ifndef IS_WINDOWS
    auto next_fd = [](){
        int fd = dup(1);
        close(fd);
        return fd;
    };

    { r_udp_socket first; }

    const int before = next_fd();
    { r_udp_socket s; }
    RTF_ASSERT(next_fd() == before);
#endif
}

void test_r_utils::test_udp_send()
{
    const char addrs[][32] = { "127.0.0.1", "::1" };

    for( int ii=0; ii<2; ++ii )
    {
        auto recvAddress = r_socket_address::get_address_family( addrs[ii] ) == AF_INET ? ip4_addr_any : ip6_addr_any;
        int val = 0;

        thread t([&](){
            vector<uint8_t> buffer;

            r_udp_receiver server( 8484, DEFAULT_UDP_RECV_BUF_SIZE, recvAddress );

            int destinationPort = 0;

            server.receive( destinationPort, buffer );

            r_byte_ptr_rw reader(&buffer[0], buffer.size());

            val = reader.consume<int>();
        });

        std::this_thread::sleep_for(std::chrono::microseconds(500000));

        vector<uint8_t> buffer(4);

        r_byte_ptr_rw writer(&buffer[0], 4);

        writer.write<int>(42);

        r_udp_sender client( addrs[ii], 8484 );

        client.send( &buffer[0], buffer.size() );

        std::this_thread::sleep_for(std::chrono::microseconds(500000));

        RTF_ASSERT( val == 42 );

        t.join();
    }
}

// The same limit applies to waiting on a UDP receiver: its socket may be numbered above 1024 in a busy recorder.
void test_r_utils::test_udp_receive_with_a_descriptor_past_select_limit()
{
    std::vector<int> filler;
    if(!fill_descriptors_past_select_limit(filler, "test_udp_receive_with_a_descriptor_past_select_limit"))
        return;

    int port = RTF_NEXT_PORT();
    int val = 0;
    {
        r_udp_receiver server( port, DEFAULT_UDP_RECV_BUF_SIZE, ip4_addr_any );

        vector<uint8_t> out(4);
        r_byte_ptr_rw writer(&out[0], 4);
        writer.write<int>(42);
        r_udp_sender client( "127.0.0.1", port );
        client.send( &out[0], out.size() );

        vector<uint8_t> buffer;
        int from = 0;
        if( server.receive( from, buffer, 5000 ) && buffer.size() == 4 )
        {
            r_byte_ptr_rw reader(&buffer[0], buffer.size());
            val = reader.consume<int>();
        }
    }

    close_descriptors(filler);

    RTF_ASSERT( val == 42 );
}

void test_r_utils::test_udp_associated_send()
{
    const char addrs[][32] = { "127.0.0.1", "::1" };

    for( int ii=0; ii<2; ++ii )
    {
        auto recvAddress = r_socket_address::get_address_family( addrs[ii] ) == AF_INET ? ip4_addr_any : ip6_addr_any;
        int val = 0;

        thread t([&](){
            vector<uint8_t> buffer;

            // Bind to a specific interface
            shared_ptr<r_udp_receiver> serverA = make_shared<r_udp_receiver>( 8787, DEFAULT_UDP_RECV_BUF_SIZE, recvAddress );
            shared_ptr<r_udp_receiver> serverB = make_shared<r_udp_receiver>( 8888, DEFAULT_UDP_RECV_BUF_SIZE, recvAddress );

            serverA->associate( serverB );

            int destinationPort = 0;

            serverA->receive( destinationPort, buffer );

            RTF_ASSERT( destinationPort == 8787 );

            r_byte_ptr_rw reader(&buffer[0], buffer.size());

            val += reader.consume<int>();

            serverA->receive( destinationPort, buffer );

            reader = r_byte_ptr_rw(&buffer[0], buffer.size());

            val += reader.consume<int>();

            RTF_ASSERT(destinationPort == 8888);
        });

        std::this_thread::sleep_for(std::chrono::microseconds(500000));

        vector<uint8_t> buffer(4);
        r_byte_ptr_rw writer(&buffer[0], buffer.size());
        writer.write<int>( 42 );

        r_udp_sender clientA( addrs[ii], 8787 );

        clientA.send( &buffer[0], buffer.size() );

        r_udp_sender clientB( addrs[ii], 8888 );

        clientB.send( &buffer[0], buffer.size() );

        std::this_thread::sleep_for(std::chrono::microseconds(100000));

        RTF_ASSERT( val == 84 );

        t.join();
    }
}

void test_r_utils::test_udp_get_set_recv_buffer_size()
{
    {
        r_udp_receiver r;
        RTF_ASSERT_NO_THROW( r.get_recv_buffer_size() );
        RTF_ASSERT_NO_THROW( r.set_recv_buffer_size(256 * 1024) );
    }
    {
        r_udp_receiver r;
        size_t sizeOrig = 0, sizeFinal = 0;
        RTF_ASSERT_NO_THROW( sizeOrig = r.get_recv_buffer_size() );
        RTF_ASSERT_NO_THROW( r.set_recv_buffer_size( sizeOrig * 2 ) );
        RTF_ASSERT_NO_THROW( sizeFinal = r.get_recv_buffer_size() );
        RTF_ASSERT( sizeFinal > sizeOrig );
    }
}

void test_r_utils::test_udp_test_shutdown_closed_while_blocked()
{
    const char addrs[][32] = { "127.0.0.1", "::1" };

    for( int ii=0; ii<2; ++ii )
    {
        auto recvAddress = r_socket_address::get_address_family( addrs[ii] ) == AF_INET ? ip4_addr_any : ip6_addr_any;
        auto ended = make_shared<atomic<bool>>(false);

        auto receiver = make_shared<r_udp_receiver>( 8989, DEFAULT_UDP_RECV_BUF_SIZE, addrs[ii] );

        thread t([receiver, ended](){
            vector<uint8_t> buffer(1600);

            int destinationPort = 0;

            receiver->receive( destinationPort, buffer );

            *ended = true;
        });

        std::this_thread::sleep_for(std::chrono::microseconds(1000000));

        receiver->shutdown();
        receiver->close();

        // receive() waits up to 250 ms at a time, and on macOS closing the socket doesn't end that wait. The thread is let
        // go before the check: a failed one would otherwise end the whole program, with the thread still running.
        const auto closed = std::chrono::steady_clock::now();
        while( !*ended && std::chrono::steady_clock::now() - closed < std::chrono::seconds(5) )
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        const bool in_time = *ended;
        if( in_time )
            t.join();
        else
            t.detach();

        RTF_ASSERT( in_time );
    }
}

void test_r_utils::test_udp_raw_recv()
{
    const char addrs[][32] = { "127.0.0.1", "::1" };

    for( int ii=0; ii<2; ++ii )
    {
        auto recvAddress = r_socket_address::get_address_family( addrs[ii] ) == AF_INET ? ip4_addr_any : ip6_addr_any;
        int val = 0;

        thread t([&](){
            vector<uint8_t> buffer;

            r_udp_receiver server( 9090, DEFAULT_UDP_RECV_BUF_SIZE, recvAddress );

            int destinationPort = 0;

            server.raw_receive( destinationPort, buffer );

            r_byte_ptr_rw reader(&buffer[0], buffer.size());

            val = reader.consume<int>();
        });

        std::this_thread::sleep_for(std::chrono::microseconds(500000));

        vector<uint8_t> buffer(4);
        r_byte_ptr_rw writer(&buffer[0], buffer.size());
        writer.write<int>( 24 );

        r_udp_sender client( addrs[ii], 9090 );

        client.send( &buffer[0], buffer.size() );

        std::this_thread::sleep_for(std::chrono::microseconds(100000));

        RTF_ASSERT( val == 24 );

        t.join();
    }
}

void test_r_utils::test_udp_shutdown_close_while_blocked_in_raw_recv()
{
    const char addrs[][32] = { "127.0.0.1", "::1" };

    for( int ii=0; ii<2; ++ii )
    {
        auto recvAddress = r_socket_address::get_address_family( addrs[ii] ) == AF_INET ? ip4_addr_any : ip6_addr_any;
        int val = 0;

        auto receiver = make_shared<r_udp_receiver>( 9191, DEFAULT_UDP_RECV_BUF_SIZE, addrs[ii] );

        thread t([&](){
            vector<uint8_t> buffer(1600);

            int destinationPort = 0;

            receiver->raw_receive( destinationPort, buffer );

            val = 4321;
        });

        std::this_thread::sleep_for(std::chrono::microseconds(500000));

        receiver->close();

        std::this_thread::sleep_for(std::chrono::microseconds(100000));

        RTF_ASSERT( val == 4321 );

        t.join();
    }
}

// A closed receiver and a destroyed sender give their socket back: the next
// descriptor opened is the same one as before them. (The first use opens a
// descriptor that stays open, so measure after one of each.)
void test_r_utils::test_udp_close_releases_socket()
{
#ifndef IS_WINDOWS
    auto next_fd = [](){
        int fd = dup(1);
        close(fd);
        return fd;
    };

    {
        r_udp_receiver receiver( 9293, DEFAULT_UDP_RECV_BUF_SIZE, "127.0.0.1" );
        receiver.close();
        r_udp_sender sender( "127.0.0.1", 9293 );
    }

    const int before = next_fd();
    {
        r_udp_receiver receiver( 9292, DEFAULT_UDP_RECV_BUF_SIZE, "127.0.0.1" );
        receiver.close();
    }
    RTF_ASSERT( next_fd() == before );

    {
        r_udp_sender sender( "127.0.0.1", 9292 );
    }
    RTF_ASSERT( next_fd() == before );
#endif
}

void test_r_utils::test_8601_to_tp()
{
    string pts = "2021-03-13T20:00:00.000"; 
    auto ptp = r_time_utils::iso_8601_to_tp(pts);

    string ats = "2021-03-14T20:00:00.000"; // remember, this time is sprung ahead...
    auto atp = r_time_utils::iso_8601_to_tp(ats);

    int min = duration_cast<minutes>(atp-ptp).count();

    // not 1440 becuase that second time (being local) was "sprung ahead" and so the difference between them is less that 24 hours of minutes.
    RTF_ASSERT(min == 1380 || min == 1440);
}

void test_r_utils::test_tp_to_8601()
{
    // Local times can only be checked for general things (like non zero length) unless
    // you only want this test to run in a specific timezone.
    RTF_ASSERT(r_time_utils::tp_to_iso_8601(system_clock::from_time_t(1520740800), false).length() > 0);
    RTF_ASSERT(r_time_utils::tp_to_iso_8601(system_clock::from_time_t(1520712000), true) == "2018-03-10T20:00:00.000Z");
    RTF_ASSERT(r_time_utils::tp_to_iso_8601(system_clock::from_time_t(1520823600), false).length() > 0);
    RTF_ASSERT(r_time_utils::tp_to_iso_8601(system_clock::from_time_t(1520798400), true) == "2018-03-11T20:00:00.000Z");
}

void test_r_utils::test_uuid_generate()
{
    uint8_t buffer[16];
    memset(&buffer[0], 0, 16);
    r_uuid::generate(&buffer[0]);
    RTF_ASSERT(std::accumulate(&buffer[0], &buffer[16], 0) != 0);
    RTF_ASSERT(r_uuid::generate().length() == 36);
}

void test_r_utils::test_uuid_to_s()
{
    uint8_t buffer[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
#ifdef IS_WINDOWS
    auto s = r_uuid::uuid_to_s(&buffer[0]);
    RTF_ASSERT(r_uuid::uuid_to_s(&buffer[0]) == "03020100-0504-0706-0809-0a0b0c0d0e0f");
#endif
#ifdef IS_LINUX
    RTF_ASSERT(r_uuid::uuid_to_s(&buffer[0]) == "00010203-0405-0607-0809-0a0b0c0d0e0f");
#endif
}

void test_r_utils::test_s_to_uuid()
{
    uint8_t buffer[16];
    memset(&buffer[0], 0, 16);
    r_uuid::s_to_uuid("e158d3a3-bacd-45cb-92ea-4db749fe026c", buffer);
#ifdef IS_WINDOWS
    RTF_ASSERT(buffer[0] == 0xa3);
    RTF_ASSERT(buffer[1] == 0xd3);
    RTF_ASSERT(buffer[2] == 0x58);
    RTF_ASSERT(buffer[3] == 0xe1);
    RTF_ASSERT(buffer[4] == 0xcd);
    RTF_ASSERT(buffer[5] == 0xba);
    RTF_ASSERT(buffer[6] == 0xcb);
    RTF_ASSERT(buffer[7] == 0x45);
    RTF_ASSERT(buffer[8] == 0x92);
    RTF_ASSERT(buffer[9] == 0xea);
    RTF_ASSERT(buffer[10] == 0x4d);
    RTF_ASSERT(buffer[11] == 0xb7);
    RTF_ASSERT(buffer[12] == 0x49);
    RTF_ASSERT(buffer[13] == 0xfe);
    RTF_ASSERT(buffer[14] == 0x02);
    RTF_ASSERT(buffer[15] == 0x6c);
#endif
#ifdef IS_LINUX
    RTF_ASSERT(buffer[0] == 0xe1);
    RTF_ASSERT(buffer[1] == 0x58);
    RTF_ASSERT(buffer[2] == 0xd3);
    RTF_ASSERT(buffer[3] == 0xa3);
    RTF_ASSERT(buffer[4] == 0xba);
    RTF_ASSERT(buffer[5] == 0xcd);
    RTF_ASSERT(buffer[6] == 0x45);
    RTF_ASSERT(buffer[7] == 0xcb);
    RTF_ASSERT(buffer[8] == 0x92);
    RTF_ASSERT(buffer[9] == 0xea);
    RTF_ASSERT(buffer[10] == 0x4d);
    RTF_ASSERT(buffer[11] == 0xb7);
    RTF_ASSERT(buffer[12] == 0x49);
    RTF_ASSERT(buffer[13] == 0xfe);
    RTF_ASSERT(buffer[14] == 0x02);
    RTF_ASSERT(buffer[15] == 0x6c);
#endif
}

string hasher(const uint8_t* p, size_t size)
{
    r_md5 hash;
    hash.update(p, size);
    hash.finalize();
    return hash.get_as_string();
}

void test_r_utils::test_blob_tree_basic()
{
    vector<uint8_t> blob_1 = {1, 2, 3, 4};
    auto blob_1_hash = hasher(&blob_1[0], blob_1.size());
    vector<uint8_t> blob_2 = {5, 6, 7, 8};
    auto blob_2_hash = hasher(&blob_2[0], blob_2.size());
    vector<uint8_t> blob_3 = {9, 10, 11, 12};
    auto blob_3_hash = hasher(&blob_3[0], blob_3.size());
    vector<uint8_t> blob_4 = {13, 14, 15, 16};
    auto blob_4_hash = hasher(&blob_4[0], blob_4.size());

    r_blob_tree rt1;
    rt1["hello"]["my sweeties!"][0] = blob_1;
    rt1["hello"]["my sweeties!"][1] = blob_2;
    rt1["hello"]["my darlings!"][0] = blob_3;
    rt1["hello"]["my darlings!"][1] = blob_4;

    auto buffer = r_blob_tree::serialize(rt1, 42);

    uint32_t version;
    auto rt2 = r_blob_tree::deserialize(&buffer[0], buffer.size(), version);

    RTF_ASSERT(version == 42);

    RTF_ASSERT(rt2["hello"]["my sweeties!"].size() == 2);

    auto val = rt2["hello"]["my sweeties!"][0].get_blob();
    RTF_ASSERT(hasher(val.data(), val.size()) == blob_1_hash);

    val = rt2["hello"]["my sweeties!"][1].get_blob();
    RTF_ASSERT(hasher(val.data(), val.size()) == blob_2_hash);

    val = rt2["hello"]["my darlings!"][0].get_blob();
    RTF_ASSERT(hasher(val.data(), val.size()) == blob_3_hash);

    val = rt2["hello"]["my darlings!"][1].get_blob();
    RTF_ASSERT(hasher(val.data(), val.size()) == blob_4_hash);
}

void test_r_utils::test_blob_tree_objects_in_array()
{
    r_blob_tree rt1;

    string b1 = "We need a nine bit byte.";
    string b2 = "What if a building has more doors than their are guids?";
    string b3 = "If java compiles, its bug free.";
    string b4 = "Microsoft COM is a good idea.";

    // When used this way, r_blob_tree doesn't own the data.
    rt1[0]["obj_a"] = b1;
    rt1[0]["obj_b"] = b2;
    rt1[1]["obj_a"] = b3;
    rt1[1]["obj_b"] = b4;

    auto buffer = r_blob_tree::serialize(rt1, 42);

    uint32_t version;
    auto rt2 = r_blob_tree::deserialize(&buffer[0], buffer.size(), version);

    auto ab1 = rt2[0]["obj_a"].get_string();

    auto ab2 = rt2[0]["obj_b"].get_string();

    auto ab3 = rt2[1]["obj_a"].get_string();

    auto ab4 = rt2[1]["obj_b"].get_string();

    RTF_ASSERT(b1 == ab1);
    RTF_ASSERT(b2 == ab2);
    RTF_ASSERT(b3 == ab3);
    RTF_ASSERT(b4 == ab4);
}

void test_r_utils::test_blob_tree_big()
{
    vector<uint8_t> serialized;

    {
        r_blob_tree bt;
        vector<uint8_t> frame(234298);

        bt["frames"][0]["ts"] = r_string_utils::int64_to_s(42);
        bt["frames"][0]["data"] = frame;

        bt["video_codec_name"] = "h264";
        bt["video_codec_parameters"] = "blah";

        serialized = r_blob_tree::serialize(bt, 1);
    }

    printf("serialized.size()=%u\n",(unsigned int)serialized.size());

    {
        uint32_t version = 0;
        r_blob_tree bt = r_blob_tree::deserialize(serialized.data(), serialized.size(), version);

        RTF_ASSERT(bt.has_key("frames"));
        RTF_ASSERT(bt["frames"].size() > 0);
        RTF_ASSERT(bt["frames"][0].has_key("ts"));
        RTF_ASSERT(bt["frames"][0].has_key("data"));
        RTF_ASSERT(bt.has_key("video_codec_name"));
        RTF_ASSERT(bt.has_key("video_codec_parameters"));
    }


}

// ---- malformed-input / security tests for r_blob_tree::deserialize ----
//
// deserialize() is the "other side of the wire": it must treat its input as
// hostile and fail with a thrown r_invalid_argument_exception rather than
// over-read, over-allocate, or blow the stack. Each test below crafts a
// deliberately malformed frame and asserts a clean throw.

namespace {

// A valid 8-byte header: magic "RBT0" (big-endian 0x52425430) + version 42.
static const uint8_t RBT_HEADER[8] = { 0x52, 0x42, 0x54, 0x30, 0x00, 0x00, 0x00, 0x2A };

std::vector<uint8_t> rbt_frame(std::initializer_list<uint8_t> body)
{
    std::vector<uint8_t> v(RBT_HEADER, RBT_HEADER + 8);
    v.insert(v.end(), body);
    return v;
}

} // namespace

void test_r_utils::test_blob_tree_reject_truncated_header()
{
    uint32_t version = 0;
    // Fewer than 8 bytes: not even room for magic + version.
    std::vector<uint8_t> buf = { 0x52, 0x42, 0x54 };
    RTF_ASSERT_THROWS(r_blob_tree::deserialize(buf.data(), buf.size(), version),
                      r_invalid_argument_exception);
}

void test_r_utils::test_blob_tree_reject_bad_magic()
{
    uint32_t version = 0;
    std::vector<uint8_t> buf = { 0xDE, 0xAD, 0xBE, 0xEF, 0x00, 0x00, 0x00, 0x01, 0x02 };
    RTF_ASSERT_THROWS(r_blob_tree::deserialize(buf.data(), buf.size(), version),
                      r_invalid_argument_exception);
}

void test_r_utils::test_blob_tree_reject_bad_node_type()
{
    uint32_t version = 0;
    // Type byte 0x07 is outside {OBJECT,ARRAY,LEAF}.
    auto buf = rbt_frame({ 0x07 });
    RTF_ASSERT_THROWS(r_blob_tree::deserialize(buf.data(), buf.size(), version),
                      r_invalid_argument_exception);
}

void test_r_utils::test_blob_tree_reject_truncated_field()
{
    uint32_t version = 0;
    // LEAF whose 4-byte length is truncated to 2 bytes — the checked read must
    // throw instead of over-reading past the buffer.
    auto buf = rbt_frame({ 0x02 /*NT_LEAF*/, 0xFF, 0xFF });
    RTF_ASSERT_THROWS(r_blob_tree::deserialize(buf.data(), buf.size(), version),
                      r_invalid_argument_exception);
}

void test_r_utils::test_blob_tree_reject_giant_leaf_len()
{
    uint32_t version = 0;
    // LEAF claiming a 4 GiB payload with no payload present. Must throw rather
    // than assign(p, p + 0xFFFFFFFF) and walk off the heap.
    auto buf = rbt_frame({ 0x02 /*NT_LEAF*/, 0xFF, 0xFF, 0xFF, 0xFF });
    RTF_ASSERT_THROWS(r_blob_tree::deserialize(buf.data(), buf.size(), version),
                      r_invalid_argument_exception);
}

void test_r_utils::test_blob_tree_reject_giant_array_count()
{
    uint32_t version = 0;
    // ARRAY claiming ~4 billion elements in a 13-byte message. Must throw rather
    // than resize() the vector to 4 billion nodes (allocation bomb).
    auto buf = rbt_frame({ 0x01 /*NT_ARRAY*/, 0xFF, 0xFF, 0xFF, 0xFF });
    RTF_ASSERT_THROWS(r_blob_tree::deserialize(buf.data(), buf.size(), version),
                      r_invalid_argument_exception);
}

void test_r_utils::test_blob_tree_reject_giant_object_count()
{
    uint32_t version = 0;
    auto buf = rbt_frame({ 0x00 /*NT_OBJECT*/, 0xFF, 0xFF, 0xFF, 0xFF });
    RTF_ASSERT_THROWS(r_blob_tree::deserialize(buf.data(), buf.size(), version),
                      r_invalid_argument_exception);
}

void test_r_utils::test_blob_tree_reject_deep_nesting()
{
    uint32_t version = 0;
    // Nest arrays far deeper than the reader's depth cap: each level is
    // [NT_ARRAY][count=1]. Must throw (max depth) rather than recurse until the
    // stack overflows.
    std::vector<uint8_t> buf(RBT_HEADER, RBT_HEADER + 8);
    for(int i = 0; i < 200; ++i)
    {
        buf.push_back(0x01);                         // NT_ARRAY
        buf.push_back(0x00); buf.push_back(0x00);
        buf.push_back(0x00); buf.push_back(0x01);    // count = 1
    }
    buf.push_back(0x02);                             // innermost NT_LEAF
    buf.push_back(0x00); buf.push_back(0x00);
    buf.push_back(0x00); buf.push_back(0x00);        // len = 0
    RTF_ASSERT_THROWS(r_blob_tree::deserialize(buf.data(), buf.size(), version),
                      r_invalid_argument_exception);
}

void test_r_utils::test_blob_tree_valid_still_roundtrips()
{
    // Regression: after the hardening, well-formed data must still round-trip.
    r_blob_tree in;
    in["name"] = std::string("camera-1");
    in["frames"][0] = std::string("frame-a");
    in["frames"][1] = std::string("frame-b");

    auto buf = r_blob_tree::serialize(in, 7);

    uint32_t version = 0;
    r_blob_tree out;
    RTF_ASSERT_NO_THROW(out = r_blob_tree::deserialize(buf.data(), buf.size(), version));
    RTF_ASSERT(version == 7);
    RTF_ASSERT(out.has_key("name"));
    RTF_ASSERT(out.at("name").get_string() == "camera-1");
    RTF_ASSERT(out.at("frames").size() == 2);
    RTF_ASSERT(out["frames"][0].get_string() == "frame-a");
    RTF_ASSERT(out["frames"][1].get_string() == "frame-b");
}

void test_r_utils::test_work_q_basic()
{
    r_work_q<int,int> wq;
    bool running = true;
    auto consumer_th = std::thread([&](){
        while(running)
        {
            auto maybe_cmd = wq.poll();
            if(!maybe_cmd.is_null())
            {
                auto cmd = maybe_cmd.take();
                cmd.second.set_value(cmd.first+1);
            }
        }
    });

    auto answer1 = wq.post(41);
    auto answer2 = wq.post(1);

    answer2.wait();

    RTF_ASSERT(answer1.valid());
    RTF_ASSERT(answer1.get() == 42);

    RTF_ASSERT(answer2.get() == 2);

    running = false;
    wq.wake();
    consumer_th.join();
}

void test_r_utils::test_work_q_timeout()
{
    r_work_q<int,int> wq;

    int64_t poll_time = 0;
    auto consumer_th = std::thread([&](){
        auto time_before_poll = std::chrono::system_clock::now();
        auto maybe_cmd = wq.poll(seconds(10));
        auto time_after_poll = std::chrono::system_clock::now();
        poll_time = duration_cast<milliseconds>(time_after_poll - time_before_poll).count();
    });

    this_thread::sleep_for(std::chrono::seconds(2));
    wq.post(42);

    consumer_th.join();

    RTF_ASSERT(abs(poll_time - 2000) < 1000);
}

void test_r_utils::test_timer_basic()
{
    r_timer t;

    auto current_time = std::chrono::steady_clock::now();

    int five_hundred_fired = 0;
    t.add_timed_event(current_time, milliseconds(500), [&](){++five_hundred_fired;}, false);
    int one_hundred_fired = 0;
    t.add_timed_event(current_time, milliseconds(100), [&](){++one_hundred_fired;}, false, true);
    int four_hundred_fired = 0;
    t.add_timed_event(current_time, milliseconds(400), [&](){++four_hundred_fired;}, false);

    t.update(milliseconds(100), current_time + milliseconds(125));
    RTF_ASSERT(one_hundred_fired == 1 && five_hundred_fired == 0 && four_hundred_fired == 0);

    t.update(milliseconds(100), current_time + milliseconds(425));
    RTF_ASSERT(one_hundred_fired == 1 && five_hundred_fired == 0 && four_hundred_fired == 1);

    t.update(milliseconds(100), current_time + milliseconds(900));
    RTF_ASSERT(one_hundred_fired == 1 && five_hundred_fired == 1 && four_hundred_fired == 2);

    t.update(milliseconds(100), current_time + milliseconds(1000));
    RTF_ASSERT(one_hundred_fired == 1 && five_hundred_fired == 2 && four_hundred_fired == 2);

    t.update(milliseconds(100), current_time + milliseconds(50000));
    RTF_ASSERT(one_hundred_fired == 1 && five_hundred_fired == 100 && four_hundred_fired == 125);
}

void test_r_utils::test_sha1_basic()
{
    {
        r_sha1 hash;
        string msg = "Beneath this mask there is an idea, Mr. Creedy, and ideas are bulletproof.";
        hash.update((uint8_t*)msg.c_str(), msg.length());
        hash.finalize();
        auto output = hash.get_as_string();
        RTF_ASSERT(output == "7a454aa45aa178935997fc89ff609ff374f9fff1");
    }

    {
        r_sha1 hash;
        string msg = "http://123.456.789.000/foo/bar http/1.1";
        hash.update((uint8_t*)msg.c_str(), msg.length());
        msg = "AAAAA";
        hash.update((uint8_t*)msg.c_str(), msg.length());
        hash.finalize();
        auto output = hash.get_as_string();
        RTF_ASSERT(output == "198454083d597888a068fffc06d5423a104df9fe");
    }
}

void test_r_utils::test_exp_avg()
{
    r_exp_avg<uint64_t> avg(1000000, 5);
    avg.update(1000000);
    avg.update(999990);
    avg.update(1000010);
    avg.update(1000000);
    avg.update(1000011);
    auto fstddev = avg.standard_deviation();

    r_exp_avg<uint64_t> avg2(1000000, 5);
    avg2.update(900000);
    avg2.update(1000000);
    avg2.update(1100000);
    avg2.update(1000000);
    avg2.update(800000);
    auto sstddev = avg2.standard_deviation();

    RTF_ASSERT(fstddev < sstddev);
}

static bool ufind(uint8_t* b, uint8_t* e, uint8_t target, bool exact=true)
{
    auto found = lower_bound_bytes(
        b,
        e,
        &target,
        1,
        [](const uint8_t* p, const uint8_t* ts){
            return *p < *ts?-1:*p > *ts?1:0;
        }
    );

    if(found == e)
        return false;
    else
    {
        return (exact)?*found == target:true;
    }
}

void test_r_utils::test_lower_bound_bytes()
{
    std::vector<uint8_t> v = {10, 20, 30, 40, 50, 60, 70, 80, 90, 100, 110, 120, 130, 140};

    auto b = &v[0];
    auto e = &v[0] + v.size();

    // find first thing
    RTF_ASSERT(ufind(b, e, 10));
    // find middle thing
    RTF_ASSERT(ufind(b, e, 50));
    // find last thing
    RTF_ASSERT(ufind(b, e, 140));
    // find thing before first thing, should return first thing
    RTF_ASSERT(ufind(b, e, 5, false));
    // find thing after last thing should return false
    RTF_ASSERT(!ufind(b, e, 145));
}

void test_r_utils::test_weekly_schedule_basic()
{
    // Monday-Friday, 9am-5pm (8 hours)
    r_weekly_schedule schedule("09:00:00", chrono::hours(8), {1, 2, 3, 4, 5});

    // Create a known time point: a Wednesday at 10am local time
    // We'll use tm to construct a specific local time
    tm test_tm = {};
    test_tm.tm_year = 2025 - 1900;  // Year since 1900
    test_tm.tm_mon = 11;             // December (0-based)
    test_tm.tm_mday = 17;            // Wednesday Dec 17, 2025
    test_tm.tm_hour = 10;
    test_tm.tm_min = 0;
    test_tm.tm_sec = 0;
    test_tm.tm_isdst = -1;           // Let system determine DST

    time_t test_time = mktime(&test_tm);
    auto tp_in = system_clock::from_time_t(test_time);

    // Should be IN during work hours on a weekday
    RTF_ASSERT(schedule.query(tp_in) == r_schedule_state::INSIDE);

    // Same day at 6pm (after work hours)
    test_tm.tm_hour = 18;
    test_time = mktime(&test_tm);
    auto tp_out = system_clock::from_time_t(test_time);
    RTF_ASSERT(schedule.query(tp_out) == r_schedule_state::OUTSIDE);

    // Saturday at 10am (not a work day)
    test_tm.tm_mday = 20;  // Saturday Dec 20, 2025
    test_tm.tm_hour = 10;
    test_time = mktime(&test_tm);
    auto tp_weekend = system_clock::from_time_t(test_time);
    RTF_ASSERT(schedule.query(tp_weekend) == r_schedule_state::OUTSIDE);
}

void test_r_utils::test_weekly_schedule_span_midnight()
{
    // Night shift: 10pm to 6am (8 hours), Sunday-Thursday nights
    r_weekly_schedule schedule("22:00:00", chrono::hours(8), {7, 1, 2, 3, 4});

    // Sunday night at 11pm - should be IN
    tm test_tm = {};
    test_tm.tm_year = 2025 - 1900;
    test_tm.tm_mon = 11;
    test_tm.tm_mday = 21;  // Sunday Dec 21, 2025
    test_tm.tm_hour = 23;
    test_tm.tm_min = 0;
    test_tm.tm_sec = 0;
    test_tm.tm_isdst = -1;

    time_t test_time = mktime(&test_tm);
    auto tp_sunday_night = system_clock::from_time_t(test_time);
    RTF_ASSERT(schedule.query(tp_sunday_night) == r_schedule_state::INSIDE);

    // Monday morning at 3am - should still be IN (carry over from Sunday night)
    test_tm.tm_mday = 22;  // Monday Dec 22, 2025
    test_tm.tm_hour = 3;
    test_time = mktime(&test_tm);
    auto tp_monday_morning = system_clock::from_time_t(test_time);
    RTF_ASSERT(schedule.query(tp_monday_morning) == r_schedule_state::INSIDE);

    // Monday morning at 7am - should be OUT (past 6am)
    test_tm.tm_hour = 7;
    test_time = mktime(&test_tm);
    auto tp_monday_late = system_clock::from_time_t(test_time);
    RTF_ASSERT(schedule.query(tp_monday_late) == r_schedule_state::OUTSIDE);

    // Friday night at 11pm - should be OUT (Friday=5 is not in the schedule)
    test_tm.tm_mday = 26;  // Friday Dec 26, 2025
    test_tm.tm_hour = 23;
    test_time = mktime(&test_tm);
    auto tp_friday_night = system_clock::from_time_t(test_time);
    RTF_ASSERT(schedule.query(tp_friday_night) == r_schedule_state::OUTSIDE);
}

void test_r_utils::test_weekly_schedule_json()
{
    // Create a schedule and serialize it
    r_weekly_schedule schedule1("08:30:00", chrono::seconds(32400), {1, 2, 3, 4, 5});

    auto json = schedule1.to_json();

    // Deserialize into a new schedule
    r_weekly_schedule schedule2(json);

    // Test that they behave the same way
    tm test_tm = {};
    test_tm.tm_year = 2025 - 1900;
    test_tm.tm_mon = 11;
    test_tm.tm_mday = 17;  // Wednesday
    test_tm.tm_hour = 10;
    test_tm.tm_min = 0;
    test_tm.tm_sec = 0;
    test_tm.tm_isdst = -1;

    time_t test_time = mktime(&test_tm);
    auto tp = system_clock::from_time_t(test_time);

    RTF_ASSERT(schedule1.query(tp) == schedule2.query(tp));
    RTF_ASSERT(schedule2.query(tp) == r_schedule_state::INSIDE);

    // Also test construction from JSON string
    r_weekly_schedule schedule3;
    schedule3.from_json(json);
    RTF_ASSERT(schedule3.query(tp) == r_schedule_state::INSIDE);
}

void test_r_utils::test_weekly_schedule_empty()
{
    // Empty schedule should always return OUT
    r_weekly_schedule empty;

    auto now = system_clock::now();
    RTF_ASSERT(empty.query(now) == r_schedule_state::OUTSIDE);

    // Schedule with no days should return OUT
    r_weekly_schedule no_days("09:00:00", chrono::hours(8), {});
    RTF_ASSERT(no_days.query(now) == r_schedule_state::OUTSIDE);

    // Schedule with zero duration should return OUT
    r_weekly_schedule no_duration("09:00:00", chrono::seconds(0), {1, 2, 3, 4, 5});
    RTF_ASSERT(no_duration.query(now) == r_schedule_state::OUTSIDE);
}

void test_r_utils::test_ring_buffer_basic()
{
    r_ring_buffer<int> rb(5);

    RTF_ASSERT(rb.empty());
    RTF_ASSERT(rb.size() == 0);
    RTF_ASSERT(rb.capacity() == 5);
    RTF_ASSERT(!rb.full());

    rb.push(10);
    RTF_ASSERT(rb.size() == 1);
    RTF_ASSERT(!rb.empty());
    RTF_ASSERT(!rb.full());
    RTF_ASSERT(rb.at(0) == 10);
    RTF_ASSERT(rb.oldest() == 10);
    RTF_ASSERT(rb.newest() == 10);

    rb.push(20);
    rb.push(30);
    RTF_ASSERT(rb.size() == 3);
    RTF_ASSERT(rb.at(0) == 10);  // oldest
    RTF_ASSERT(rb.at(1) == 20);
    RTF_ASSERT(rb.at(2) == 30);  // newest
    RTF_ASSERT(rb.oldest() == 10);
    RTF_ASSERT(rb.newest() == 30);

    rb.clear();
    RTF_ASSERT(rb.empty());
    RTF_ASSERT(rb.size() == 0);

    // Test zero capacity throws
    bool threw_on_zero = false;
    try {
        r_ring_buffer<int> bad(0);
    } catch(const std::invalid_argument&) {
        threw_on_zero = true;
    }
    RTF_ASSERT(threw_on_zero);

    // Test out of range throws
    rb.push(1);
    bool threw_on_range = false;
    try {
        rb.at(1);
    } catch(const std::out_of_range&) {
        threw_on_range = true;
    }
    RTF_ASSERT(threw_on_range);
}

void test_r_utils::test_ring_buffer_overwrite()
{
    r_ring_buffer<int> rb(3);

    rb.push(1);
    rb.push(2);
    rb.push(3);
    RTF_ASSERT(rb.full());
    RTF_ASSERT(rb.size() == 3);
    RTF_ASSERT(rb.at(0) == 1);
    RTF_ASSERT(rb.at(1) == 2);
    RTF_ASSERT(rb.at(2) == 3);

    // Push one more - should overwrite oldest (1)
    rb.push(4);
    RTF_ASSERT(rb.full());
    RTF_ASSERT(rb.size() == 3);
    RTF_ASSERT(rb.at(0) == 2);  // oldest is now 2
    RTF_ASSERT(rb.at(1) == 3);
    RTF_ASSERT(rb.at(2) == 4);  // newest is 4
    RTF_ASSERT(rb.oldest() == 2);
    RTF_ASSERT(rb.newest() == 4);

    // Push more
    rb.push(5);
    rb.push(6);
    RTF_ASSERT(rb.at(0) == 4);
    RTF_ASSERT(rb.at(1) == 5);
    RTF_ASSERT(rb.at(2) == 6);
}

void test_r_utils::test_ring_buffer_iteration()
{
    r_ring_buffer<int> rb(5);

    rb.push(10);
    rb.push(20);
    rb.push(30);

    vector<int> collected;
    rb.for_each([&](const int& v) { collected.push_back(v); });

    RTF_ASSERT(collected.size() == 3);
    RTF_ASSERT(collected[0] == 10);  // oldest first
    RTF_ASSERT(collected[1] == 20);
    RTF_ASSERT(collected[2] == 30);  // newest last

    // Test iteration after wrap-around
    rb.push(40);
    rb.push(50);
    rb.push(60);  // This overwrites 10

    collected.clear();
    rb.for_each([&](const int& v) { collected.push_back(v); });

    RTF_ASSERT(collected.size() == 5);
    RTF_ASSERT(collected[0] == 20);  // oldest after wrap
    RTF_ASSERT(collected[4] == 60);  // newest
}

void test_r_utils::test_ring_buffer_count_if()
{
    r_ring_buffer<int> rb(5);

    rb.push(1);
    rb.push(2);
    rb.push(3);
    rb.push(4);
    rb.push(5);

    // Count evens
    auto even_count = rb.count_if([](const int& v) { return v % 2 == 0; });
    RTF_ASSERT(even_count == 2);

    // Count > 3
    auto gt3_count = rb.count_if([](const int& v) { return v > 3; });
    RTF_ASSERT(gt3_count == 2);

    // Count all
    auto all_count = rb.count_if([](const int&) { return true; });
    RTF_ASSERT(all_count == 5);

    // Count none
    auto none_count = rb.count_if([](const int&) { return false; });
    RTF_ASSERT(none_count == 0);
}

void test_r_utils::test_ring_buffer_last_n_match()
{
    r_ring_buffer<int> rb(5);

    rb.push(1);
    rb.push(2);
    rb.push(3);
    rb.push(4);
    rb.push(5);

    // Last 2 are 4,5 - both > 3
    RTF_ASSERT(rb.last_n_match(2, [](const int& v) { return v > 3; }));

    // Last 3 are 3,4,5 - not all > 3
    RTF_ASSERT(!rb.last_n_match(3, [](const int& v) { return v > 3; }));

    // Last 1 is 5 - is > 0
    RTF_ASSERT(rb.last_n_match(1, [](const int& v) { return v > 0; }));

    // n=0 should always return true
    RTF_ASSERT(rb.last_n_match(0, [](const int&) { return false; }));

    // n > size should return false
    RTF_ASSERT(!rb.last_n_match(6, [](const int&) { return true; }));

    // Test with struct (simulating motion detection use case)
    struct motion_sample {
        int64_t ts;
        bool is_significant;
    };

    r_ring_buffer<motion_sample> motion_rb(5);
    motion_rb.push({1000, false});
    motion_rb.push({2000, false});
    motion_rb.push({3000, true});
    motion_rb.push({4000, true});
    motion_rb.push({5000, true});

    // Last 3 should all be significant
    RTF_ASSERT(motion_rb.last_n_match(3, [](const motion_sample& s) { return s.is_significant; }));

    // Last 4 should NOT all be significant
    RTF_ASSERT(!motion_rb.last_n_match(4, [](const motion_sample& s) { return s.is_significant; }));

    // Last 2 should NOT be non-significant
    RTF_ASSERT(!motion_rb.last_n_match(2, [](const motion_sample& s) { return !s.is_significant; }));
}

void test_r_utils::test_ipv4_subnet_hosts()
{
    // /24 -> 254 usable hosts, .1 .. .254, excluding network/broadcast.
    {
        auto hosts = r_networking::r_ipv4_subnet_hosts("192.168.1.50", "255.255.255.0", 4096);
        RTF_ASSERT(hosts.size() == 254);
        RTF_ASSERT(hosts.front() == "192.168.1.1");
        RTF_ASSERT(hosts.back() == "192.168.1.254");
        // network (.0) and broadcast (.255) must not be present
        RTF_ASSERT(std::find(hosts.begin(), hosts.end(), "192.168.1.0") == hosts.end());
        RTF_ASSERT(std::find(hosts.begin(), hosts.end(), "192.168.1.255") == hosts.end());
    }

    // /22 -> 1022 usable hosts spanning .68.1 .. .71.254.
    {
        auto hosts = r_networking::r_ipv4_subnet_hosts("192.168.68.69", "255.255.252.0", 4096);
        RTF_ASSERT(hosts.size() == 1022);
        RTF_ASSERT(hosts.front() == "192.168.68.1");
        RTF_ASSERT(hosts.back() == "192.168.71.254");
        RTF_ASSERT(std::find(hosts.begin(), hosts.end(), "192.168.68.67") != hosts.end());
    }

    // Over the cap -> empty (don't sweep a huge range).
    {
        auto hosts = r_networking::r_ipv4_subnet_hosts("192.168.68.69", "255.255.252.0", 1000);
        RTF_ASSERT(hosts.empty());
    }

    // /30 -> 2 usable hosts.
    {
        auto hosts = r_networking::r_ipv4_subnet_hosts("10.0.0.1", "255.255.255.252", 4096);
        RTF_ASSERT(hosts.size() == 2);
        RTF_ASSERT(hosts.front() == "10.0.0.1");
        RTF_ASSERT(hosts.back() == "10.0.0.2");
    }

    // Degenerate / invalid inputs -> empty.
    {
        RTF_ASSERT(r_networking::r_ipv4_subnet_hosts("10.0.0.1", "255.255.255.255", 4096).empty()); // /32
        RTF_ASSERT(r_networking::r_ipv4_subnet_hosts("10.0.0.1", "0.0.0.0", 4096).empty());         // /0 rejected
        RTF_ASSERT(r_networking::r_ipv4_subnet_hosts("10.0.0.1", "255.0.255.0", 4096).empty());     // non-contiguous
        RTF_ASSERT(r_networking::r_ipv4_subnet_hosts("not-an-ip", "255.255.255.0", 4096).empty());
        RTF_ASSERT(r_networking::r_ipv4_subnet_hosts("10.0.0.1", "", 4096).empty());
    }
}

void test_r_utils::test_qr_code_encode()
{
    // A cloud activation link, the kind of text the status panel shows.
    auto qr = r_qr_code::encode("https://app.revere.video/activate?user_code=ABCD-EFGH");
    RTF_ASSERT(qr.size >= 21 && (qr.size - 17) % 4 == 0);
    RTF_ASSERT(qr.modules.size() == (size_t)qr.size * qr.size);

    // Finder patterns (7x7: dark ring, light ring, dark 3x3 core) in three
    // corners, with a light separator; none in the bottom-right.
    auto finder_at = [&](int ox, int oy) {
        for(int y = 0; y < 7; ++y)
        {
            for(int x = 0; x < 7; ++x)
            {
                bool ring = x == 0 || y == 0 || x == 6 || y == 6;
                bool core = x >= 2 && x <= 4 && y >= 2 && y <= 4;
                if(qr.dark(ox + x, oy + y) != (ring || core))
                    return false;
            }
        }
        return true;
    };
    RTF_ASSERT(finder_at(0, 0));
    RTF_ASSERT(finder_at(qr.size - 7, 0));
    RTF_ASSERT(finder_at(0, qr.size - 7));
    RTF_ASSERT(!finder_at(qr.size - 7, qr.size - 7));
    for(int i = 0; i < 8; ++i)
        RTF_ASSERT(!qr.dark(7, i) && !qr.dark(i, 7));

    // Same text, same code.
    auto again = r_qr_code::encode("https://app.revere.video/activate?user_code=ABCD-EFGH");
    RTF_ASSERT(again.size == qr.size && again.modules == qr.modules);

    // Longer text needs a bigger code.
    RTF_ASSERT(r_qr_code::encode(string(200, 'a')).size > qr.size);

    // Too long for any QR version: empty, not a throw.
    auto too_long = r_qr_code::encode(string(5000, 'a'));
    RTF_ASSERT(too_long.size == 0 && too_long.modules.empty());
}

#ifdef WIN32
#pragma warning(pop)
#endif

static bool _wait_until(std::function<bool()> pred, int millis = 3000)
{
    auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(millis);
    while(!pred())
    {
        if(std::chrono::steady_clock::now() > until)
            return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

void test_r_utils::test_socket_peer_closed()
{
    int port = RTF_NEXT_PORT();

    r_socket server_sok;
    server_sok.bind( port, "127.0.0.1" );
    server_sok.listen();

    r_socket client;
    client.connect( "127.0.0.1", port );
    auto conn = server_sok.accept();

    // Connected and quiet: not closed.
    RTF_ASSERT( !conn.peer_closed() );

    // Unread data waiting: still not closed, and the data is left in place.
    uint32_t val = 41;
    client.send( &val, 4 );
    RTF_ASSERT( _wait_until([&](){ uint64_t ms = 0; return conn.wait_till_recv_wont_block(ms); }) );
    RTF_ASSERT( !conn.peer_closed() );
    uint32_t got = 0;
    RTF_ASSERT( conn.recv( &got, 4 ) == 4 );
    RTF_ASSERT( got == 41 );

    // The client hangs up: closed.
    client.close();
    RTF_ASSERT( _wait_until([&](){ return conn.peer_closed(); }) );

    // A socket we've closed ourselves counts as closed too.
    conn.close();
    RTF_ASSERT( conn.peer_closed() );
}

// At most `workers` handlers run at once, up to `maxPending` connections wait
// for a worker, and the rest go to the overload callback and are closed. The
// queued ones are served once workers free up.
void test_r_utils::test_server_threaded_bounded_pool()
{
    int port = RTF_NEXT_PORT();

    std::mutex m;
    std::condition_variable cv;
    bool release = false;
    std::atomic<int> running {0}, max_running {0}, handled {0}, overloaded {0};

    r_server_threaded<r_socket> server( port, [&](r_socket& conn){
        int now = ++running;
        int prev = max_running.load();
        while(now > prev && !max_running.compare_exchange_weak(prev, now)) {}
        {
            std::unique_lock<std::mutex> g(m);
            cv.wait(g, [&](){ return release; });
        }
        uint8_t ok = 1;
        conn.send( &ok, 1 );
        --running;
        ++handled;
    }, "127.0.0.1", 2, 2 );
    server.set_overload_cb( [&](r_socket&){ ++overloaded; } );

    thread th( &r_server_threaded<r_socket>::start, &server );
    RTF_ASSERT( _wait_until([&](){ return server.started(); }) );

    std::vector<r_socket> clients(6);

    // Two connections occupy both workers.
    clients[0].connect( "127.0.0.1", port );
    clients[1].connect( "127.0.0.1", port );
    RTF_ASSERT( _wait_until([&](){ return running == 2; }) );

    // Two more wait in the queue: nothing refused, nothing extra running.
    clients[2].connect( "127.0.0.1", port );
    clients[3].connect( "127.0.0.1", port );
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    RTF_ASSERT( overloaded == 0 );
    RTF_ASSERT( running == 2 );

    // The queue is full: the next two are refused and closed.
    clients[4].connect( "127.0.0.1", port );
    clients[5].connect( "127.0.0.1", port );
    RTF_ASSERT( _wait_until([&](){ return overloaded == 2; }) );
    RTF_ASSERT( _wait_until([&](){ uint64_t ms = 0; return clients[4].wait_till_recv_wont_block(ms) && clients[4].peer_closed(); }) );

    // Release the workers: the queued two are served after them.
    {
        std::lock_guard<std::mutex> g(m);
        release = true;
    }
    cv.notify_all();
    RTF_ASSERT( _wait_until([&](){ return handled == 4; }) );
    RTF_ASSERT( max_running == 2 );
    for(int i = 0; i < 4; ++i)
    {
        uint8_t ok = 0;
        RTF_ASSERT( clients[i].recv( &ok, 1 ) == 1 && ok == 1 );
    }

    server.stop();
    th.join();
    server.join_all();
    RTF_ASSERT( handled == 4 );
}

static void _remove_instance_files(const string& path)
{
    for(const auto& p : {path, path + ".notify"})
        if(r_fs::file_exists(p))
            r_fs::remove_file(p);
}

void test_r_utils::test_instance_lock_one_holder()
{
    const string path = "instance_lock_test.lock";
    _remove_instance_files(path);
    {
        r_instance_lock first(path);
        RTF_ASSERT(first.held());

        // A second claim while the first is alive fails, and learns the
        // holder's pid (ours here: same process, separate lock).
        r_instance_lock second(path);
        RTF_ASSERT(!second.held());
        RTF_ASSERT_EQUAL(second.holder_pid(), r_process::get_current_pid().id());
    }
    // Released with the holder.
    r_instance_lock third(path);
    RTF_ASSERT(third.held());
    _remove_instance_files(path);
}

void test_r_utils::test_instance_lock_stale_file()
{
    // A lock file left by a crashed holder (or naming some other process) is
    // not a running instance: nothing holds the OS lock.
    const string path = "instance_lock_stale.lock";
    _remove_instance_files(path);
    string stale = "999999";
    r_fs::write_file((const uint8_t*)stale.c_str(), stale.size(), path);
    r_instance_lock l(path);
    RTF_ASSERT(l.held());
    _remove_instance_files(path);
}

void test_r_utils::test_instance_lock_notify()
{
    const string path = "instance_lock_notify.lock";
    _remove_instance_files(path);

    // A request from before the holder started isn't for it.
    r_instance_lock::notify(path);
    r_instance_lock holder(path);
    RTF_ASSERT(holder.held());
    RTF_ASSERT(!holder.notified());

    // Each request is seen once.
    r_instance_lock::notify(path);
    RTF_ASSERT(holder.notified());
    RTF_ASSERT(!holder.notified());
    r_instance_lock::notify(path);
    r_instance_lock::notify(path);
    RTF_ASSERT(holder.notified());
    RTF_ASSERT(!holder.notified());

    // Only the holder hears them.
    r_instance_lock other(path);
    r_instance_lock::notify(path);
    RTF_ASSERT(!other.notified());
    _remove_instance_files(path);
}

#ifndef IS_WINDOWS
#include <fcntl.h>

// On macOS every log line also goes to stdout. A terminal that stops reading
// used to block the logging thread inside the write, holding stdout's lock, so
// every thread that logged after it blocked too and the process froze until
// the terminal read again. Here stdout is a pipe nobody reads: logging must
// still return promptly, and once the pipe is read the lines that didn't fit
// are reported as dropped.
void test_r_utils::test_logger_console_never_blocks()
{
#ifdef IS_MACOS
    fflush(stdout);
    int saved = dup(1);
    int p[2];
    RTF_ASSERT(saved >= 0 && pipe(p) == 0);
    dup2(p[1], 1);
    fcntl(p[0], F_SETFL, fcntl(p[0], F_GETFL) | O_NONBLOCK);

    // Reads whatever the pipe holds into out, for up to ms, stopping early when
    // until (if given) has appeared.
    string out;
    auto read_pipe = [&](int ms, const char* until) {
        auto deadline = chrono::steady_clock::now() + chrono::milliseconds(ms);
        char buf[65536];
        while(chrono::steady_clock::now() < deadline)
        {
            auto n = read(p[0], buf, sizeof(buf));
            if(n > 0)
                out.append(buf, (size_t)n);
            else this_thread::sleep_for(chrono::milliseconds(10));
            if(until && out.find(until) != string::npos)
                return;
        }
    };

    // Far more than the pipe and the console queue hold together.
    atomic<bool> done {false};
    thread logger([&](){
        const string pad(180, 'x');
        for(int i = 0; i < 4000; ++i)
            R_LOG_INFO("console-test line %d %s", i, pad.c_str());
        done = true;
    });

    auto deadline = chrono::steady_clock::now() + chrono::seconds(5);
    while(!done && chrono::steady_clock::now() < deadline)
        this_thread::sleep_for(chrono::milliseconds(10));
    bool returned = done;

    // Read the pipe: the queued lines and the dropped count come through (and
    // on failure, the blocked logger gets to finish).
    read_pipe(5000, "log line(s) not shown here");
    while(!done)
        read_pipe(100, nullptr);
    logger.join();
    read_pipe(300, nullptr);

    fflush(stdout);
    dup2(saved, 1);
    close(saved);
    close(p[0]);
    close(p[1]);

    RTF_ASSERT(returned);
    RTF_ASSERT(out.find("console-test line 0 ") != string::npos);
    RTF_ASSERT(out.find("log line(s) not shown here") != string::npos);
#endif
}

#ifdef IS_MACOS
#include <spawn.h>
#include <signal.h>
#include <sys/wait.h>
#include <mach-o/dyld.h>
extern char** environ;
#endif

// The terminate handler must still abort when stdout is stuck: a thread
// blocked writing to a terminal that isn't reading holds stdout's lock. The
// scenario runs in a child (this test binary, this test, with an environment
// variable set), since it ends in abort(); the child must die of SIGABRT.
void test_r_utils::test_terminate_with_stalled_console()
{
#ifdef IS_MACOS
    if(getenv("R_UT_TERMINATE_CHILD"))
    {
        int p[2];
        if(pipe(p) != 0)
            _exit(3);
        dup2(p[1], 1);
        // Stuck in a write to an unread pipe, holding stdout's lock.
        thread([](){
            string big(1024 * 1024, 'x');
            fputs(big.c_str(), stdout);
            fflush(stdout);
        }).detach();
        this_thread::sleep_for(chrono::milliseconds(300));
        r_logger::install_terminate();
        std::terminate();
    }

    char exe[4096];
    uint32_t size = sizeof(exe);
    RTF_ASSERT(_NSGetExecutablePath(exe, &size) == 0);

    vector<string> env_s;
    for(char** e = environ; *e; ++e)
        env_s.push_back(*e);
    env_s.push_back("R_UT_TERMINATE_CHILD=1");
    vector<char*> envp;
    for(auto& e : env_s)
        envp.push_back(e.data());
    envp.push_back(nullptr);

    string test_name = "test_r_utils::test_terminate_with_stalled_console";
    char* argv[] = {exe, test_name.data(), nullptr};

    // The child's own stdout goes to the unread pipe it makes; quiet the rest.
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0);
    pid_t child = 0;
    int rc = posix_spawn(&child, exe, &fa, nullptr, argv, envp.data());
    posix_spawn_file_actions_destroy(&fa);
    RTF_ASSERT(rc == 0);

    int status = 0;
    pid_t done = 0;
    auto deadline = chrono::steady_clock::now() + chrono::seconds(10);
    while((done = waitpid(child, &status, WNOHANG)) == 0 && chrono::steady_clock::now() < deadline)
        this_thread::sleep_for(chrono::milliseconds(20));
    if(done == 0)
    {
        kill(child, SIGKILL);
        waitpid(child, &status, 0);
    }

    RTF_ASSERT(done == child);
    RTF_ASSERT(WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT);
#endif
}

// The logger's file tests: a log folder of their own, and the logger as it
// was (no file, the default folder) afterwards.
namespace
{
struct logger_file_scope
{
    string dir;
    string saved_dir, saved_prefix;
#ifdef IS_LINUX
    bool saved_sandboxed {false};
    bool set_flatpak_id {false};
#endif

    logger_file_scope(const string& name)
    {
        auto st = r_logger::get_logger_state();
        saved_dir = st->log_dir;
        saved_prefix = st->log_prefix;
        dir = (std::filesystem::temp_directory_path() / ("r_logger_ut_" + name + "_" + to_string(getpid()))).string();
        std::filesystem::remove_all(dir);
        r_logger::set_log_file_retry_interval(chrono::milliseconds(0));
#ifdef IS_LINUX
        // Linux writes a log file only when sandboxed, which install_logger
        // reads from the environment.
        saved_sandboxed = st->is_sandboxed;
        st->is_sandboxed = true;
        set_flatpak_id = getenv("FLATPAK_ID") == nullptr;
        if(set_flatpak_id)
            setenv("FLATPAK_ID", "r_utils_ut", 1);
#endif
    }
    ~logger_file_scope()
    {
        r_logger::uninstall_logger();
        r_logger::set_log_file_retry_interval(chrono::seconds(30));
        auto st = r_logger::get_logger_state();
        st->log_dir = saved_dir;
        st->log_prefix = saved_prefix;
        st->approx_bytes_logged = 0;
#ifdef IS_LINUX
        st->is_sandboxed = saved_sandboxed;
        if(set_flatpak_id)
            unsetenv("FLATPAK_ID");
#endif
        chmod(dir.c_str(), 0700);
        std::filesystem::remove_all(dir);
    }
    string path(const string& file) const { return dir + PATH_SLASH + file; }
    string read(const string& file) const
    {
        FILE* f = fopen(path(file).c_str(), "r");
        if(!f)
            return string();
        string out;
        char buf[4096];
        size_t n;
        while((n = fread(buf, 1, sizeof(buf), f)) > 0)
            out.append(buf, n);
        fclose(f);
        return out;
    }
};
}

// A full disk made the next log file fail to open at rotation; the open threw
// out of R_LOG_*, in a thread that didn't catch it, and revere died in
// std::terminate. Here the folder is made read-only at the point of rotation:
// logging carries on in the current file, and the next file opens once the
// folder takes files again.
void test_r_utils::test_logger_rotation_survives_failed_open()
{
#if defined(IS_MACOS) || defined(IS_LINUX)
    logger_file_scope scope("rotate");
    std::filesystem::create_directories(scope.dir);
    auto st = r_logger::get_logger_state();
    r_logger::install_logger(scope.dir, "t_");
    R_LOG_INFO("rotate-test before");

    chmod(scope.dir.c_str(), 0500);
    st->approx_bytes_logged = 0x7fffffff;
    bool threw = false;
    try { R_LOG_INFO("rotate-test during"); } catch(...) { threw = true; }
    RTF_ASSERT(!threw);
    RTF_ASSERT(!r_fs::file_exists(scope.path("t_1.txt")));
    RTF_ASSERT(scope.read("t_0.txt").find("rotate-test during") != string::npos);

    chmod(scope.dir.c_str(), 0700);
    R_LOG_INFO("rotate-test after");
    RTF_ASSERT(scope.read("t_1.txt").find("rotate-test after") != string::npos);
    RTF_ASSERT(scope.read("t_0.txt").find("rotate-test after") == string::npos);
    RTF_ASSERT(st->approx_bytes_logged < 1024);
#endif
}

// A log folder that isn't there: install_logger doesn't throw, the lines go
// to stdout, and once the folder exists the file opens with a note of how
// many lines it missed.
void test_r_utils::test_logger_install_survives_missing_dir()
{
#if defined(IS_MACOS) || defined(IS_LINUX)
    logger_file_scope scope("missing");
    auto st = r_logger::get_logger_state();
    bool threw = false;
    try
    {
        r_logger::install_logger(scope.dir, "t_");
        R_LOG_INFO("missing-test one");
        R_LOG_INFO("missing-test two");
    }
    catch(...) { threw = true; }
    RTF_ASSERT(!threw);
    RTF_ASSERT(st->log_file == nullptr);

    std::filesystem::create_directories(scope.dir);
    R_LOG_INFO("missing-test back");
    RTF_ASSERT(st->log_file != nullptr);
    auto text = scope.read("t_0.txt");
    RTF_ASSERT(text.find("[2 log line(s) not written here") != string::npos);
    RTF_ASSERT(text.find("missing-test back") != string::npos);
    RTF_ASSERT(text.find("missing-test one") == string::npos);
#endif
}

// A write the file refuses (a full disk; here a stream opened for reading)
// doesn't stick: the error is cleared, and when the file takes lines again
// it says how many it missed.
void test_r_utils::test_logger_write_error_retried()
{
#if defined(IS_MACOS) || defined(IS_LINUX)
    logger_file_scope scope("werr");
    std::filesystem::create_directories(scope.dir);
    auto st = r_logger::get_logger_state();
    r_logger::install_logger(scope.dir, "t_");
    R_LOG_INFO("werr-test first");

    FILE* good = st->log_file;
    FILE* bad = fopen(scope.path("t_0.txt").c_str(), "r");
    RTF_ASSERT(bad != nullptr);
    st->log_file = bad;
    bool threw = false;
    try { R_LOG_INFO("werr-test refused"); } catch(...) { threw = true; }
    RTF_ASSERT(!threw);
    RTF_ASSERT(!ferror(bad));
    st->log_file = good;
    fclose(bad);

    R_LOG_INFO("werr-test again");
    auto text = scope.read("t_0.txt");
    RTF_ASSERT(text.find("werr-test first") != string::npos);
    RTF_ASSERT(text.find("werr-test refused") == string::npos);
    RTF_ASSERT(text.find("[1 log line(s) not written here") != string::npos);
    RTF_ASSERT(text.find("werr-test again") != string::npos);
    RTF_ASSERT(text.find("not written here") < text.find("werr-test again"));
#endif
}
#else
void test_r_utils::test_logger_console_never_blocks() {}
void test_r_utils::test_terminate_with_stalled_console() {}
void test_r_utils::test_logger_rotation_survives_failed_open() {}
void test_r_utils::test_logger_install_survives_missing_dir() {}
void test_r_utils::test_logger_write_error_retried() {}
#endif
// The Exec= of the Linux autostart entry. Run from an AppImage, the executable
// is inside its temporary mount, which is gone after a reboot: the entry must
// launch the AppImage file ($APPIMAGE) instead.
void test_r_utils::test_linux_autostart_exec()
{
    using r_utils::r_startup::linux_launch_env;
    using r_utils::r_startup::linux_autostart_exec;
    const string mounted = "/tmp/.mount_Revere1a2B3c/usr/bin/revere";

    linux_launch_env appimage;
    appimage.appimage = "/home/pat/Apps/Revere-x86_64.AppImage";
    RTF_ASSERT(linux_autostart_exec(appimage, mounted, "--start_minimized") == "/home/pat/Apps/Revere-x86_64.AppImage --start_minimized");

    // Quoted for the Exec key when the path needs it.
    appimage.appimage = "/home/pat/My Apps/Revere.AppImage";
    RTF_ASSERT(linux_autostart_exec(appimage, mounted, "--start_minimized") == "\"/home/pat/My Apps/Revere.AppImage\" --start_minimized");
    appimage.appimage = "/home/pat/a$b\"c";
    RTF_ASSERT(linux_autostart_exec(appimage, mounted, "") == R"("/home/pat/a\\$b\\"c")");

    // A .deb or other install: the executable's own path.
    RTF_ASSERT(linux_autostart_exec(linux_launch_env(), "/usr/bin/revere", "--start_minimized") == "/usr/bin/revere --start_minimized");
    RTF_ASSERT(linux_autostart_exec(linux_launch_env(), "/usr/bin/revere", "") == "/usr/bin/revere");

    // Snap: its stable command, whatever else is set.
    linux_launch_env snap;
    snap.snap = "/snap/revere/12";
    snap.snap_name = "revere";
    snap.appimage = "/home/pat/Apps/Revere-x86_64.AppImage";
    RTF_ASSERT(linux_autostart_exec(snap, "/snap/revere/12/bin/revere", "--start_minimized") == "/snap/bin/revere --start_minimized");
    snap.snap_name.clear();
    RTF_ASSERT(linux_autostart_exec(snap, "/snap/revere/12/bin/revere", "") == "/snap/bin/revere");

    // Flatpak: its app id, as before.
    linux_launch_env flatpak;
    flatpak.flatpak_id = "io.github.dicroce.Revere";
    RTF_ASSERT(linux_autostart_exec(flatpak, mounted, "--start_minimized") == "io.github.dicroce.Revere --start_minimized");

    // A literal % is %%, quoted or not.
    appimage.appimage = "/home/pat/100%/Revere.AppImage";
    RTF_ASSERT(linux_autostart_exec(appimage, mounted, "") == "/home/pat/100%%/Revere.AppImage");
    appimage.appimage = "/home/pat/100% sure/Revere.AppImage";
    RTF_ASSERT(linux_autostart_exec(appimage, mounted, "") == "\"/home/pat/100%% sure/Revere.AppImage\"");

    // At startup an existing entry is rewritten when its Exec= isn't today's:
    // one written by an older revere from an AppImage launches the mount.
    using r_utils::r_startup::desktop_entry_exec;
    const string old_entry =
        "[Desktop Entry]\r\nType=Application\r\nName=Revere\r\n"
        "Exec=/tmp/.mount_Revere9z8Y7x/usr/bin/revere --start_minimized\r\nIcon=revere\r\n";
    RTF_ASSERT(desktop_entry_exec(old_entry) == "/tmp/.mount_Revere9z8Y7x/usr/bin/revere --start_minimized");
    appimage.appimage = "/home/pat/Apps/Revere-x86_64.AppImage";
    const auto want = linux_autostart_exec(appimage, mounted, "--start_minimized");
    RTF_ASSERT(desktop_entry_exec(old_entry) != want);
    const string current_entry = "[Desktop Entry]\nType=Application\nName=Revere\nExec=" + want + "\nIcon=revere\n";
    RTF_ASSERT(desktop_entry_exec(current_entry) == want);
    RTF_ASSERT(desktop_entry_exec("[Desktop Entry]\nName=Revere\n").empty());
    RTF_ASSERT(desktop_entry_exec("Exec=/usr/bin/revere") == "/usr/bin/revere");

#ifndef IS_LINUX
    RTF_ASSERT(!r_utils::r_startup::refresh_autostart("Revere", mounted, "--start_minimized"));
#endif
}

// ---------------------------------------------------------------------------
// r_ssl_server_socket
// ---------------------------------------------------------------------------


void test_r_utils::test_ssl_server_config_generate()
{
    auto pems = r_ssl_server_config::generate_self_signed("revere-test", 30);
    RTF_ASSERT(r_string_utils::contains(pems.first, "-----BEGIN CERTIFICATE-----"));
    RTF_ASSERT(r_string_utils::contains(pems.second, "PRIVATE KEY-----"));

    auto cfg = make_shared<r_ssl_server_config>(pems.first, pems.second);
    RTF_ASSERT(cfg->cert_pem() == pems.first);

    // 32 bytes as "AB:CD:...": 32*2 hex chars + 31 colons.
    auto fp = cfg->fingerprint_sha256();
    RTF_ASSERT(fp.size() == 95);
    RTF_ASSERT(fp[2] == ':');
    for(size_t i = 0; i < fp.size(); ++i)
    {
        if(i % 3 == 2)
            RTF_ASSERT(fp[i] == ':');
        else RTF_ASSERT(isxdigit((unsigned char)fp[i]));
    }

    // Same PEM → same fingerprint; a fresh cert → a different one.
    auto cfg2 = make_shared<r_ssl_server_config>(pems.first, pems.second);
    RTF_ASSERT(cfg2->fingerprint_sha256() == fp);
    auto other = r_ssl_server_config::generate_self_signed("revere-test", 30);
    r_ssl_server_config cfg3(other.first, other.second);
    RTF_ASSERT(cfg3.fingerprint_sha256() != fp);
}

void test_r_utils::test_ssl_server_config_rejects_mismatched_key()
{
    auto a = r_ssl_server_config::generate_self_signed("a", 30);
    auto b = r_ssl_server_config::generate_self_signed("b", 30);
    RTF_ASSERT_THROWS(r_ssl_server_config(a.first, b.second), r_exception);
    RTF_ASSERT_THROWS(r_ssl_server_config("not a cert", a.second), r_exception);
    RTF_ASSERT_THROWS(r_ssl_server_config(a.first, "not a key"), r_exception);
}

void test_r_utils::test_ssl_server_socket_roundtrip()
{
    auto pems = r_ssl_server_config::generate_self_signed();
    auto cfg = make_shared<r_ssl_server_config>(pems.first, pems.second);

    int port = RTF_NEXT_PORT();

    r_ssl_server_socket listener;
    // bind() without a config must fail loudly.
    RTF_ASSERT_THROWS(listener.bind(port, "127.0.0.1"), r_exception);
    listener.set_config(cfg);
    listener.bind(port, "127.0.0.1");
    listener.listen();

    string server_error;
    thread t([&](){
        try
        {
            auto conn = listener.accept();
            RTF_ASSERT(!conn.handshake_done());   // deferred until first I/O
            RTF_ASSERT(conn.valid());

            // Accepted sockets are movable (r_server_threaded queues them).
            r_ssl_server_socket moved(std::move(conn));
            RTF_ASSERT(!conn.valid());

            uint32_t val = 0;
            uint64_t ms = 5000;
            RTF_ASSERT(moved.wait_till_recv_wont_block(ms));
            RTF_ASSERT(moved.handshake_done());
            r_networking::r_recv(moved, &val, 4);
            RTF_ASSERT(moved.get_peer_ip() == "127.0.0.1");
            val += 1;
            r_networking::r_send(moved, &val, 4);
        }
        catch(const std::exception& ex)
        {
            server_error = ex.what();
        }
    });

    r_ssl_socket client(false);   // encrypted, unauthenticated: what vision will do
    client.connect("127.0.0.1", port);
    RTF_ASSERT(client.valid());

    uint32_t val = 41;
    r_networking::r_send(client, &val, 4);
    r_networking::r_recv(client, &val, 4);
    RTF_ASSERT(val == 42);

    client.close();
    t.join();
    RTF_ASSERT(server_error.empty());
}

namespace
{

// A TLS server's session tickets, for the test that has the server send them: how many it wrote is counted, so a
// test can tell the server really sent one (with TLS 1.3 they follow the handshake).
struct ticket_source
{
    mbedtls_ssl_ticket_context ctx;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context drbg;
    atomic<int> written {0};

    ticket_source()
    {
        mbedtls_ssl_ticket_init(&ctx);
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&drbg);
        const char* pers = "ticket_source";
        mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy, (const unsigned char*)pers, strlen(pers));
        mbedtls_ssl_ticket_setup(&ctx, mbedtls_ctr_drbg_random, &drbg, MBEDTLS_CIPHER_AES_256_GCM, 3600);
    }
    ~ticket_source()
    {
        mbedtls_ssl_ticket_free(&ctx);
        mbedtls_ctr_drbg_free(&drbg);
        mbedtls_entropy_free(&entropy);
    }
    static int write(void* p_ticket, const mbedtls_ssl_session* session, unsigned char* start, const unsigned char* end,
                     size_t* tlen, uint32_t* lifetime)
    {
        auto* self = static_cast<ticket_source*>(p_ticket);
        int ret = mbedtls_ssl_ticket_write(&self->ctx, session, start, end, tlen, lifetime);
        if(ret == 0)
            ++self->written;
        return ret;
    }
    void install(mbedtls_ssl_config* conf)
    {
        mbedtls_ssl_conf_session_tickets_cb(conf, &ticket_source::write, mbedtls_ssl_ticket_parse, this);
    }
};

// Another thread wakes a TLS read in flight with shutdown(), never touching mbedtls; the reading thread closes the
// socket itself. (close() from another thread raced mbedtls_ssl_read.) With `tickets`, the server sends session tickets
// after the handshake: the client's first read takes them in and then waits for more inside the same mbedtls_ssl_read,
// the case that a wait done before the read does not cover.
void _ssl_shutdown_wakes_a_read(bool tickets, int* tickets_written)
{
    auto pems = r_ssl_server_config::generate_self_signed();
    auto cfg = make_shared<r_ssl_server_config>(pems.first, pems.second);
    ticket_source source;
    if(tickets)
        source.install(cfg->conf());

    r_ssl_server_socket listener(cfg);
    // The next free test port (macOS's AirPlay receiver holds 5000).
    int port = 0;
    for (int i = 0; i < 10 && port == 0; ++i)
    {
        int p = RTF_NEXT_PORT();
        try { listener.bind(p, "127.0.0.1"); port = p; } catch (...) {}
    }
    RTF_ASSERT(port != 0);
    listener.listen();

    atomic<bool> done{false};
    thread server([&]() {
        try
        {
            auto conn = listener.accept();
            uint64_t ms = 5000;
            conn.wait_till_recv_wont_block(ms);   // the handshake; then it says nothing
            while (!done)
                this_thread::sleep_for(chrono::milliseconds(20));
            conn.close();
        }
        catch (...) {}
    });

    r_ssl_socket client(false);
    client.connect("127.0.0.1", port);
    RTF_ASSERT(client.valid());
    atomic<int> got{1};
    atomic<bool> returned{false};
    thread reader([&]() {
        char buf[64];
        got = client.recv(buf, sizeof(buf));   // blocks: the server sends nothing
        returned = true;
        client.close();                       // its own thread closes it
    });
    this_thread::sleep_for(chrono::milliseconds(300));
    const bool still_reading = !returned;
    auto t0 = chrono::steady_clock::now();
    client.shutdown();
    for (int i = 0; i < 200 && !returned; ++i)
        this_thread::sleep_for(chrono::milliseconds(10));
    const bool woke = returned;
    const auto woke_after_ms = chrono::duration_cast<chrono::milliseconds>(chrono::steady_clock::now() - t0).count();
    // Both threads are joined before anything is asserted: a read that isn't woken then fails the test (after the
    // read's own timeout) instead of ending the program on a joinable thread.
    reader.join();
    done = true;
    server.join();
    RTF_ASSERT(still_reading);
    RTF_ASSERT(woke);
    RTF_ASSERT(got <= 0);
    RTF_ASSERT(woke_after_ms < 2000);
    RTF_ASSERT(!client.valid());
    client.shutdown();   // after close: nothing to do
    if(tickets_written)
        *tickets_written = source.written;
}

}

void test_r_utils::test_ssl_socket_shutdown_wakes_a_read()
{
    _ssl_shutdown_wakes_a_read(false, nullptr);
}

void test_r_utils::test_ssl_socket_shutdown_wakes_a_read_after_session_tickets()
{
    int written = 0;
    _ssl_shutdown_wakes_a_read(true, &written);
    // The server did send a ticket (the point of this run), so the read that was woken had taken one in.
    RTF_ASSERT(written >= 1);
}

namespace
{
// Sends part of a record, for up to 15 s.
void _send_part_of_a_record(sock_t sok, unsigned char type, const atomic<bool>& done)
{
    const unsigned char header[5] = {type, 3, 3, 0x40, 0x00};
    const unsigned char one = 0x01;
#ifdef MSG_NOSIGNAL
    const int flags = MSG_NOSIGNAL;
#else
    const int flags = 0;
#endif
    if(::send(sok, (const char*)header, sizeof(header), flags) <= 0)
        return;
    for(int i = 0; i < 100 && !done; ++i)
    {
        if(::send(sok, (const char*)&one, 1, flags) <= 0)
            break;
        this_thread::sleep_for(chrono::milliseconds(150));
    }
}
}

// The timeout covers a whole handshake, and a whole read after it.
void test_r_utils::test_ssl_server_socket_timeout_covers_the_whole()
{
    using namespace std::chrono;
    auto pems = r_ssl_server_config::generate_self_signed();
    auto cfg = make_shared<r_ssl_server_config>(pems.first, pems.second);

    for(bool in_the_handshake : {true, false})
    {
        const int port = RTF_NEXT_PORT();
        r_ssl_server_socket listener(cfg);
        listener.set_io_timeout(1000);
        listener.bind(port, "127.0.0.1");
        listener.listen();

        atomic<bool> done{false};
        thread client([&]() {
            try
            {
                if(in_the_handshake)
                {
                    r_raw_socket c;
                    c.create(AF_INET);
                    c.connect("127.0.0.1", port, 5000);
                    _send_part_of_a_record((sock_t)c.get_sok_id(), 22, done);
                }
                else
                {
                    r_ssl_socket c(false);
                    c.connect("127.0.0.1", port);
                    _send_part_of_a_record((sock_t)c.get_sok_id(), 23, done);
                }
            }
            catch(...) {}
        });

        bool refused = false, handshaken = false;
        int64_t elapsed = 0;
        try
        {
            auto conn = listener.accept();
            if(!in_the_handshake)
            {
                conn.set_io_timeout(5000);
                conn.handshake();
                conn.set_io_timeout(1000);
            }
            const auto start = steady_clock::now();
            char buf[16];
            refused = conn.recv(buf, sizeof(buf)) < 0;
            elapsed = duration_cast<milliseconds>(steady_clock::now() - start).count();
            handshaken = conn.handshake_done();
        }
        catch(const std::exception&) {}
        done = true;
        client.join();
        RTF_ASSERT(refused);
        RTF_ASSERT_EQUAL(handshaken, !in_the_handshake);
        RTF_ASSERT(elapsed >= 900 && elapsed < 3000);
    }
}

// A handshake may have more time as a whole than for one silence: a client whose bytes keep coming gets through, though
// all of it takes longer than the server would wait for the next one.
void test_r_utils::test_ssl_server_socket_a_handshake_has_a_limit_of_its_own()
{
    using namespace std::chrono;
    auto pems = r_ssl_server_config::generate_self_signed();
    auto cfg = make_shared<r_ssl_server_config>(pems.first, pems.second);

    // With 5 s of its own it gets through; without, 400 ms is the limit of all of it.
    for(bool own_limit : {true, false})
    {
        const int port = RTF_NEXT_PORT(), between_port = RTF_NEXT_PORT();
        r_ssl_server_socket listener(cfg);
        listener.bind(port, "127.0.0.1");
        listener.listen();
        r_raw_socket between;
        between.bind(between_port, "127.0.0.1");
        between.listen();

        // Between the two: passes the client's first bytes on in 8 pieces, 100 ms apart, and the rest as it comes.
        thread passing([&]() {
            try
            {
                auto from = between.accept();
                r_raw_socket to;
                to.create(AF_INET);
                to.connect("127.0.0.1", port, 5000);
                char buf[8192];
                int n = from.recv(buf, sizeof(buf));
                const int piece = n / 8 + 1;
                for(int at = 0; at < n; at += piece)
                {
                    to.send(buf + at, (size_t)min(piece, n - at));
                    this_thread::sleep_for(milliseconds(100));
                }
                const auto until = steady_clock::now() + seconds(10);
                while(steady_clock::now() < until)
                {
                    uint64_t ms = 5;
                    if(from.wait_till_recv_wont_block(ms)) { if((n = from.recv(buf, sizeof(buf))) <= 0) break; to.send(buf, (size_t)n); }
                    ms = 5;
                    if(to.wait_till_recv_wont_block(ms)) { if((n = to.recv(buf, sizeof(buf))) <= 0) break; from.send(buf, (size_t)n); }
                }
            }
            catch(...) {}
        });
        thread client([&]() {
            try
            {
                r_ssl_socket c(false);
                c.set_io_timeout(5000);
                c.connect("127.0.0.1", between_port);
            }
            catch(...) {}
        });

        bool handshaken = false;
        {
            auto conn = listener.accept();
            conn.set_io_timeout(400, own_limit ? 5000 : 400);
            try { conn.handshake(); } catch(const std::exception&) {}
            handshaken = conn.handshake_done();
        }
        client.join();
        passing.join();
        RTF_ASSERT_EQUAL(handshaken, own_limit);
    }
}

void test_r_utils::test_ssl_server_socket_rejects_plaintext_client()
{
    auto pems = r_ssl_server_config::generate_self_signed();
    auto cfg = make_shared<r_ssl_server_config>(pems.first, pems.second);

    int port = RTF_NEXT_PORT();

    r_ssl_server_socket listener(cfg);
    listener.bind(port, "127.0.0.1");
    listener.listen();

    int server_rc = 0;
    bool server_valid_after = true;
    thread t([&](){
        auto conn = listener.accept();
        char buf[64];
        server_rc = conn.recv(buf, sizeof(buf));
        server_valid_after = conn.valid();
    });

    r_socket client;
    client.connect("127.0.0.1", port);
    string junk = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
    client.send(junk.c_str(), junk.size());

    t.join();
    RTF_ASSERT(server_rc < 0);
    RTF_ASSERT(!server_valid_after);
}

void test_r_utils::test_ssl_server_socket_threaded_server()
{
    auto pems = r_ssl_server_config::generate_self_signed();
    auto cfg = make_shared<r_ssl_server_config>(pems.first, pems.second);

    int port = RTF_NEXT_PORT();

    atomic<int> served {0};
    r_server_threaded<r_ssl_server_socket> server(port, [&](r_ssl_server_socket& conn){
        uint32_t val = 0;
        r_networking::r_recv(conn, &val, 4);
        val *= 2;
        r_networking::r_send(conn, &val, 4);
        ++served;
    }, "127.0.0.1", 4);

    // The template default-constructs its listener; the config goes in here.
    server.get_socket().set_config(cfg);

    thread st(&r_server_threaded<r_ssl_server_socket>::start, &server);
    while(!server.started())
        this_thread::sleep_for(chrono::milliseconds(10));

    // Several clients at once: concurrent handshakes on the worker pool.
    const int N = 6;
    vector<thread> clients;
    atomic<int> ok {0};
    mutex errors_lock;
    vector<string> errors;
    for(int i = 0; i < N; ++i)
    {
        clients.emplace_back([&, i](){
            try
            {
                r_ssl_socket c(false);
                c.connect("127.0.0.1", port);
                uint32_t v = (uint32_t)(i + 1);
                r_networking::r_send(c, &v, 4);
                int got = r_networking::r_recv(c, &v, 4);
                if(got == 4 && v == (uint32_t)((i + 1) * 2))
                    ++ok;
                else
                {
                    lock_guard<mutex> g(errors_lock);
                    errors.push_back(r_string_utils::format("client %d: got %d bytes, value %u", i, got, v));
                }
            }
            catch(const std::exception& ex)
            {
                lock_guard<mutex> g(errors_lock);
                errors.push_back(r_string_utils::format("client %d: %s", i, ex.what()));
            }
        });
    }
    for(auto& c : clients)
        c.join();

    // stop() wakes accept() with a plain TCP connect; that must not hang.
    // Tear down before asserting: a joinable thread outliving a failed assert
    // would std::terminate() and hide the message.
    server.stop();
    st.join();
    server.join_all();

    for(auto& e : errors)
        printf("  %s\n", e.c_str());
    RTF_ASSERT(errors.empty());
    RTF_ASSERT(ok == N);
    RTF_ASSERT(served == N);
}


// ---------------------------------------------------------------------------
// r_recorder_id
// ---------------------------------------------------------------------------

void test_r_utils::test_recorder_id_kept()
{
    auto dir = r_fs::temp_file_name(r_fs::working_directory(), "recorder_id_ut_");
    r_fs::mkdir_p(dir);

    // Made the first time, in the form well_formed() takes, and kept.
    auto first = r_recorder_id::get_or_create(dir);
    RTF_ASSERT(r_recorder_id::well_formed(first));
    RTF_ASSERT(r_fs::file_exists(r_recorder_id::path(dir)));

    // The same on every later call (a restart), and not shared with another data directory.
    RTF_ASSERT(r_recorder_id::get_or_create(dir) == first);
    auto other = r_fs::temp_file_name(r_fs::working_directory(), "recorder_id_ut_");
    r_fs::mkdir_p(other);
    auto second = r_recorder_id::get_or_create(other);
    RTF_ASSERT(r_recorder_id::well_formed(second));
    RTF_ASSERT(second != first);

#ifndef IS_WINDOWS
    // Owner-only, as the data directory's other files are.
    struct stat st;
    RTF_ASSERT(::stat(r_recorder_id::path(dir).c_str(), &st) == 0);
    RTF_ASSERT((st.st_mode & 0777) == 0600);
#endif

    // Whitespace around a kept id is ignored.
    string padded = "  " + first + "\n";
    r_fs::atomic_write_private_file((const uint8_t*)padded.data(), padded.size(), r_recorder_id::path(dir));
    RTF_ASSERT(r_recorder_id::get_or_create(dir) == first);

    // A file that doesn't hold an id is replaced by a new one, which is then kept.
    string junk = "not-an-id";
    r_fs::atomic_write_private_file((const uint8_t*)junk.data(), junk.size(), r_recorder_id::path(dir));
    auto replaced = r_recorder_id::get_or_create(dir);
    RTF_ASSERT(r_recorder_id::well_formed(replaced));
    RTF_ASSERT(replaced != first);
    RTF_ASSERT(r_recorder_id::get_or_create(dir) == replaced);

    // No data directory, no id.
    RTF_ASSERT(r_recorder_id::get_or_create("").empty());

    r_fs::remove_file(r_recorder_id::path(dir));
    r_fs::rmdir(dir);
    r_fs::remove_file(r_recorder_id::path(other));
    r_fs::rmdir(other);
}

void test_r_utils::test_recorder_id_well_formed()
{
    RTF_ASSERT(r_recorder_id::well_formed("0f8fad5b-d9cb-469f-a165-70867728950e"));
    RTF_ASSERT(!r_recorder_id::well_formed("0F8FAD5B-D9CB-469F-A165-70867728950E")); // upper case
    RTF_ASSERT(!r_recorder_id::well_formed("0f8fad5bd9cb469fa16570867728950e"));     // no dashes
    RTF_ASSERT(!r_recorder_id::well_formed("0f8fad5b-d9cb-469f-a165-70867728950"));  // short
    RTF_ASSERT(!r_recorder_id::well_formed("0f8fad5b-d9cb-469f-a165-70867728950ee")); // long
    RTF_ASSERT(!r_recorder_id::well_formed("0f8fad5b-d9cb-469f-a165_70867728950e")); // wrong separator
    RTF_ASSERT(!r_recorder_id::well_formed("0f8fad5b-d9cb-469f-a165-7086772895zz")); // not hex
    RTF_ASSERT(!r_recorder_id::well_formed(""));
}

// ---------------------------------------------------------------------------
// r_local_api_token
// ---------------------------------------------------------------------------

void test_r_utils::test_local_api_token_roundtrip()
{
    auto dir = r_fs::temp_file_name(r_fs::working_directory(), "local_token_ut_");
    r_fs::mkdir_p(dir);

    // Nothing there yet.
    RTF_ASSERT(r_local_api_token::read(dir).is_null());
    RTF_ASSERT(r_local_api_token::read("").is_null());

    r_local_api_token::write(dir, "first-token");
    RTF_ASSERT(r_local_api_token::read(dir).value() == "first-token");

    // Rewritten in place (a Revere restart), surrounding whitespace ignored.
    r_local_api_token::write(dir, "  second-token\n");
    RTF_ASSERT(r_local_api_token::read(dir).value() == "second-token");

#ifndef IS_WINDOWS
    // Owner-only.
    struct stat st;
    RTF_ASSERT(::stat(r_local_api_token::path(dir).c_str(), &st) == 0);
    RTF_ASSERT((st.st_mode & 0777) == 0600);
#endif

    r_local_api_token::remove(dir);
    RTF_ASSERT(r_local_api_token::read(dir).is_null());
    // Removing what isn't there is fine.
    r_local_api_token::remove(dir);

    // An empty file isn't a token.
    r_fs::atomic_write_private_file((const uint8_t*)"", 0, r_local_api_token::path(dir));
    RTF_ASSERT(r_local_api_token::read(dir).is_null());
    r_local_api_token::remove(dir);

    r_fs::rmdir(dir);

    // Where Revere keeps it by default is knowable.
    auto top = r_local_api_token::default_top_dir();
    RTF_ASSERT(!top.empty());
    RTF_ASSERT(r_string_utils::contains(r_string_utils::to_lower(top), "revere"));
}

void test_r_utils::test_local_api_token_loopback_hosts()
{
    RTF_ASSERT(r_local_api_token::is_loopback_host("127.0.0.1"));
    RTF_ASSERT(r_local_api_token::is_loopback_host("127.1.2.3"));
    RTF_ASSERT(r_local_api_token::is_loopback_host("localhost"));
    RTF_ASSERT(r_local_api_token::is_loopback_host("LocalHost"));
    RTF_ASSERT(r_local_api_token::is_loopback_host("::1"));
    RTF_ASSERT(r_local_api_token::is_loopback_host("[::1]"));
    RTF_ASSERT(!r_local_api_token::is_loopback_host("192.168.1.10"));
    RTF_ASSERT(!r_local_api_token::is_loopback_host("10.127.0.1"));
    RTF_ASSERT(!r_local_api_token::is_loopback_host("localhost.evil.com"));
    RTF_ASSERT(!r_local_api_token::is_loopback_host(""));

    RTF_ASSERT(r_local_api_token::bearer("abc") == "Bearer abc");
}


// What a pinning client sees is exactly what the server reports (and so what
// Revere's UI shows the user to compare against).
void test_r_utils::test_ssl_client_sees_server_fingerprint()
{
    auto pems = r_ssl_server_config::generate_self_signed();
    auto cfg = make_shared<r_ssl_server_config>(pems.first, pems.second);

    int port = RTF_NEXT_PORT();
    r_ssl_server_socket listener(cfg);
    listener.bind(port, "127.0.0.1");
    listener.listen();

    thread t([&](){
        try
        {
            auto conn = listener.accept();
            uint8_t b = 0;
            r_networking::r_recv(conn, &b, 1);
            r_networking::r_send(conn, &b, 1);
        }
        catch(...) {}
    });

    r_ssl_socket client(false);
    RTF_ASSERT(client.peer_cert_fingerprint_sha256().empty());   // not connected yet
    client.connect("127.0.0.1", port);
    auto seen = client.peer_cert_fingerprint_sha256();
    RTF_ASSERT(seen == cfg->fingerprint_sha256());
    RTF_ASSERT(seen.size() == 95);

    uint8_t b = 7;
    r_networking::r_send(client, &b, 1);
    r_networking::r_recv(client, &b, 1);
    client.close();
    t.join();

    // Hashing helper agrees on known input: SHA-256("abc").
    auto abc = tls_fingerprint_sha256((const uint8_t*)"abc", 3);
    RTF_ASSERT(abc.substr(0, 11) == "BA:78:16:BF");
    RTF_ASSERT(abc.substr(abc.size() - 11) == "F2:00:15:AD");
}

void test_r_utils::test_normalize_mac()
{
    using namespace r_utils::r_networking;
    RTF_ASSERT(r_normalize_mac("00:1b:2c:3d:4e:5f").value() == "00:1b:2c:3d:4e:5f");
    RTF_ASSERT(r_normalize_mac("00-1B-2C-3D-4E-5F").value() == "00:1b:2c:3d:4e:5f");
    RTF_ASSERT(r_normalize_mac(" 0:1b:2:3d:4e:5f ").value() == "00:1b:02:3d:4e:5f");   // macOS arp's spelling
    for(auto bad : {"", "00:1b:2c:3d:4e", "00:1b:2c:3d:4e:5f:60", "00:1b:2c:3d:4e:zz", "001b:2c:3d:4e:5f:", "000:1b:2c:3d:4e:5f",
                    "00:00:00:00:00:00", "ff:ff:ff:ff:ff:ff", "00:1b:2c:3d:4e:5f'; DROP TABLE cameras;--"})
        RTF_ASSERT(r_normalize_mac(bad).is_null());
}

void test_r_utils::test_parse_proc_net_arp()
{
    using namespace r_utils::r_networking;
    const std::string text =
        "IP address       HW type     Flags       HW address            Mask     Device\n"
        "192.168.1.20     0x1         0x2         00:1B:2C:3D:4E:5F     *        eth0\n"
        "192.168.1.21     0x1         0x0         00:00:00:00:00:00     *        eth0\n"
        "192.168.1.2      0x1         0x2         66:77:88:99:aa:bb     *        eth0\n";
    RTF_ASSERT(r_parse_proc_net_arp(text, "192.168.1.20").value() == "00:1b:2c:3d:4e:5f");
    RTF_ASSERT(r_parse_proc_net_arp(text, "192.168.1.2").value() == "66:77:88:99:aa:bb");
    RTF_ASSERT(r_parse_proc_net_arp(text, "192.168.1.21").is_null());   // incomplete entry
    RTF_ASSERT(r_parse_proc_net_arp(text, "192.168.1.22").is_null());
    RTF_ASSERT(r_parse_proc_net_arp("", "192.168.1.20").is_null());
    RTF_ASSERT(r_parse_proc_net_arp(text, "192.168.1.2 ").is_null());
}

void test_r_utils::test_nullable_bool_is_explicit()
{
    // A nullable never turns into a bool by itself, nor through one into a char or a number: a std::string
    // assigned a nullable became "\x01", and av_d2q given one read 1.0. Asking it in a condition still works.
    static_assert(!std::is_convertible<r_nullable<std::string>, bool>::value, "no implicit bool");
    static_assert(!std::is_assignable<std::string&, r_nullable<std::string>>::value, "no string from a nullable");
    static_assert(!std::is_convertible<r_nullable<float>, double>::value, "no number from a nullable");
    static_assert(std::is_constructible<bool, r_nullable<std::string>>::value, "still testable");
    r_nullable<std::string> n;
    RTF_ASSERT(!n);
    n.set_value("x");
    RTF_ASSERT(n && n.value() == "x");
}

void test_r_utils::test_restart_windows_command_line()
{
    using r_utils::r_restart::windows_command_line;
    RTF_ASSERT(windows_command_line({R"(C:\Program Files\Revere\revere.exe)", "--start_minimized"}) ==
               R"("C:\Program Files\Revere\revere.exe" --start_minimized)");
    // A trailing backslash before the closing quote is doubled.
    RTF_ASSERT(windows_command_line({"revere.exe", "--data-dir", R"(C:\my data\)"}) ==
               R"(revere.exe --data-dir "C:\my data\\")");
    RTF_ASSERT(windows_command_line({"a", "", R"(say "hi")"}) == R"(a "" "say \"hi\"")");
    RTF_ASSERT(windows_command_line({"a", R"(back\slash)"}) == R"(a back\slash)");
#ifdef IS_WINDOWS
    // And Windows reads back what was written.
    std::vector<std::string> args = {R"(C:\Program Files\Revere\revere.exe)", "--data-dir", R"(C:\my data\)", "",
                                     R"(q"uo\"te)", "tab\there"};
    auto w = r_utils::r_string_utils::convert_multi_byte_string_to_wide_string(windows_command_line(args));
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(w.c_str(), &argc);
    RTF_ASSERT(argv != nullptr);
    RTF_ASSERT(argc == (int)args.size());
    for(int i = 0; i < argc; ++i)
        RTF_ASSERT(r_utils::r_string_utils::convert_wide_string_to_multi_byte_string(argv[i]) == args[i]);
    LocalFree(argv);
#endif
}

void test_r_utils::test_restart_not_restarted()
{
    // A process restart() didn't start has nothing to wait for.
    auto start = std::chrono::steady_clock::now();
    RTF_ASSERT(!r_utils::r_restart::wait_for_predecessor(std::chrono::seconds(5)));
    RTF_ASSERT(std::chrono::steady_clock::now() - start < std::chrono::seconds(1));
}

void test_r_utils::test_udp_socket_recv_timeout()
{
    r_udp_socket rx;
    rx.bind(0, "127.0.0.1");
    rx.set_recv_timeout(std::chrono::milliseconds(100));
    uint8_t in[16] = {};
    r_socket_address from(0);
    auto before = std::chrono::steady_clock::now();
    RTF_ASSERT(rx.recvfrom(in, sizeof(in), from) < 0);
    RTF_ASSERT(rx.timed_out());
    RTF_ASSERT(std::chrono::steady_clock::now() - before < std::chrono::seconds(5));
}

void test_r_utils::test_local_ip_for()
{
    // Loopback and anything not an IPv4 literal give no answer.
    RTF_ASSERT(r_networking::r_local_ip_for("127.0.0.1").empty());
    RTF_ASSERT(r_networking::r_local_ip_for("not an address").empty());
    RTF_ASSERT(r_networking::r_local_ip_for("").empty());
    // A public address: empty with no network, else one of ours (not loopback).
    auto ip = r_networking::r_local_ip_for("8.8.8.8");
    if(!ip.empty())
    {
        RTF_ASSERT(ip.compare(0, 4, "127.") != 0);
        RTF_ASSERT(ip != "0.0.0.0");
        RTF_ASSERT(r_networking::r_is_own_ip(ip));
    }
    RTF_ASSERT(r_networking::r_is_own_ip("127.0.0.1"));
    // An address for documentation, never a computer's own (RFC 5737).
    RTF_ASSERT(!r_networking::r_is_own_ip("192.0.2.1"));
    RTF_ASSERT(!r_networking::r_is_own_ip("not an address"));
    RTF_ASSERT(!r_networking::r_is_own_ip(""));
}

void test_r_utils::test_tm_conversions()
{
    auto epoch = r_time_utils::to_utc_tm(0);
    RTF_ASSERT_EQUAL(epoch.tm_year, 70);
    RTF_ASSERT_EQUAL(epoch.tm_mon, 0);
    RTF_ASSERT_EQUAL(epoch.tm_mday, 1);
    RTF_ASSERT_EQUAL(epoch.tm_hour, 0);

    const time_t t = 1700000000;  // 2023-11-14T22:13:20Z
    auto u = r_time_utils::to_utc_tm(t);
    RTF_ASSERT_EQUAL(u.tm_year, 123);
    RTF_ASSERT_EQUAL(u.tm_mon, 10);
    RTF_ASSERT_EQUAL(u.tm_mday, 14);
    RTF_ASSERT_EQUAL(u.tm_hour, 22);
    RTF_ASSERT_EQUAL(u.tm_min, 13);
    RTF_ASSERT_EQUAL(u.tm_sec, 20);
    RTF_ASSERT_EQUAL((int64_t)r_time_utils::utc_tm_to_time_t(u), (int64_t)t);

    // Out-of-range fields roll over, as with mktime: January 32 is February 1.
    std::tm jan32 {};
    jan32.tm_year = 123;
    jan32.tm_mon = 0;
    jan32.tm_mday = 32;
    auto feb1 = r_time_utils::to_utc_tm(r_time_utils::utc_tm_to_time_t(jan32));
    RTF_ASSERT_EQUAL(feb1.tm_mon, 1);
    RTF_ASSERT_EQUAL(feb1.tm_mday, 1);

    // Local time round-trips through mktime.
    auto l = r_time_utils::to_local_tm(t);
    RTF_ASSERT_EQUAL((int64_t)mktime(&l), (int64_t)t);

    auto c = r_time_utils::to_ctime_string(t);
    RTF_ASSERT_EQUAL(c.size(), (size_t)25);
    RTF_ASSERT(c.back() == '\n');
}

void test_r_utils::test_set_env()
{
    const string name = "R_UTILS_TEST_SET_ENV";
    r_std_utils::set_env(name, "abc");
    RTF_ASSERT_EQUAL(r_std_utils::get_env(name), string("abc"));
    r_std_utils::set_env(name, "def");
    RTF_ASSERT_EQUAL(r_std_utils::get_env(name), string("def"));
    r_std_utils::unset_env(name);
    RTF_ASSERT(r_std_utils::get_env(name).empty());
}

void test_r_utils::test_current_pid()
{
    auto p = r_process::get_current_pid();
    RTF_ASSERT(p.valid());
    RTF_ASSERT(p.id() > 0);
    r_pid none;
    RTF_ASSERT_EQUAL(none.id(), (int64_t)0);
}

#ifndef IS_WINDOWS
// What a library with a thread of its own does at exit: it waits for the thread
// to end. In a forked copy of this process that thread doesn't exist. A real
// library waits forever there; this one gives up, so a failing test leaves
// nothing behind.
static const auto CLEANUP_GIVES_UP = chrono::seconds(8);
static atomic<bool> _cleanup_waits {false};
static atomic<bool> _helper_ended {false};

static void _library_cleanup()
{
    auto until = chrono::steady_clock::now() + CLEANUP_GIVES_UP;
    while(_cleanup_waits && !_helper_ended && chrono::steady_clock::now() < until)
        this_thread::sleep_for(chrono::milliseconds(10));
}

static string _when_written(const string& path, chrono::seconds timeout = chrono::seconds(5))
{
    auto until = chrono::steady_clock::now() + timeout;
    while(chrono::steady_clock::now() < until)
    {
        if(r_fs::file_exists(path) && r_fs::file_size(path) > 0)
        {
            auto bytes = r_fs::read_file(path);
            if(bytes.back() == '\n')
                return string(bytes.begin(), bytes.end() - 1);
        }
        this_thread::sleep_for(chrono::milliseconds(10));
    }
    return "";
}
#endif

// Starting a detached program must not run the cleanup of this process's
// libraries in a copy of it, and wait for that.
void test_r_utils::test_process_detached_without_cleanup()
{
#ifndef IS_WINDOWS
    const string path = "process_detached.txt";
    if(r_fs::file_exists(path))
        r_fs::remove_file(path);

    static bool registered = (atexit(_library_cleanup) == 0);
    RTF_ASSERT(registered);
    atomic<bool> stop {false};
    _helper_ended = false;
    _cleanup_waits = true;
    thread helper([&](){
        while(!stop)
            this_thread::sleep_for(chrono::milliseconds(5));
        _helper_ended = true;
    });

    auto before = chrono::steady_clock::now();
    bool threw = false;
    try
    {
        r_process p("/bin/sh -c \"echo $$ > " + path + "\"", true);
        p.start();
    }
    catch(const exception&) { threw = true; }
    auto took = chrono::steady_clock::now() - before;

    auto pid = atoll(_when_written(path).c_str());
    _cleanup_waits = false;
    stop = true;
    helper.join();

    RTF_ASSERT(!threw);
    RTF_ASSERT(took < CLEANUP_GIVES_UP / 2);
    RTF_ASSERT(pid > 0);

    // Once ended, it's gone from the process list too, though nobody asked.
    auto until = chrono::steady_clock::now() + chrono::seconds(5);
    while(::kill((pid_t)pid, 0) == 0 && chrono::steady_clock::now() < until)
        this_thread::sleep_for(chrono::milliseconds(10));
    RTF_ASSERT(::kill((pid_t)pid, 0) != 0);
    r_fs::remove_file(path);
#endif
}

// A program that isn't there: the caller is told, and no copy of this process
// carries on in its place.
void test_r_utils::test_process_program_missing()
{
#ifndef IS_WINDOWS
    const string path = "process_copy.txt";
    if(r_fs::file_exists(path))
        r_fs::remove_file(path);

    const auto self = getpid();
    for(bool detached : {true, false})
    {
        string why;
        try
        {
            r_process p("/nonexistent/program --flag", detached);
            p.start();
        }
        catch(const exception& e) { why = e.what(); }
        if(getpid() != self)
        {
            string text = "a copy\n";
            r_fs::write_file((const uint8_t*)text.c_str(), text.size(), path);
            _exit(0);
        }
        RTF_ASSERT(_when_written(path, chrono::seconds(1)).empty());
        RTF_ASSERT(why.find("/nonexistent/program") != string::npos);
        RTF_ASSERT(why.find(strerror(ENOENT)) != string::npos);
    }
    RTF_ASSERT_THROWS(r_process("", true).start(), exception);
#endif
}

// A program this process starts inherits none of its sockets. With a listening
// one it would hold the port if this process crashed or was killed. Other open
// files are passed on. An AppImage's runtime counts on that: it keeps
// the AppImage open for as long as a program holds its pipe.
void test_r_utils::test_process_passes_no_sockets_on()
{
#ifdef IS_LINUX
    const string path = "process_sockets.txt";
    if(r_fs::file_exists(path))
        r_fs::remove_file(path);
    int keeps_open[2];
    RTF_ASSERT(pipe(keeps_open) == 0);
    int port = RTF_NEXT_PORT();

    r_process p("/bin/sh -c \"echo $$ > " + path + "; exec sleep 20\"", true);
    {
        r_socket listening, client;
        listening.bind(port, "127.0.0.1");
        listening.listen();
        client.connect("127.0.0.1", port);
        auto accepted = listening.accept();
        r_udp_socket udp;
        r_udp_receiver receiver;
        p.start();
    }
    auto pid = (pid_t)atoll(_when_written(path).c_str());

    int sockets = 0;
    bool pipe_passed_on = false;
    if(pid > 0)
    {
        for(int fd = 3; fd < 1024; ++fd)
        {
            char target[256] = {0};
            auto link = "/proc/" + to_string(pid) + "/fd/" + to_string(fd);
            if(readlink(link.c_str(), target, sizeof(target) - 1) <= 0)
                continue;
            if(strncmp(target, "socket:", 7) == 0)
                ++sockets;
            if(fd == keeps_open[1])
                pipe_passed_on = (strncmp(target, "pipe:", 5) == 0);
        }
    }
    bool still_runs = (pid > 0 && ::kill(pid, 0) == 0);
    if(pid > 0)
        ::kill(pid, SIGKILL);
    close(keeps_open[0]);
    close(keeps_open[1]);

    RTF_ASSERT(still_runs);
    RTF_ASSERT_EQUAL(sockets, 0);
    RTF_ASSERT(pipe_passed_on);
    r_fs::remove_file(path);
#endif
}

// Arguments arrive as they were given, quoted ones in one piece, and only a
// detached program has a session of its own, which a closing terminal doesn't
// reach.
void test_r_utils::test_process_arguments_and_session()
{
#ifndef IS_WINDOWS
    const string path = "process_args.txt";
    for(bool detached : {true, false})
    {
        if(r_fs::file_exists(path))
            r_fs::remove_file(path);
        r_process p("/bin/sh -c \"echo $$ $# $0 $1 $2 > " + path + "; sleep 1\" --camera \"front door\" last", detached);
        p.start();
        RTF_ASSERT(p.get_pid().valid() == !detached);
        auto text = _when_written(path);
        auto pid = (pid_t)atoll(text.c_str());
        RTF_ASSERT(pid > 0);
        RTF_ASSERT(text == to_string(pid) + " 2 --camera front door last");
        RTF_ASSERT((getsid(pid) == pid) == detached);
        if(!detached)
        {
            RTF_ASSERT(p.get_pid().pid == pid);
            int code = 0;
            RTF_ASSERT(p.wait(code) == R_PROCESS_EXITED);
        }
    }
    r_fs::remove_file(path);
#endif
}

void test_r_utils::test_app_instance_one_holder()
{
    // A name and lock no installed build uses.
    const string name = "RUtilsTest" + r_uuid::generate();
    const string path = "app_instance_test.lock";
    {
        r_app_instance first(name, path);
        RTF_ASSERT(first.held());
        RTF_ASSERT(!first.quit_requested());

        // Its pid is in the lock file, for a quit that has to be forced.
        auto bytes = r_fs::read_file(path);
        RTF_ASSERT_EQUAL((int64_t)atoll(string(bytes.begin(), bytes.end()).c_str()), r_process::get_current_pid().id());

        r_app_instance second(name, path);
        RTF_ASSERT(!second.held());

        first.release();
        RTF_ASSERT(!first.held());
    }
    // Free once the holder let go.
    r_app_instance third(name, path);
    RTF_ASSERT(third.held());
    third.release();
    if(r_fs::file_exists(path))
        r_fs::remove_file(path);
}

void test_r_utils::test_app_instance_quit_when_not_running()
{
    const string name = "RUtilsTest" + r_uuid::generate();
    const string path = "app_instance_absent.lock";
    if(r_fs::file_exists(path))
        r_fs::remove_file(path);
    auto before = std::chrono::steady_clock::now();
    RTF_ASSERT(r_app_instance::request_quit(name, path, std::chrono::seconds(10), std::chrono::seconds(5)));
    // Nothing to wait for.
    RTF_ASSERT(std::chrono::steady_clock::now() - before < std::chrono::seconds(2));
}

void test_r_utils::test_direct_file_write()
{
    const string path = "direct_file_test.tmp";
    {
        auto buf = r_direct_file::aligned_buffer(2 * r_direct_file::ALIGNMENT);
        RTF_ASSERT(((uintptr_t)buf.get() % r_direct_file::ALIGNMENT) == 0);
        memset(buf.get(), 0x5A, 2 * r_direct_file::ALIGNMENT);
        r_direct_file f(path);
        f.write(buf.get(), 2 * r_direct_file::ALIGNMENT);
        f.write(buf.get(), r_direct_file::ALIGNMENT);
        f.sync();
    }
    RTF_ASSERT_EQUAL(r_fs::file_size(path), (uint64_t)(3 * r_direct_file::ALIGNMENT));
    auto bytes = r_fs::read_file(path);
    RTF_ASSERT(bytes.front() == 0x5A && bytes.back() == 0x5A);
    r_fs::remove_file(path);
}

void test_r_utils::test_platform_names()
{
    string os = r_platform::os_id();
    RTF_ASSERT(os == "windows" || os == "macos" || os == "linux");
    string arch = r_platform::arch_name();
    RTF_ASSERT(arch == "x86_64" || arch == "arm64");
    auto ext = r_dynamic_library::extension();
    RTF_ASSERT(ext == ".dll" || ext == ".dylib" || ext == ".so");
    RTF_ASSERT(r_platform::is_windows() == (ext == ".dll"));
    RTF_ASSERT(r_platform::is_windows() == (string(r_platform::exe_suffix()) == ".exe"));
}

void test_r_utils::test_next_port_skips_a_port_in_use()
{
#ifndef _WIN32
    // Test processes run at the same time on one machine and each counts ports up from a place of its own, so a port
    // another process holds is skipped. Hold the one after this one, and the next asked for must not be it.
    int first = RTF_NEXT_PORT();
    if(first >= 39990)
        return;
    int held = ::socket(AF_INET, SOCK_STREAM, 0);
    RTF_ASSERT(held >= 0);
    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)(first + 1));
    const bool bound = ::bind(held, (sockaddr*)&addr, sizeof(addr)) == 0 && ::listen(held, 1) == 0;
    int second = RTF_NEXT_PORT();
    ::close(held);
    RTF_ASSERT(second != first);
    if(bound)
        RTF_ASSERT(second != first + 1);
#endif
}

void test_r_utils::test_malloc_tuning_choice()
{
    using namespace r_utils::r_malloc_tuning;

    // Nothing set: the default. Other tunables don't count as a threshold.
    RTF_ASSERT(choose_mmap_threshold(nullptr, nullptr, nullptr) == DEFAULT_MMAP_THRESHOLD);
    RTF_ASSERT(choose_mmap_threshold("", "", "glibc.malloc.arena_max=4") == DEFAULT_MMAP_THRESHOLD);

    // Revere's own variable: off, a value, or the default for what isn't a number of bytes.
    RTF_ASSERT(choose_mmap_threshold("0", nullptr, nullptr) == 0);
    RTF_ASSERT(choose_mmap_threshold("1048576", nullptr, nullptr) == 1048576);
    RTF_ASSERT(choose_mmap_threshold("4096", nullptr, nullptr) == MIN_MMAP_THRESHOLD);
    for(const char* bad : {"off", "-1", "64k", "99999999999999999999", "3000000000", "1", "4095"})
        RTF_ASSERT(choose_mmap_threshold(bad, nullptr, nullptr) == DEFAULT_MMAP_THRESHOLD);

    // glibc's own settings are left in charge, unless revere's variable is set too.
    RTF_ASSERT(choose_mmap_threshold(nullptr, "262144", nullptr) == 0);
    RTF_ASSERT(choose_mmap_threshold(nullptr, nullptr, "glibc.malloc.mmap_threshold=262144") == 0);
    RTF_ASSERT(choose_mmap_threshold("1048576", "262144", nullptr) == 1048576);
}
