#include <fstream>
#include "test_r_thumb_storage.h"
#include "r_storage/r_thumb_storage_file.h"
#include "r_utils/r_file.h"
#include <chrono>
#include <filesystem>

using namespace std;
using namespace r_utils;
using namespace r_storage;

REGISTER_TEST_FIXTURE(test_r_thumb_storage);

static const char* STRIP = "thumb_test.thumbs";
static const int64_t T0 = 1790000000000LL;   // a time in ms, as the recorder stamps frames
static const int64_t STEP = THUMB_INTERVAL_S * 1000;

// A strip of 64 blocks: room for the tests' pictures without wrapping.
static void _make(uint32_t blocks = 64)
{
    r_thumb_storage_file::allocate(STRIP, blocks);
}

static void _whack()
{
    std::error_code ec;
    std::filesystem::remove_all(std::string(STRIP) + ".db", ec);   // a test puts a directory there
    for(const auto& f : thumb_file_siblings(std::string(STRIP) + ".new"))
        std::filesystem::remove(f, ec);
    for(const auto& f : thumb_file_siblings(STRIP))
        if(r_fs::file_exists(f))
            r_fs::remove_file(f);
}

void test_r_thumb_storage::setup() { _whack(); }
void test_r_thumb_storage::teardown() { _whack(); }

// A picture of n bytes whose bytes say which one it is.
static vector<uint8_t> _picture(int which, size_t n = 9000)
{
    vector<uint8_t> p(n, (uint8_t)which);
    p[0] = 0xff;
    p[1] = 0xd8;
    return p;
}

static void _fill(r_thumb_storage_file& f, int count, int64_t from = T0, size_t bytes = 9000)
{
    for(int i = 0; i < count; ++i)
    {
        auto p = _picture(i, bytes);
        RTF_ASSERT(f.write(from + i * STEP, p.data(), p.size()));
    }
}

void test_r_thumb_storage::test_the_strip_sits_beside_the_recording()
{
    RTF_ASSERT_EQUAL(thumb_file_path("/video/front_door.nts"), string("/video/front_door.thumbs"));
    RTF_ASSERT_EQUAL(thumb_file_path("front_door"), string("front_door.thumbs"));
    // A dot in a directory's name is not the file's extension.
    RTF_ASSERT_EQUAL(thumb_file_path("/data.d/front_door"), string("/data.d/front_door.thumbs"));
    // What goes with it when a camera's files are deleted, moved or counted: the strip, its catalog and the journals.
    auto all = thumb_file_siblings("/video/front_door.thumbs");
    RTF_ASSERT_EQUAL(all.size(), 4u);
    RTF_ASSERT_EQUAL(all[0], string("/video/front_door.thumbs"));
    RTF_ASSERT_EQUAL(all[1], string("/video/front_door.thumbs.db"));
    RTF_ASSERT_EQUAL(all[2], string("/video/front_door.thumbs.db-shm"));
    RTF_ASSERT_EQUAL(all[3], string("/video/front_door.thumbs.db-wal"));
    RTF_ASSERT_EQUAL(THUMB_INTERVAL_S, (int64_t)20);
    RTF_ASSERT_EQUAL((int)THUMB_WIDTH, 320);
}

void test_r_thumb_storage::test_pictures_written_are_read_back_in_order()
{
    {
        _make();
        r_thumb_storage_file f(STRIP);
        _fill(f, 50);
        RTF_ASSERT_EQUAL(f.last_ts(), T0 + 49 * STEP);
    }
    auto got = read_thumbnails(STRIP, T0, T0 + 49 * STEP);
    RTF_ASSERT_EQUAL(got.size(), 50u);
    for(int i = 0; i < 50; ++i)
    {
        RTF_ASSERT_EQUAL(got[i].ts_ms, T0 + i * STEP);
        RTF_ASSERT(got[i].jpeg == _picture(i));
    }
}

