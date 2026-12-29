#include "test_r_export_jobs.h"
#include "r_vss/r_export_jobs.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>

using namespace r_vss;
using namespace std;
using namespace std::chrono;
namespace fs = std::filesystem;

REGISTER_TEST_FIXTURE(test_r_export_jobs);

static fs::path _dir;

void test_r_export_jobs::setup()
{
    _dir = fs::temp_directory_path() / ("r_export_jobs_ut_" + to_string(steady_clock::now().time_since_epoch().count()));
    fs::create_directories(_dir);
}

void test_r_export_jobs::teardown()
{
    std::error_code ec;
    fs::remove_all(_dir, ec);
}

static const uint64_t PLENTY = 100 * r_export_jobs::MIN_FREE_BYTES;

// An export that has ended, with its file.
static string _exported(r_export_jobs& jobs, const string& id, const string& name, steady_clock::time_point now)
{
    RTF_ASSERT(jobs.admit(id, name, 9));
    ofstream(_dir / name, ios::binary) << id << string(1000 - id.size(), '.');
    jobs.finished(id, false, now);
    return (_dir / name).string();
}

// A download of it that has ended. The file it was sent from.
static fs::path _downloaded(r_export_jobs& jobs, const string& id, bool whole, steady_clock::time_point now)
{
    const auto file = jobs.download_began(id);
    RTF_ASSERT(file);
    RTF_ASSERT(fs::file_size(*file) == 1000);
    jobs.download_ended(id, whole, now);
    return *file;
}

void test_r_export_jobs::test_a_download_can_be_asked_for_again()
{
    r_export_jobs jobs(_dir.string(), []() { return PLENTY; });
    const auto t = steady_clock::now();
    _exported(jobs, "a", "a.mp4", t);

    // The first one breaks off. Nothing is removed under a second one, however long that takes.
    const auto file = _downloaded(jobs, "a", false, t);
    jobs.forget_old(t + minutes(59));
    RTF_ASSERT(jobs.find("a") && jobs.find("a")->file_name == "a.mp4");
    RTF_ASSERT(jobs.download_began("a") == file.string());
    jobs.forget_old(t + minutes(200));
    RTF_ASSERT(jobs.find("a") && fs::exists(file));

    // All of it was sent: kept a little longer, then removed.
    jobs.download_ended("a", true, t + minutes(200));
    jobs.forget_old(t + minutes(204));
    RTF_ASSERT(jobs.find("a") && fs::exists(file));
    jobs.forget_old(t + minutes(205));
    RTF_ASSERT(!jobs.find("a") && !fs::exists(file));
    RTF_ASSERT(!jobs.download_began("a"));

    // An export that failed has no file.
    RTF_ASSERT(jobs.admit("b", "b.mp4", 9));
    jobs.finished("b", true, t);
    RTF_ASSERT(!jobs.download_began("b"));
}

// It may be wanted where it is. Its job is forgotten once another export ends after five minutes.
void test_r_export_jobs::test_a_file_nobody_downloaded_stays()
{
    const auto t = steady_clock::now();
    string path;
    {
        r_export_jobs jobs(_dir.string(), []() { return (uint64_t)0; });
        path = _exported(jobs, "a", "a.mp4", t);
        jobs.forget_old(t + hours(5));
        RTF_ASSERT(jobs.find("a"));
        _exported(jobs, "b", "b.mp4", t + minutes(6));
        RTF_ASSERT(!jobs.find("a") && jobs.find("b"));
        jobs.forget_all_downloaded();
    }
    r_export_jobs again(_dir.string(), []() { return (uint64_t)0; });
    RTF_ASSERT(fs::exists(path));
}

void test_r_export_jobs::test_a_file_of_the_same_name_later()
{
    r_export_jobs jobs(_dir.string(), []() { return PLENTY; });
    const auto t = steady_clock::now();
    _exported(jobs, "a", "same.mp4", t);
    const auto first = _downloaded(jobs, "a", false, t);
    const auto path = _exported(jobs, "b", "same.mp4", t + minutes(1));

    RTF_ASSERT(jobs.download_began("a") == first.string());
    char c = 0;
    ifstream(first, ios::binary).get(c);
    RTF_ASSERT(c == 'a');
    jobs.download_ended("a", true, t + minutes(2));
    jobs.forget_old(t + minutes(7));
    RTF_ASSERT(!fs::exists(first) && fs::exists(path));
}

