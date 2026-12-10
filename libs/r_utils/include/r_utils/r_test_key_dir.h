#ifndef r_utils_r_test_key_dir_h
#define r_utils_r_test_key_dir_h

// For unit test binaries only.
//
// r_secure_store keeps the key that camera logins and the web password are encrypted with in the home directory of
// whoever runs it (/etc/revere for root), and makes one there when none exists. A test binary must neither read nor
// make that key. One r_test_key_dir at file scope gives the whole binary a key of its own:
//
//     static r_utils::r_test_key_dir test_keys;
//
// Before main() it makes a new directory under the system's temporary directory and points r_secure_store at it. The
// directory and its key are removed when the binary ends. If the directory can't be made the binary stops, rather than
// go on with the real key.
//
// A test that points r_secure_store somewhere else goes back with again(), never with set_key_dir("").

#include "r_utils/r_secure_store.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>
#include <string>
#include <system_error>

namespace r_utils
{

class r_test_key_dir
{
public:
    r_test_key_dir()
    {
        namespace fs = std::filesystem;
        std::random_device random;
        std::error_code ec;
        auto temp = fs::temp_directory_path(ec);
        for(int tries = 0; !ec && _dir().empty() && tries < 16; ++tries)
        {
            auto dir = temp / ("revere_test_keys_" + std::to_string(random()) + "_" + std::to_string(random()));
            std::error_code made;
            // False for one that exists already: another name is tried, so the directory is this run's alone.
            if(fs::create_directory(dir, made) && !made)
            {
                fs::permissions(dir, fs::perms::owner_all, made);
                _dir() = dir.string();
            }
        }
        if(_dir().empty())
        {
            fprintf(stderr, "r_test_key_dir: no temporary directory for the tests' credential key.\n");
            std::abort();
        }
        r_secure_store::set_key_dir(_dir());
    }

    // r_secure_store is left pointing at the removed directory: anything that asked for a key after this would fail,
    // not fall back to the real one.
    ~r_test_key_dir()
    {
        std::error_code ec;
        std::filesystem::remove_all(_dir(), ec);
    }

    r_test_key_dir(const r_test_key_dir&) = delete;
    r_test_key_dir& operator=(const r_test_key_dir&) = delete;

    // The directory the binary's key is kept in. Empty when the binary has no r_test_key_dir.
    static const std::string& path() { return _dir(); }

    // Back to the binary's own key, after a test pointed r_secure_store at a directory of its own.
    static void again() { r_secure_store::set_key_dir(_dir()); }

private:
    static std::string& _dir()
    {
        static std::string dir;
        return dir;
    }
};

}

#endif