void test_r_thumb_storage::test_a_read_is_a_span_thinned_and_capped()
{
    {
        _make();
        r_thumb_storage_file f(STRIP);
        _fill(f, 90);   // 30 minutes
    }
    // A span: both ends count, nothing outside it.
    auto span = read_thumbnails(STRIP, T0 + 10 * STEP, T0 + 19 * STEP);
    RTF_ASSERT_EQUAL(span.size(), 10u);
    RTF_ASSERT_EQUAL(span.front().ts_ms, T0 + 10 * STEP);
    RTF_ASSERT_EQUAL(span.back().ts_ms, T0 + 19 * STEP);
    // A span that starts and ends between pictures.
    RTF_ASSERT_EQUAL(read_thumbnails(STRIP, T0 + 10 * STEP + 1, T0 + 12 * STEP - 1).size(), 1u);
    // At most one a minute: every third.
    auto thinned = read_thumbnails(STRIP, T0, T0 + 89 * STEP, 60000);
    RTF_ASSERT_EQUAL(thinned.size(), 30u);
    for(size_t i = 1; i < thinned.size(); ++i)
        RTF_ASSERT(thinned[i].ts_ms - thinned[i - 1].ts_ms >= 60000);
    RTF_ASSERT_EQUAL(thinned.front().ts_ms, T0);
    // Capped, oldest first.
    auto capped = read_thumbnails(STRIP, T0, T0 + 89 * STEP, 0, 7);
    RTF_ASSERT_EQUAL(capped.size(), 7u);
    RTF_ASSERT_EQUAL(capped.back().ts_ms, T0 + 6 * STEP);
    // A span turned round, or no room for any: nothing.
    RTF_ASSERT(read_thumbnails(STRIP, T0 + 5 * STEP, T0).empty());
    RTF_ASSERT(read_thumbnails(STRIP, T0, T0 + 89 * STEP, 0, 0).empty());
    RTF_ASSERT(read_thumbnails(STRIP, T0 + 1000 * STEP, T0 + 2000 * STEP).empty());
}

void test_r_thumb_storage::test_only_newer_pictures_are_kept()
{
    _make();
    r_thumb_storage_file f(STRIP);
    auto p = _picture(1);
    RTF_ASSERT(f.write(T0, p.data(), p.size()));
    // The same key frame offered again, or an older one: not kept.
    RTF_ASSERT(!f.write(T0, p.data(), p.size()));
    RTF_ASSERT(!f.write(T0 - 1, p.data(), p.size()));
    // Nothing, or more than a block takes: not kept.
    RTF_ASSERT(!f.write(T0 + STEP, p.data(), 0));
    RTF_ASSERT(!f.write(T0 + STEP, nullptr, 10));
    vector<uint8_t> huge(THUMB_BLOCK_SIZE);
    RTF_ASSERT(!f.write(T0 + STEP, huge.data(), huge.size()));
    RTF_ASSERT(f.write(T0 + STEP, p.data(), p.size()));
    RTF_ASSERT_EQUAL(f.last_ts(), T0 + STEP);
    RTF_ASSERT_EQUAL(read_thumbnails(STRIP, 0, T0 + 10 * STEP).size(), 2u);
}

void test_r_thumb_storage::test_a_strip_opened_again_goes_on_after_its_newest()
{
    // Pictures of the last few minutes, as a recorder that restarts has them.
    const int64_t now = chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
    const int64_t recent = now - 5 * STEP;
    {
        _make();
        r_thumb_storage_file f(STRIP);
        _fill(f, 5, recent);
    }
    r_thumb_storage_file again(STRIP);
    RTF_ASSERT_EQUAL(again.last_ts(), recent + 4 * STEP);
    auto p = _picture(9);
    // A picture from before the recorder stopped isn't written a second time.
    RTF_ASSERT(!again.write(recent + 4 * STEP, p.data(), p.size()));
    RTF_ASSERT(again.write(recent + 5 * STEP, p.data(), p.size()));
    RTF_ASSERT_EQUAL(read_thumbnails(STRIP, 0, now + 100 * STEP).size(), 6u);
}

