#include "test_ut_keys.h"
#include "r_utils/r_test_key_dir.h"
#include "r_utils/r_secure_store.h"
#include "r_utils/r_file.h"
#include <filesystem>

using namespace r_utils;
using namespace std;

REGISTER_TEST_FIXTURE(test_ut_keys);

// For every fixture in this binary: camera logins and the web password are encrypted under a key in a temporary
// directory, never the key of whoever runs the tests (r_utils/r_test_key_dir.h).
static r_test_key_dir test_keys;

void test_ut_keys::test_key_is_the_test_runs_own()
{
    const auto dir = r_test_key_dir::path();
    RTF_ASSERT(!dir.empty());
    RTF_ASSERT(std::filesystem::equivalent(std::filesystem::path(dir).parent_path(), std::filesystem::temp_directory_path()));

    // A key that is asked for is made there.
    r_test_key_dir::again();
    r_secure_store store;
    RTF_ASSERT(store.get_master_key().size() == 32);
    RTF_ASSERT(r_fs::file_exists(dir + PATH_SLASH + "encryption.key"));
}
