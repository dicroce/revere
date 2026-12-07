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
    for(const auto& f : thumb_file_siblings("thumb_test.pics"))
        std::filesystem::remove(f, ec);
    for(const auto& f : thumb_file_siblings("thumb_test.best"))
        std::filesystem::remove(f, ec);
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
        RTF_ASSERT(got[i].image == _picture(i));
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

// A strip opened again (a restart, a stream started again) writes a segment of its own. A read reaching from the older
// segment into the newer has both: nanots alone gave the newer one's first block first, came to a picture past the
// end, and stopped, so all of the older segment's pictures in the span were missed.
void test_r_thumb_storage::test_a_span_across_two_openings_has_both()
{
    {
        _make();
        r_thumb_storage_file f(STRIP);
        _fill(f, 300);   // three blocks; months old, so the next opening doesn't look for them
    }
    {
        r_thumb_storage_file again(STRIP);
        _fill(again, 5, T0 + 300 * STEP + 5000);
    }
    // From the older segment's last block to just inside the newer one.
    auto across = read_thumbnails(STRIP, T0 + 250 * STEP, T0 + 302 * STEP, 0, 100000);
    RTF_ASSERT_EQUAL(across.size(), 52u);
    RTF_ASSERT_EQUAL(across.front().ts_ms, T0 + 250 * STEP);
    RTF_ASSERT_EQUAL(across.back().ts_ms, T0 + 301 * STEP + 5000);
    for(size_t i = 1; i < across.size(); ++i)
        RTF_ASSERT(across[i - 1].ts_ms < across[i].ts_ms);
    // And the nearest picture to a time near the boundary is found in either.
    r_thumbnail closest;
    RTF_ASSERT(nearest_thumbnail(STRIP, T0 + 299 * STEP + 1000, 2 * STEP, closest));
    RTF_ASSERT_EQUAL(closest.ts_ms, T0 + 299 * STEP);
}