void test_r_export_jobs::test_nothing_is_left_after_a_restart()
{
    const auto t = steady_clock::now();
    fs::path broken_off, under_way;
    {
        r_export_jobs jobs(_dir.string(), []() { return PLENTY; });
        _exported(jobs, "a", "a.mp4", t);
        _exported(jobs, "b", "b.mp4", t);
        broken_off = _downloaded(jobs, "a", false, t);
        under_way = *jobs.download_began("b");
    }   // killed: nothing is tidied up
    RTF_ASSERT(fs::exists(broken_off) && fs::exists(under_way));
    {
        r_export_jobs jobs(_dir.string(), []() { return PLENTY; });
        RTF_ASSERT(!fs::exists(broken_off) && !fs::exists(under_way));

        // And when it stops as it should.
        _exported(jobs, "c", "c.mp4", t);
        const auto file = _downloaded(jobs, "c", false, t);
        jobs.forget_all_downloaded();
        RTF_ASSERT(!fs::exists(file));
    }
}

// Several downloads that broke off can't fill the disk: also while the next export is being written.
void test_r_export_jobs::test_kept_files_go_when_the_disk_is_short()
{
    uint64_t free = PLENTY;
    r_export_jobs jobs(_dir.string(), [&]() { return free; });
    const auto t = steady_clock::now();
    map<string, fs::path> files;
    for(int i = 0; i < 4; ++i)
    {
        const auto id = string("abcd").substr((size_t)i, 1);
        _exported(jobs, id, id + ".mp4", t);
        files[id] = _downloaded(jobs, id, false, t + minutes(i));
    }
    RTF_ASSERT(jobs.download_began("b"));   // asked for again just now

    RTF_ASSERT(jobs.admit("next", "next.mp4", 9));
    jobs.set_percent("next", 10, t + minutes(5));
    RTF_ASSERT(jobs.find("a") && jobs.find("b") && jobs.find("c") && jobs.find("d"));

    // One file's worth is missing: the one that ended first goes.
    free = r_export_jobs::MIN_FREE_BYTES - 1000;
    jobs.set_percent("next", 20, t + minutes(5));
    RTF_ASSERT(!jobs.find("a") && !fs::exists(files["a"]));
    RTF_ASSERT(jobs.find("b") && jobs.find("c") && jobs.find("d"));

    // Far too little: all go, but not the one that is being sent.
    free = 0;
    jobs.set_percent("next", 30, t + minutes(5));
    RTF_ASSERT(!fs::exists(files["c"]) && !fs::exists(files["d"]));
    RTF_ASSERT(jobs.find("b") && fs::exists(files["b"]));
    RTF_ASSERT(jobs.find("next")->percent_complete == 30);
}

void test_r_export_jobs::test_how_far_and_how_many()
{
    r_export_jobs jobs(_dir.string(), []() { return PLENTY; });
    const auto now = steady_clock::now();
    RTF_ASSERT(jobs.admit("a", "a.mp4", 2));
    RTF_ASSERT(jobs.admit("b", "b.mp4", 2));
    RTF_ASSERT(!jobs.admit("c", "c.mp4", 2));
    RTF_ASSERT(!jobs.find("c"));

    jobs.set_percent("a", 40, now);
    RTF_ASSERT(jobs.find("a")->percent_complete == 40);
    jobs.set_percent("a", 100, now);     // its last piece is read, but the file isn't there yet
    RTF_ASSERT(jobs.find("a")->percent_complete == 99);
    jobs.finished("a", true, now);
    RTF_ASSERT(jobs.find("a")->percent_complete == 100 && jobs.find("a")->failed);
    RTF_ASSERT(!jobs.find("b")->failed);
    RTF_ASSERT(jobs.admit("c", "c.mp4", 2));
}
