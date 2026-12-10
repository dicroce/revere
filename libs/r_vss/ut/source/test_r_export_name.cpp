#include "test_r_export_name.h"
#include "r_vss/r_export_name.h"
#include <string>

using namespace r_vss;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_export_name);

void test_r_export_name::test_ordinary_names_are_taken()
{
    // As the web UI and Vision name them: <camera>_<start>_<end>.mov with filesystem-safe times.
    RTF_ASSERT(is_safe_export_filename("Front_door_2026-12-09T22-10-00_2026-12-09T22-15-00.mov"));
    RTF_ASSERT(is_safe_export_filename("clip.mp4"));
    RTF_ASSERT(is_safe_export_filename("Garage camera (east) 'old'.mov"));
    RTF_ASSERT(is_safe_export_filename("caf\xc3\xa9.mov"));
    RTF_ASSERT(is_safe_export_filename("...mov"));
    RTF_ASSERT(is_safe_export_filename(string(255, 'a')));
}

void test_r_export_name::test_names_that_leave_the_folder_are_refused()
{
    for(const char* name : {"", ".", "..", "../x.mov", "a/b.mov", "/etc/x", "a\\b.mov", "..\\x.mov", "C:x.mov", "x.mov:stream"})
        RTF_ASSERT(!is_safe_export_filename(name));
    RTF_ASSERT(!is_safe_export_filename(string(256, 'a')));
    RTF_ASSERT(!is_safe_export_filename(string("a") + '\0' + "b.mov"));
}

void test_r_export_name::test_names_that_break_the_download_header_are_refused()
{
    RTF_ASSERT(!is_safe_export_filename("a\".mov"));
    RTF_ASSERT(!is_safe_export_filename("\""));
    RTF_ASSERT(!is_safe_export_filename("x.mov\"; filename*=UTF-8''y.html"));
    RTF_ASSERT(!is_safe_export_filename("x.mov\r\nSet-Cookie: a=b"));
    RTF_ASSERT(!is_safe_export_filename("x\tmov"));
    RTF_ASSERT(!is_safe_export_filename("x\x7f.mov"));
}