// Two openings whose pictures overlap in time (a camera's clock set back): each segment's part of a span takes in the
// other's blocks too, but a read still gives its pictures oldest first, each once.
void test_r_thumb_storage::test_overlapping_openings_are_read_rising_with_no_repeats()
{
    {
        _make();
        r_thumb_storage_file f(STRIP);
        _fill(f, 5, T0 + 10 * STEP);   // months old: the next opening doesn't look for them
    }
    {
        r_thumb_storage_file again(STRIP);
        RTF_ASSERT_EQUAL(again.last_ts(), (int64_t)0);
        auto p = _picture(7);
        RTF_ASSERT(again.write(T0 + 11 * STEP + 1000, p.data(), p.size()));
        RTF_ASSERT(again.write(T0 + 12 * STEP, p.data(), p.size()));   // a time the first opening holds too
        RTF_ASSERT(again.write(T0 + 13 * STEP + 1000, p.data(), p.size()));
    }
    auto all = read_thumbnails(STRIP, 0, T0 + 100 * STEP, 0, 100000);
    RTF_ASSERT(!all.empty());
    for(size_t i = 1; i < all.size(); ++i)
        RTF_ASSERT(all[i - 1].ts_ms < all[i].ts_ms);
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
    // The size: a day of pictures at one every 20 s and 8 KB each is 34 blocks of 1 MiB (about 34 MB); at least a day's,
    // at most 30 days'.
    RTF_ASSERT_EQUAL(thumb_blocks_for_days(1.0), 34u);
    RTF_ASSERT_EQUAL(thumb_blocks_for_days(30.0), 1013u);
    RTF_ASSERT_EQUAL(thumb_blocks_for_days(0.1), 34u);
    RTF_ASSERT_EQUAL(thumb_blocks_for_days(0.0), 34u);
    RTF_ASSERT_EQUAL(thumb_blocks_for_days(-3.0), 34u);
    RTF_ASSERT_EQUAL(thumb_blocks_for_days(30.0), thumb_blocks_for_days(400.0));
    RTF_ASSERT_EQUAL(thumb_blocks_for_days(30.1), 1013u);
    RTF_ASSERT(thumb_blocks_for_days(29.0) < 1013u);
    RTF_ASSERT_EQUAL(thumb_file_bytes(30), (uint64_t)65536 + 30ull * 1024 * 1024);
    RTF_ASSERT_EQUAL(THUMB_MAX_DAYS, (int64_t)30);
    // What a strip for a recording's days takes of the disk: its blocks and nanots' header. The dialogs add it to the
    // recording file's size.
    RTF_ASSERT_EQUAL(thumb_bytes_for_days(1.0), thumb_file_bytes(34));
    RTF_ASSERT_EQUAL(thumb_bytes_for_days(7.0), thumb_file_bytes(thumb_blocks_for_days(7.0)));
    RTF_ASSERT_EQUAL(thumb_bytes_for_days(0.0), thumb_file_bytes(34));
    RTF_ASSERT_EQUAL(thumb_bytes_for_days(90.0), thumb_file_bytes(1013));
    RTF_ASSERT_EQUAL(thumb_bytes_on_disk("no_such_camera.thumbs"), (uint64_t)0);

    // Allocated whole, and the same size however much is written.
    _make(3);
    const auto size = std::filesystem::file_size(STRIP);
    RTF_ASSERT_EQUAL((uint64_t)size, thumb_file_bytes(3));
    // On disk it is the strip and what nanots keeps beside it.
    RTF_ASSERT(thumb_bytes_on_disk(STRIP) >= thumb_file_bytes(3));
    {
        uint64_t beside = 0;
        for(const auto& f : thumb_file_siblings(STRIP))
            if(std::filesystem::exists(f))
                beside += (uint64_t)std::filesystem::file_size(f);
        RTF_ASSERT_EQUAL(thumb_bytes_on_disk(STRIP), beside);
    }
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

// A JPEG as far as its header goes: the start, an APP0 segment and a frame header of w x h, then filler.
static vector<uint8_t> _jpeg(uint16_t w, uint16_t h, size_t filler = 40)
{
    vector<uint8_t> j = {0xff, 0xd8, 0xff, 0xe0, 0x00, 0x04, 0x4a, 0x46,
                         0xff, 0xc0, 0x00, 0x11, 0x08, (uint8_t)(h >> 8), (uint8_t)h, (uint8_t)(w >> 8), (uint8_t)w, 0x03};
    j.resize(j.size() + filler, 0x55);
    return j;
}

static const char* EVENTS = "thumb_test.pics";

void test_r_thumb_storage::test_several_pictures_pack_into_one_body_and_back()
{
    vector<r_thumbnail> pictures;
    for(int i = 0; i < 3; ++i)
        pictures.push_back(r_thumbnail{T0 + i * STEP, _picture(i, 100 + i)});
    pictures[1].kind = thumb_event;
    pictures[1].classes = "person,car";
    pictures[1].event_start_ms = T0 - 5000;
    pictures[1].source_width = 2560;
    pictures[1].source_height = 1440;
    pictures[2].kind = thumb_motion;
    auto body = pack_thumbnails(pictures);
    // The first record: the time, the length of what is known of it and that, then the image's length and the image.
    uint64_t ts = 0;
    for(int i = 0; i < 8; ++i)
        ts = (ts << 8) | body[i];
    RTF_ASSERT_EQUAL((int64_t)ts, T0);
    const string about = thumbnail_about(pictures[0]);
    RTF_ASSERT_EQUAL(about, string("{\"why\":\"coverage\"}"));
    RTF_ASSERT(body[8] == 0 && body[9] == about.size());
    RTF_ASSERT_EQUAL(string((const char*)&body[10], about.size()), about);
    const size_t at = 10 + about.size();
    RTF_ASSERT(body[at] == 0 && body[at + 1] == 0 && body[at + 2] == 0 && body[at + 3] == 100);
    RTF_ASSERT(body[at + 4] == 0xff && body[at + 5] == 0xd8);

    auto back = unpack_thumbnails(body.data(), body.size());
    RTF_ASSERT_EQUAL(back.size(), 3u);
    for(int i = 0; i < 3; ++i)
    {
        RTF_ASSERT_EQUAL(back[i].ts_ms, pictures[i].ts_ms);
        RTF_ASSERT(back[i].image == pictures[i].image);
        RTF_ASSERT(back[i].kind == pictures[i].kind);
    }
    RTF_ASSERT_EQUAL(back[1].classes, string("person,car"));
    RTF_ASSERT_EQUAL(back[1].event_start_ms, T0 - 5000);
    RTF_ASSERT_EQUAL((int)back[1].source_width, 2560);
    RTF_ASSERT_EQUAL((int)back[1].source_height, 1440);
    RTF_ASSERT(back[0].classes.empty() && back[0].event_start_ms == 0 && back[0].source_width == 0);

    // None is an empty body; a body cut short gives the whole records before the cut.
    RTF_ASSERT(pack_thumbnails({}).empty());
    RTF_ASSERT(unpack_thumbnails(body.data(), 0).empty());
    RTF_ASSERT_EQUAL(unpack_thumbnails(body.data(), body.size() - 1).size(), 2u);
    RTF_ASSERT_EQUAL(unpack_thumbnails(body.data(), at + 4 + 100 + 5).size(), 1u);
    RTF_ASSERT_EQUAL(unpack_thumbnails(body.data(), at + 2).size(), 0u);
}

void test_r_thumb_storage::test_a_picture_is_kept_with_why_and_what_it_came_from()
{
    r_thumbnail p;
    p.ts_ms = T0;
    p.image = _picture(7, 300);
    p.kind = thumb_event;
    p.source_width = 3840;
    p.source_height = 2160;
    p.event_start_ms = T0 - 1234;
    p.classes = "person";
    auto record = thumb_record_pack(p);
    RTF_ASSERT(record[0] != 0xff);
    r_thumbnail back;
    RTF_ASSERT(thumb_record_unpack(record.data(), record.size(), T0, back));
    RTF_ASSERT(back.image == p.image);
    RTF_ASSERT(back.kind == thumb_event);
    RTF_ASSERT_EQUAL((int)back.source_width, 3840);
    RTF_ASSERT_EQUAL((int)back.source_height, 2160);
    RTF_ASSERT_EQUAL(back.event_start_ms, T0 - 1234);
    RTF_ASSERT_EQUAL(back.classes, string("person"));
    RTF_ASSERT_EQUAL(back.ts_ms, T0);

    // A bare image is a coverage picture with nothing more known of it.
    r_thumbnail bare;
    RTF_ASSERT(thumb_record_unpack(p.image.data(), p.image.size(), T0 + 1, bare));
    RTF_ASSERT(bare.image == p.image && bare.kind == thumb_coverage && bare.classes.empty() && bare.ts_ms == T0 + 1);

    // Neither, or one cut inside its header or with no image after it, is not a picture.
    const uint8_t junk[] = {0x00, 0x01, 0x02, 0x03};
    RTF_ASSERT(!thumb_record_unpack(junk, sizeof(junk), T0, back));
    RTF_ASSERT(!thumb_record_unpack(record.data(), 10, T0, back));
    RTF_ASSERT(!thumb_record_unpack(record.data(), record.size() - p.image.size(), T0, back));
    RTF_ASSERT(!thumb_record_unpack(nullptr, 0, T0, back));
    // Classes that say they are longer than the header is.
    auto lying = record;
    lying[2 + 13] = 200;
    RTF_ASSERT(!thumb_record_unpack(lying.data(), lying.size(), T0, back));
    // Very long classes are cut, and the record still reads.
    p.classes = string(400, 'x');
    record = thumb_record_pack(p);
    RTF_ASSERT(thumb_record_unpack(record.data(), record.size(), T0, back));
    RTF_ASSERT_EQUAL(back.classes.size(), 200u);
    RTF_ASSERT(back.image == p.image);

    // Through a file: what is written with a picture is read back with it.
    _make();
    {
        r_thumb_storage_file f(STRIP);
        p.classes = "dog,person";
        p.kind = thumb_event;
        RTF_ASSERT(f.write(p));
        auto plain = _picture(1);
        RTF_ASSERT(f.write(T0 + STEP, plain.data(), plain.size()));
        RTF_ASSERT(!f.write(p));   // not newer
        r_thumbnail empty;
        empty.ts_ms = T0 + 5 * STEP;
        RTF_ASSERT(!f.write(empty));
    }
    auto read = read_thumbnails(STRIP, T0, T0 + 10 * STEP);
    RTF_ASSERT_EQUAL(read.size(), 2u);
    RTF_ASSERT(read[0].kind == thumb_event && read[0].classes == "dog,person" && read[0].source_width == 3840);
    RTF_ASSERT(read[0].image == p.image);
    RTF_ASSERT(read[1].kind == thumb_coverage && read[1].classes.empty() && read[1].image == _picture(1));
    RTF_ASSERT_EQUAL(string(thumb_kind_name(thumb_coverage)), string("coverage"));
    RTF_ASSERT_EQUAL(string(thumb_kind_name(thumb_motion)), string("motion"));
    RTF_ASSERT_EQUAL(string(thumb_kind_name(thumb_event)), string("event"));
}

// A WebP as far as its header goes, of each of its three kinds, then filler.
static vector<uint8_t> _webp(const char* kind, uint16_t w, uint16_t h, size_t filler = 40)
{
    vector<uint8_t> v = {'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'E', 'B', 'P'};
    v.insert(v.end(), kind, kind + 4);
    v.insert(v.end(), {0, 0, 0, 0});   // the chunk's length: not read
    const string k(kind, 4);
    if(k == "VP8 ")
        v.insert(v.end(), {0x10, 0x02, 0x00, 0x9D, 0x01, 0x2A, (uint8_t)w, (uint8_t)(w >> 8), (uint8_t)h, (uint8_t)(h >> 8)});
    else if(k == "VP8L")
    {
        const uint32_t bits = (uint32_t)(w - 1) | ((uint32_t)(h - 1) << 14);
        v.insert(v.end(), {0x2F, (uint8_t)bits, (uint8_t)(bits >> 8), (uint8_t)(bits >> 16), (uint8_t)(bits >> 24)});
    }
    else
    {
        const uint32_t cw = w - 1, ch = h - 1;
        v.insert(v.end(), {0x10, 0, 0, 0, (uint8_t)cw, (uint8_t)(cw >> 8), (uint8_t)(cw >> 16), (uint8_t)ch, (uint8_t)(ch >> 8), (uint8_t)(ch >> 16)});
    }
    v.resize(v.size() + filler, 0x55);
    return v;
}

void test_r_thumb_storage::test_a_webps_size_is_read_from_its_header()
{
    uint16_t w = 0, h = 0;
    for(const char* kind : {"VP8 ", "VP8L", "VP8X"})
    {
        auto p = _webp(kind, 640, 360);
        RTF_ASSERT(picture_format(p.data(), p.size()) == picture_webp);
        RTF_ASSERT(webp_picture_size(p.data(), p.size(), w, h));
        RTF_ASSERT(w == 640 && h == 360);
        p = _webp(kind, 320, 180);
        RTF_ASSERT(picture_size(p.data(), p.size(), w, h));
        RTF_ASSERT(w == 320 && h == 180);
        // Cut inside its header.
        RTF_ASSERT(!webp_picture_size(p.data(), 29, w, h));
        RTF_ASSERT(!webp_picture_size(p.data(), 11, w, h));
    }
    // A lossy one's two scale bits are not part of its size.
    auto scaled = _webp("VP8 ", 640, 360);
    scaled[27] |= 0xC0;
    scaled[29] |= 0x40;
    RTF_ASSERT(webp_picture_size(scaled.data(), scaled.size(), w, h));
    RTF_ASSERT(w == 640 && h == 360);
    // A lossy one without its start code, a lossless one without its signature, a chunk of another kind, no size.
    auto bad = _webp("VP8 ", 640, 360);
    bad[24] = 0x00;
    RTF_ASSERT(!webp_picture_size(bad.data(), bad.size(), w, h));
    bad = _webp("VP8L", 640, 360);
    bad[20] = 0x2E;
    RTF_ASSERT(!webp_picture_size(bad.data(), bad.size(), w, h));
    bad = _webp("ALPH", 640, 360);
    RTF_ASSERT(!webp_picture_size(bad.data(), bad.size(), w, h));
    bad = _webp("VP8 ", 0, 360);
    RTF_ASSERT(!webp_picture_size(bad.data(), bad.size(), w, h));
    // Not a WebP: a RIFF of another kind, a JPEG, nothing.
    auto wav = _webp("VP8 ", 640, 360);
    wav[8] = 'W'; wav[9] = 'A'; wav[10] = 'V'; wav[11] = 'E';
    RTF_ASSERT(picture_format(wav.data(), wav.size()) == picture_unknown);
    RTF_ASSERT(!webp_picture_size(wav.data(), wav.size(), w, h) && !picture_size(wav.data(), wav.size(), w, h));
    auto j = _jpeg(640, 360);
    RTF_ASSERT(!webp_picture_size(j.data(), j.size(), w, h));
    RTF_ASSERT(picture_format(j.data(), j.size()) == picture_jpeg);
    RTF_ASSERT(picture_size(j.data(), j.size(), w, h));
    RTF_ASSERT(w == 640 && h == 360);
    RTF_ASSERT(picture_format(nullptr, 0) == picture_unknown && !picture_size(nullptr, 0, w, h));
    RTF_ASSERT(string(picture_mime(picture_webp)) == "image/webp" && string(picture_mime(picture_jpeg)) == "image/jpeg");
    RTF_ASSERT(string(picture_mime(picture_unknown)) == "application/octet-stream");

    // Kept bare (no header before it), either is a coverage picture; what is known of one gives its size.
    r_thumbnail bare;
    const auto p = _webp("VP8 ", 320, 180);
    RTF_ASSERT(thumb_record_unpack(p.data(), p.size(), T0, bare));
    RTF_ASSERT(bare.image == p && bare.kind == thumb_coverage);
    RTF_ASSERT_EQUAL(thumbnail_about(bare), string("{\"h\":180,\"w\":320,\"why\":\"coverage\"}"));
}

void test_r_thumb_storage::test_a_jpegs_size_is_read_from_its_header()
{
    uint16_t w = 0, h = 0;
    auto j = _jpeg(640, 360);
    RTF_ASSERT(jpeg_picture_size(j.data(), j.size(), w, h));
    RTF_ASSERT_EQUAL((int)w, 640);
    RTF_ASSERT_EQUAL((int)h, 360);
    j = _jpeg(320, 180);
    RTF_ASSERT(jpeg_picture_size(j.data(), j.size(), w, h));
    RTF_ASSERT(w == 320 && h == 180);
    // A progressive JPEG's frame header counts too; a table segment that looks a little like one does not.
    j[9] = 0xc2;
    RTF_ASSERT(jpeg_picture_size(j.data(), j.size(), w, h));
    j[9] = 0xc4;
    RTF_ASSERT(!jpeg_picture_size(j.data(), j.size(), w, h));
    // Not a JPEG, one cut before its frame header, one with none before its data, and nothing.
    auto p = _picture(3, 50);
    RTF_ASSERT(!jpeg_picture_size(p.data(), p.size(), w, h));
    j = _jpeg(640, 360);
    RTF_ASSERT(!jpeg_picture_size(j.data(), 12, w, h));
    j[9] = 0xda;
    RTF_ASSERT(!jpeg_picture_size(j.data(), j.size(), w, h));
    RTF_ASSERT(!jpeg_picture_size(nullptr, 0, w, h));
    const uint8_t png[] = {0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a};
    RTF_ASSERT(!jpeg_picture_size(png, sizeof(png), w, h));
}

void test_r_thumb_storage::test_what_is_known_of_a_picture_is_said_as_json()
{
    r_thumbnail p;
    p.ts_ms = T0;
    p.image = _jpeg(320, 180);
    RTF_ASSERT_EQUAL(thumbnail_about(p), string("{\"h\":180,\"w\":320,\"why\":\"coverage\"}"));
    p.source_width = 2560;
    p.source_height = 1440;
    RTF_ASSERT_EQUAL(thumbnail_about(p), string("{\"h\":180,\"source_h\":1440,\"source_w\":2560,\"w\":320,\"why\":\"coverage\"}"));
    // A coverage picture has no event and no classes, whatever its fields hold.
    p.classes = "person";
    p.event_start_ms = T0;
    RTF_ASSERT(thumbnail_about(p).find("classes") == string::npos);
    RTF_ASSERT(thumbnail_about(p).find("event_start") == string::npos);

    r_thumbnail e;
    e.ts_ms = T0;
    e.image = _jpeg(640, 360);
    e.kind = thumb_event;
    e.classes = "person,car";
    e.event_start_ms = 1790000000123LL;
    RTF_ASSERT_EQUAL(thumbnail_about(e), string("{\"classes\":[\"person\",\"car\"],\"event_start\":1790000000123,\"h\":360,\"w\":640,\"why\":\"event\"}"));
    e.kind = thumb_motion;
    e.classes.clear();
    e.event_start_ms = 0;
    RTF_ASSERT_EQUAL(thumbnail_about(e), string("{\"h\":360,\"w\":640,\"why\":\"motion\"}"));
}

void test_r_thumb_storage::test_the_nearest_picture_to_a_time_is_found()
{
    _make();
    {
        r_thumb_storage_file f(STRIP);
        for(int i = 0; i < 5; ++i)
        {
            r_thumbnail p;
            p.ts_ms = T0 + i * 10000;
            p.image = _picture(i, 500);
            p.kind = thumb_motion;
            RTF_ASSERT(f.write(p));
        }
    }
    r_thumbnail got;
    RTF_ASSERT(nearest_thumbnail(STRIP, T0 + 10000, 2000, got));
    RTF_ASSERT_EQUAL(got.ts_ms, T0 + 10000);
    RTF_ASSERT(got.image == _picture(1, 500) && got.kind == thumb_motion);
    // A little before and a little after.
    RTF_ASSERT(nearest_thumbnail(STRIP, T0 + 21500, 2000, got));
    RTF_ASSERT_EQUAL(got.ts_ms, T0 + 20000);
    RTF_ASSERT(nearest_thumbnail(STRIP, T0 + 28500, 2000, got));
    RTF_ASSERT_EQUAL(got.ts_ms, T0 + 30000);
    // Exactly as far as allowed counts; one more ms does not.
    RTF_ASSERT(nearest_thumbnail(STRIP, T0 + 12000, 2000, got));
    RTF_ASSERT_EQUAL(got.ts_ms, T0 + 10000);
    RTF_ASSERT(!nearest_thumbnail(STRIP, T0 + 12001, 2000, got));
    RTF_ASSERT(!nearest_thumbnail(STRIP, T0 + 15000, 2000, got));
    // Of two as near, the earlier.
    RTF_ASSERT(nearest_thumbnail(STRIP, T0 + 5000, 5000, got));
    RTF_ASSERT_EQUAL(got.ts_ms, T0);
    // The nearer of two inside the window, whichever side it is on.
    RTF_ASSERT(nearest_thumbnail(STRIP, T0 + 6000, 9000, got));
    RTF_ASSERT_EQUAL(got.ts_ms, T0 + 10000);
    RTF_ASSERT(nearest_thumbnail(STRIP, T0 + 4000, 9000, got));
    RTF_ASSERT_EQUAL(got.ts_ms, T0);
    // Before the first, after the last, and no file.
    RTF_ASSERT(!nearest_thumbnail(STRIP, T0 - 60000, 2000, got));
    RTF_ASSERT(!nearest_thumbnail(STRIP, T0 + 600000, 2000, got));
    RTF_ASSERT(!nearest_thumbnail("no_such.pics", T0, 2000, got));
    RTF_ASSERT(!nearest_thumbnail(STRIP, T0, -1, got));
}

void test_r_thumb_storage::test_event_pictures_have_a_file_of_their_own_sized_by_days_and_rate()
{
    RTF_ASSERT_EQUAL(event_pictures_file_path("/video/front_door.nts"), string("/video/front_door.pics"));
    RTF_ASSERT_EQUAL(event_pictures_file_path("front_door"), string("front_door.pics"));
    RTF_ASSERT_EQUAL(event_pictures_file_path("/video.d/front_door"), string("/video.d/front_door.pics"));

    // As many days as the recording keeps, between one and fourteen.
    RTF_ASSERT(event_picture_days(0.2) == 1.0);
    RTF_ASSERT(event_picture_days(0.0) == 1.0);
    RTF_ASSERT(event_picture_days(7.0) == 7.0);
    RTF_ASSERT(event_picture_days(14.0) == 14.0);
    RTF_ASSERT(event_picture_days(30.0) == 14.0);

    // 2,000 pictures a day at 25 KiB: 48.8 MiB a day.
    RTF_ASSERT_EQUAL(event_picture_blocks_for_days(1.0), 49u);
    RTF_ASSERT_EQUAL(event_picture_blocks_for_days(7.0), 342u);
    RTF_ASSERT_EQUAL(event_picture_blocks_for_days(14.0), 684u);
    RTF_ASSERT_EQUAL(event_picture_blocks_for_days(60.0), 684u);
    // The rate is held between 250 and 4,000 a day.
    RTF_ASSERT_EQUAL(event_picture_blocks_for_days(14.0, 4000), 1368u);
    RTF_ASSERT_EQUAL(event_picture_blocks_for_days(14.0, 9000), 1368u);
    RTF_ASSERT_EQUAL(event_picture_blocks_for_days(14.0, 250), 86u);
    RTF_ASSERT_EQUAL(event_picture_blocks_for_days(14.0, 10), 86u);
    // And read back from a file's blocks.
    RTF_ASSERT_EQUAL(event_pictures_per_day(684, 14.0), 2001u);
    RTF_ASSERT_EQUAL(event_pictures_per_day(49, 1.0), 2007u);
    RTF_ASSERT_EQUAL(event_pictures_per_day(684, 30.0), 2001u);
}

void test_r_thumb_storage::test_a_cameras_picture_files_are_counted_together()
{
    // What the dialogs add to a recording's size: the strip, and with motion detection the event pictures too.
    RTF_ASSERT_EQUAL(camera_pictures_bytes_for_days(7.0, false), thumb_bytes_for_days(7.0));
    RTF_ASSERT_EQUAL(camera_pictures_bytes_for_days(7.0, true),
                     thumb_bytes_for_days(7.0) + thumb_file_bytes(event_picture_blocks_for_days(7.0)));
    // Past fourteen days only the strip grows; past thirty neither does.
    RTF_ASSERT_EQUAL(camera_pictures_bytes_for_days(30.0, true) - camera_pictures_bytes_for_days(14.0, true),
                     thumb_bytes_for_days(30.0) - thumb_bytes_for_days(14.0));
    RTF_ASSERT_EQUAL(camera_pictures_bytes_for_days(90.0, true), camera_pictures_bytes_for_days(30.0, true));

    // The strip, the event pictures and the events' best frames, each with what nanots keeps beside it.
    RTF_ASSERT_EQUAL(best_frames_file_path("/video/front_door.nts"), string("/video/front_door.best"));
    RTF_ASSERT_EQUAL(best_frames_file_path("front_door"), string("front_door.best"));
    auto files = camera_picture_files("thumb_test.nts");
    RTF_ASSERT_EQUAL(files.size(), 12u);
    RTF_ASSERT_EQUAL(files[0], string(STRIP));
    RTF_ASSERT_EQUAL(files[4], string(EVENTS));
    RTF_ASSERT_EQUAL(files[7], string(EVENTS) + ".db-wal");
    RTF_ASSERT_EQUAL(files[8], string("thumb_test.best"));
    RTF_ASSERT_EQUAL(files[11], string("thumb_test.best.db-wal"));

    RTF_ASSERT_EQUAL(camera_pictures_bytes_on_disk("thumb_test.nts"), 0u);
    _make(4);
    const auto strip_only = camera_pictures_bytes_on_disk("thumb_test.nts");
    RTF_ASSERT_EQUAL(strip_only, thumb_bytes_on_disk(STRIP));
    RTF_ASSERT(strip_only >= thumb_file_bytes(4));
    r_thumb_storage_file::allocate(EVENTS, 3);
    RTF_ASSERT_EQUAL(camera_pictures_bytes_on_disk("thumb_test.nts"), strip_only + thumb_bytes_on_disk(EVENTS));
    RTF_ASSERT(thumb_bytes_on_disk(EVENTS) >= thumb_file_bytes(3));
    // The best frames' file is counted when it is there: a JPEG far bigger than a strip's picture is kept and read back.
    r_thumb_storage_file::allocate("thumb_test.best", 2);
    RTF_ASSERT_EQUAL(camera_pictures_bytes_on_disk("thumb_test.nts"), strip_only + thumb_bytes_on_disk(EVENTS) + thumb_bytes_on_disk("thumb_test.best"));
    {
        r_thumbnail big;
        big.ts_ms = T0;
        big.kind = thumb_event;
        big.classes = "person";
        big.source_width = 2560;
        big.source_height = 1440;
        big.image.assign(400 * 1024, 7);
        big.image[0] = 0xff;
        big.image[1] = 0xd8;
        r_thumb_storage_file best("thumb_test.best");
        RTF_ASSERT(best.write(big));
    }
    r_thumbnail got;
    RTF_ASSERT(nearest_thumbnail("thumb_test.best", T0 + 300, 500, got));
    RTF_ASSERT_EQUAL(got.ts_ms, T0);
    RTF_ASSERT_EQUAL(got.image.size(), (size_t)(400 * 1024));
    RTF_ASSERT_EQUAL(got.classes, string("person"));
    RTF_ASSERT(!nearest_thumbnail("thumb_test.best", T0 + 501, 500, got));
    RTF_ASSERT(thumb_remove_files("thumb_test.best"));
    RTF_ASSERT(thumb_remove_files(EVENTS));
}

// A strip's size is read back from its file (to see whether it is still the right one), and its files are deleted as
// one: the strip, its catalog and the catalog's journals.
void test_r_thumb_storage::test_a_strips_blocks_are_read_back_and_its_files_removed()
{
    RTF_ASSERT_EQUAL(thumb_blocks_of_file(STRIP), 0u);
    RTF_ASSERT(thumb_remove_files(STRIP));   // nothing there: nothing to do
    r_thumb_storage_file::allocate(STRIP, thumb_blocks_for_days(2.0));
    RTF_ASSERT_EQUAL(thumb_blocks_of_file(STRIP), thumb_blocks_for_days(2.0));
    RTF_ASSERT_EQUAL(thumb_blocks_of_file(STRIP), 68u);   // 2 days x 4320 pictures x 8 KB, in 1 MiB blocks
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

// A strip cut short as it was made (power lost) is shorter than its header. It is read as empty and refused for
// writing without nanots mapping it (on Windows a failed mapping keeps the file's handles), so it can be deleted.
void test_r_thumb_storage::test_a_strip_shorter_than_its_header_is_never_opened()
{
    const vector<uint8_t> junk(4096, 0x5a);
    r_fs::write_file(junk.data(), junk.size(), STRIP);
    RTF_ASSERT_THROWS(r_thumb_storage_file f(STRIP), r_utils::r_exception);
    RTF_ASSERT_EQUAL(thumb_oldest_ts(STRIP), (int64_t)0);
    RTF_ASSERT(read_thumbnails(STRIP, 0, T0 * 2, 0, 100).empty());
    r_thumbnail t;
    RTF_ASSERT(!nearest_thumbnail(STRIP, T0, 60000, t));
    RTF_ASSERT(thumb_remove_files(STRIP));
    RTF_ASSERT(!r_fs::file_exists(STRIP));
}