// An old strip isn't read through to find its newest picture when it is opened: only its last few minutes are looked
// at. The recorder's pictures are always newer than what a strip holds, and they go in after it.
void test_r_thumb_storage::test_an_old_strip_is_not_read_through_when_opened()
{
    {
        _make();
        r_thumb_storage_file f(STRIP);
        _fill(f, 5);   // months old
    }
    RTF_ASSERT(THUMB_OPEN_LOOKBACK_MS < 60 * 60 * 1000);
    r_thumb_storage_file again(STRIP);
    RTF_ASSERT_EQUAL(again.last_ts(), (int64_t)0);
    const int64_t now = chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
    auto p = _picture(9);
    RTF_ASSERT(again.write(now, p.data(), p.size()));
    RTF_ASSERT_EQUAL(again.last_ts(), now);
    auto all = read_thumbnails(STRIP, 0, now + STEP);
    RTF_ASSERT_EQUAL(all.size(), 6u);
    RTF_ASSERT_EQUAL(all.front().ts_ms, T0);
    RTF_ASSERT_EQUAL(all.back().ts_ms, now);
}

void test_r_thumb_storage::test_no_strip_reads_as_nothing()
{
    RTF_ASSERT(read_thumbnails("no_such_camera.thumbs", 0, T0).empty());
    // A strip is only opened once it has been allocated.
    RTF_ASSERT_THROWS(r_thumb_storage_file("no_such_camera.thumbs"), std::exception);
    RTF_ASSERT(!r_fs::file_exists("no_such_camera.thumbs"));
    // Allocated, with nothing in it yet.
    _make();
    RTF_ASSERT(r_fs::file_exists(STRIP));
    RTF_ASSERT(read_thumbnails(STRIP, 0, T0).empty());
}

// A strip is made whole, at the size of its camera's days of recording, and is never bigger: it can't fill the disk.
void test_r_thumb_storage::test_it_is_a_fixed_size_and_writes_over_its_oldest()
{
    // The size: a day of pictures at one every 20 s and 10 KB each is 43 blocks of 1 MiB (about 43 MB); at least a day's,
    // at most 60 days'.
    RTF_ASSERT_EQUAL(thumb_blocks_for_days(1.0), 43u);
    RTF_ASSERT_EQUAL(thumb_blocks_for_days(30.0), 1266u);
    RTF_ASSERT_EQUAL(thumb_blocks_for_days(0.1), 43u);
    RTF_ASSERT_EQUAL(thumb_blocks_for_days(0.0), 43u);
    RTF_ASSERT_EQUAL(thumb_blocks_for_days(-3.0), 43u);
    RTF_ASSERT_EQUAL(thumb_blocks_for_days(60.0), thumb_blocks_for_days(400.0));
    RTF_ASSERT_EQUAL(thumb_blocks_for_days(60.0), 2532u);
    RTF_ASSERT_EQUAL(thumb_file_bytes(43), (uint64_t)65536 + 43ull * 1024 * 1024);
    RTF_ASSERT_EQUAL(THUMB_MAX_DAYS, (int64_t)60);

    // Allocated whole, and the same size however much is written.
    _make(3);
    const auto size = std::filesystem::file_size(STRIP);
    RTF_ASSERT_EQUAL((uint64_t)size, thumb_file_bytes(3));
    // Allocating again leaves it as it is.
    r_thumb_storage_file::allocate(STRIP, 9);
    RTF_ASSERT_EQUAL((uint64_t)std::filesystem::file_size(STRIP), thumb_file_bytes(3));
    {
        r_thumb_storage_file f(STRIP);
        _fill(f, 600);   // about 5 MB into 3 MiB
    }
    RTF_ASSERT_EQUAL((uint64_t)std::filesystem::file_size(STRIP), (uint64_t)size);
    // The newest pictures are there and the oldest were written over.
    auto left = read_thumbnails(STRIP, 0, T0 + 1000 * STEP, 0, 100000);
    RTF_ASSERT(left.size() < 600u && left.size() >= 100u);
    RTF_ASSERT_EQUAL(left.back().ts_ms, T0 + 599 * STEP);
    RTF_ASSERT(left.front().ts_ms > T0);
}

