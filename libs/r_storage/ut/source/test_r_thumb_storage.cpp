#include "test_r_thumb_storage.h"
#include "r_storage/r_thumb_storage_file.h"
#include "r_utils/r_file.h"
#include <filesystem>

using namespace std;
using namespace r_utils;
using namespace r_storage;

REGISTER_TEST_FIXTURE(test_r_thumb_storage);

static const char* STRIP = "thumb_test.thumbs";
static const int64_t T0 = 1790000000000LL;   // a time in ms, as the recorder stamps frames
static const int64_t STEP = THUMB_INTERVAL_S * 1000;

static void _whack()
{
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
    {
        r_thumb_storage_file f(STRIP);
        _fill(f, 5);
    }
    r_thumb_storage_file again(STRIP);
    RTF_ASSERT_EQUAL(again.last_ts(), T0 + 4 * STEP);
    auto p = _picture(9);
    // A picture from before the recorder stopped isn't written a second time.
    RTF_ASSERT(!again.write(T0 + 4 * STEP, p.data(), p.size()));
    RTF_ASSERT(again.write(T0 + 5 * STEP, p.data(), p.size()));
    RTF_ASSERT_EQUAL(read_thumbnails(STRIP, 0, T0 + 100 * STEP).size(), 6u);
}

void test_r_thumb_storage::test_no_strip_reads_as_nothing()
{
    RTF_ASSERT(read_thumbnails("no_such_camera.thumbs", 0, T0).empty());
    // Made, with nothing in it yet.
    r_thumb_storage_file::create(STRIP);
    RTF_ASSERT(r_fs::file_exists(STRIP));
    RTF_ASSERT(read_thumbnails(STRIP, 0, T0).empty());
    // Making it again leaves it be.
    r_thumb_storage_file::create(STRIP);
    RTF_ASSERT(read_thumbnails(STRIP, 0, T0).empty());
}

// A recorder that is upgraded doesn't lose disk to every camera at once: the strip starts at its header and grows with
// what is written, up to its cap.
void test_r_thumb_storage::test_it_takes_no_space_ahead_and_is_bounded()
{
    r_thumb_storage_file::create(STRIP);
    auto empty_size = std::filesystem::file_size(STRIP);
    RTF_ASSERT(empty_size < THUMB_BLOCK_SIZE);
    {
        r_thumb_storage_file f(STRIP);
        _fill(f, 300);   // about 2.7 MB of pictures
    }
    auto used = std::filesystem::file_size(STRIP);
    RTF_ASSERT(used > empty_size);
    RTF_ASSERT(used < 16u * THUMB_BLOCK_SIZE);
    // The cap: 60 days at a picture every 20 s and 12 KB each, in 1 MiB blocks; a day is 51 blocks.
    RTF_ASSERT_EQUAL(thumb_max_blocks(1), 51u);
    RTF_ASSERT_EQUAL(thumb_max_blocks(), 3038u);
    RTF_ASSERT_EQUAL(thumb_max_blocks(0), thumb_max_blocks(1));
    RTF_ASSERT_EQUAL(THUMB_MAX_DAYS, (int64_t)60);
}

// The recording wrote over its oldest video: the pictures from before what is left are freed, a block at a time.
void test_r_thumb_storage::test_pictures_older_than_the_recording_are_freed()
{
    {
        r_thumb_storage_file f(STRIP);
        _fill(f, 600);   // about 5 blocks
    }
    RTF_ASSERT_EQUAL(read_thumbnails(STRIP, 0, T0 + 1000 * STEP, 0, 100000).size(), 600u);
    const int64_t oldest_video = T0 + 400 * STEP;
    r_thumb_storage_file::free_before(STRIP, oldest_video);
    auto left = read_thumbnails(STRIP, 0, T0 + 1000 * STEP, 0, 100000);
    // Whole blocks only: everything from the recording's oldest frame on is still there, and most of what was older is gone.
    RTF_ASSERT(left.size() < 400u);
    RTF_ASSERT(left.size() >= 200u);
    RTF_ASSERT(left.front().ts_ms <= oldest_video);
    RTF_ASSERT_EQUAL(read_thumbnails(STRIP, oldest_video, T0 + 1000 * STEP, 0, 100000).size(), 200u);
    // Nothing to free, or no strip: no harm.
    r_thumb_storage_file::free_before(STRIP, 0);
    r_thumb_storage_file::free_before("no_such_camera.thumbs", oldest_video);
    // And it goes on taking pictures.
    r_thumb_storage_file f(STRIP);
    auto p = _picture(3);
    RTF_ASSERT(f.write(T0 + 600 * STEP, p.data(), p.size()));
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
