#include "test_start_checks.h"
#include "utils.h"
#include "r_utils/r_file.h"
#include "r_utils/r_socket.h"
#include <string>

using namespace revere;
using namespace r_utils;
using namespace std;

REGISTER_TEST_FIXTURE(test_start_checks);

namespace
{

string _make_file(const string& path)
{
    auto f = r_file::open(path, "w+");
    fprintf(f, "not a directory");
    return path;
}

}

void test_start_checks::setup()
{
    r_raw_socket::socket_startup();
}

void test_start_checks::teardown()
{
    set_data_dir(string());
    r_raw_socket::socket_cleanup();
}

void test_start_checks::test_a_data_dir_that_can_be_made_is_made()
{
    auto top = r_fs::temp_file_name(".", "ddok_");
    auto dir = top + PATH_SLASH + "revere";
    set_data_dir(dir);
    RTF_ASSERT_EQUAL(data_dir_problem(), string());
    RTF_ASSERT(r_fs::is_dir(dir));
    // The check leaves nothing behind in it.
    RTF_ASSERT(!r_fs::file_exists(dir + PATH_SLASH + ".revere_write_check"));
    // And an existing one is fine too.
    RTF_ASSERT_EQUAL(data_dir_problem(), string());
    r_fs::rmdir(dir);
    r_fs::rmdir(top);
}

void test_start_checks::test_a_data_dir_that_cant_be_made_says_why()
{
    // A file where a directory above it should be: it can't be made, whoever runs the test.
    auto file = _make_file(r_fs::temp_file_name(".", "ddfile_"));
    set_data_dir(file + PATH_SLASH + "revere");
    auto problem = data_dir_problem();
    RTF_ASSERT(problem.find("Revere can't make its data directory.") == 0);
    RTF_ASSERT(problem.find(file) != string::npos);
    // The OS's reason, and not the stack an r_exception's what() carries after it.
    RTF_ASSERT(problem.back() == ')');
    RTF_ASSERT(problem.find('\n') == string::npos);
    r_fs::remove_file(file);
}

void test_start_checks::test_a_data_dir_that_cant_be_written_says_why()
{
    // The data directory is a file: it's there, but nothing can be made in it.
    auto file = _make_file(r_fs::temp_file_name(".", "ddfile_"));
    set_data_dir(file);
    auto problem = data_dir_problem();
    RTF_ASSERT(problem.find("Revere can't write in its data directory, " + file + " (") == 0);
    RTF_ASSERT(problem.find('\n') == string::npos);
    r_fs::remove_file(file);
}

void test_start_checks::test_a_taken_web_port_says_so_and_a_free_one_doesnt()
{
    // A port this test can hold: the first free one from here up.
    r_socket holder;
    int port = 0;
    for(int p = 28088; p < 28188 && port == 0; ++p)
    {
        try
        {
            holder.bind(p, "127.0.0.1");
            holder.listen();
            port = p;
        }
        catch(const exception&)
        {
            holder.close();
        }
    }
    RTF_ASSERT(port != 0);

    auto problem = web_port_problem(port);
    RTF_ASSERT(problem.find("Revere can't listen on 127.0.0.1:" + to_string(port) + " ") == 0);
    // The socket's own words: which address and port, and the OS's reason after them.
    RTF_ASSERT(problem.find("Unable to bind 127.0.0.1 port " + to_string(port) + " (") != string::npos);
    RTF_ASSERT(problem.find("Another Revere on this machine") != string::npos);
    RTF_ASSERT(problem.find('\n') == string::npos);

    // Once it's let go, the port is free, and the check doesn't keep it.
    holder.close();
    RTF_ASSERT_EQUAL(web_port_problem(port), string());
    RTF_ASSERT_EQUAL(web_port_problem(port), string());
}