// A read that has its fill stops there, however long the span: it walks the span a step at a time.
void test_r_thumb_storage::test_a_capped_read_of_a_long_span_gives_the_oldest_and_stops()
{
    {
        _make();
        r_thumb_storage_file f(STRIP);
        _fill(f, 1500, T0, 2000);   // over 8 hours of pictures: several steps
    }
    RTF_ASSERT(1500 * STEP > 3 * THUMB_READ_STEP_MS);
    auto capped = read_thumbnails(STRIP, T0, T0 + 1500 * STEP, 0, 600);
    RTF_ASSERT_EQUAL(capped.size(), 600u);
    RTF_ASSERT_EQUAL(capped.front().ts_ms, T0);
    RTF_ASSERT_EQUAL(capped.back().ts_ms, T0 + 599 * STEP);
    // The whole span, across the steps' edges: every picture once, in order.
    auto all = read_thumbnails(STRIP, T0, T0 + 1500 * STEP, 0, 100000);
    RTF_ASSERT_EQUAL(all.size(), 1500u);
    for(size_t i = 1; i < all.size(); ++i)
        RTF_ASSERT_EQUAL(all[i].ts_ms - all[i - 1].ts_ms, STEP);
    // Thinned across the steps too: one every ten minutes.
    auto thinned = read_thumbnails(STRIP, T0, T0 + 1500 * STEP, 600000, 100000);
    RTF_ASSERT_EQUAL(thinned.size(), 50u);
    for(size_t i = 1; i < thinned.size(); ++i)
        RTF_ASSERT_EQUAL(thinned[i].ts_ms - thinned[i - 1].ts_ms, (int64_t)600000);
}

// Where a strip's pictures begin: a recording has video from before its strip was kept, and a reader needs to know
// from when the strip can be asked.
void test_r_thumb_storage::test_a_strip_says_where_its_pictures_begin()
{
    RTF_ASSERT_EQUAL(thumb_oldest_ts("no_such_camera.thumbs"), (int64_t)0);
    _make();
    RTF_ASSERT_EQUAL(thumb_oldest_ts(STRIP), (int64_t)0);
    {
        r_thumb_storage_file f(STRIP);
        _fill(f, 300);
    }
    RTF_ASSERT_EQUAL(thumb_oldest_ts(STRIP), T0);
}

void test_r_thumb_storage::test_several_pictures_pack_into_one_body_and_back()
{
    vector<r_thumbnail> pictures;
    for(int i = 0; i < 3; ++i)
        pictures.push_back(r_thumbnail{T0 + i * STEP, _picture(i, 100 + i)});
    auto body = pack_thumbnails(pictures);
    RTF_ASSERT_EQUAL(body.size(), (size_t)(3 * 12 + 100 + 101 + 102));
    // The first record's header: the time, then the length, big-endian.
    uint64_t ts = 0;
    for(int i = 0; i < 8; ++i)
        ts = (ts << 8) | body[i];
    RTF_ASSERT_EQUAL((int64_t)ts, T0);
    RTF_ASSERT(body[8] == 0 && body[9] == 0 && body[10] == 0 && body[11] == 100);
    auto back = unpack_thumbnails(body.data(), body.size());
    RTF_ASSERT_EQUAL(back.size(), 3u);
    for(int i = 0; i < 3; ++i)
    {
        RTF_ASSERT_EQUAL(back[i].ts_ms, pictures[i].ts_ms);
        RTF_ASSERT(back[i].jpeg == pictures[i].jpeg);
    }
    // None is an empty body; a body cut short gives the whole records before the cut.
    RTF_ASSERT(pack_thumbnails({}).empty());
    RTF_ASSERT(unpack_thumbnails(body.data(), 0).empty());
    RTF_ASSERT_EQUAL(unpack_thumbnails(body.data(), body.size() - 1).size(), 2u);
    RTF_ASSERT_EQUAL(unpack_thumbnails(body.data(), 12 + 100 + 5).size(), 1u);
}

// A strip's size is read back from its file (to see whether it is still the right one), and its files are deleted as
// one: the strip, its catalog and the catalog's journals.
void test_r_thumb_storage::test_a_strips_blocks_are_read_back_and_its_files_removed()
{
    RTF_ASSERT_EQUAL(thumb_blocks_of_file(STRIP), 0u);
    RTF_ASSERT(thumb_remove_files(STRIP));   // nothing there: nothing to do
    r_thumb_storage_file::allocate(STRIP, thumb_blocks_for_days(2.0));
    RTF_ASSERT_EQUAL(thumb_blocks_of_file(STRIP), thumb_blocks_for_days(2.0));
    RTF_ASSERT_EQUAL(thumb_blocks_of_file(STRIP), 85u);   // 2 days x 4320 pictures x 10 KB, in 1 MiB blocks
    {
        r_thumb_storage_file f(STRIP);
        _fill(f, 3);
    }
    size_t there = 0;
    for(const auto& f : thumb_file_siblings(STRIP))
        there += r_fs::file_exists(f) ? 1 : 0;
    RTF_ASSERT(there >= 2u);
    RTF_ASSERT(thumb_remove_files(STRIP));
    for(const auto& f : thumb_file_siblings(STRIP))
        RTF_ASSERT(!r_fs::file_exists(f));
    RTF_ASSERT_EQUAL(thumb_blocks_of_file(STRIP), 0u);
}

// A strip made under another name takes its own with its catalog, and reads as before. Nothing of the other name is
// left, and nothing older under the new name is kept.
void test_r_thumb_storage::test_a_strips_files_are_renamed_together()
{
    const string other = string(STRIP) + ".new";
    thumb_remove_files(other);
    RTF_ASSERT(!thumb_rename_files(other, STRIP));   // nothing there to rename
    r_thumb_storage_file::allocate(other, 8);
    {
        r_thumb_storage_file f(other);
        _fill(f, 5);
    }
    // An older, bigger strip already has the name, and its catalog left a journal the new one has none of.
    r_thumb_storage_file::allocate(STRIP, 16);
    const string journal = string(STRIP) + ".db-wal";
    RTF_ASSERT(!r_fs::file_exists(other + ".db-wal"));
    {
        std::ofstream stale(journal, std::ios::binary);
        stale << "an older catalog's journal";
    }
    RTF_ASSERT(r_fs::file_exists(journal));
    RTF_ASSERT(thumb_rename_files(other, STRIP));
    RTF_ASSERT(!r_fs::file_exists(journal));
    for(const auto& f : thumb_file_siblings(other))
        RTF_ASSERT(!r_fs::file_exists(f));
    RTF_ASSERT_EQUAL(thumb_blocks_of_file(STRIP), 8u);
    RTF_ASSERT_EQUAL(read_thumbnails(STRIP, 0, T0 * 2).size(), 5u);
    {
        r_thumb_storage_file f(STRIP);
        RTF_ASSERT(f.write(T0 + 100 * STEP, (const uint8_t*)"abc", 3));
    }
    RTF_ASSERT_EQUAL(read_thumbnails(STRIP, 0, T0 * 2).size(), 6u);
}

// The catalog takes the new name before the strip does, and the renaming stops at the first file that can't be renamed:
// a strip never has the new name with someone else's catalog beside it.
void test_r_thumb_storage::test_a_strip_takes_its_name_last()
{
    const string other = string(STRIP) + ".new";
    thumb_remove_files(other);
    r_thumb_storage_file::allocate(other, 8);
    // The catalog's new name is taken by something that can't be renamed over: a directory with a file in it.
    const string in_the_way = string(STRIP) + ".db";
    std::filesystem::create_directory(in_the_way);
    {
        std::ofstream f(in_the_way + "/x");
        f << "x";
    }
    RTF_ASSERT(!thumb_rename_files(other, STRIP));
    RTF_ASSERT(!r_fs::file_exists(STRIP));
    RTF_ASSERT(r_fs::file_exists(other));
    std::filesystem::remove_all(in_the_way);
    // Out of the way: the same call finishes the job.
    RTF_ASSERT(thumb_rename_files(other, STRIP));
    RTF_ASSERT_EQUAL(thumb_blocks_of_file(STRIP), 8u);
    {
        r_thumb_storage_file f(STRIP);
        _fill(f, 2);
    }
    RTF_ASSERT_EQUAL(read_thumbnails(STRIP, 0, T0 * 2).size(), 2u);
}
