#include "test_r_event_pictures.h"
#include "r_vss/r_event_pictures.h"
#include "r_vss/r_query.h"
#include "r_storage/r_thumb_storage_file.h"
#include "r_storage/r_storage_file.h"
#include "r_disco/r_devices.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_file.h"
#include "r_utils/r_time_utils.h"
#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

using namespace std;
using namespace r_utils;
using namespace r_storage;
using namespace r_vss;

REGISTER_TEST_FIXTURE(test_r_event_pictures);

static const string REC = "event_pics_a.nts";
static const string REC_B = "event_pics_b.nts";
static const int64_t T0 = 1790000000000LL;   // a time in ms, as the recorder stamps frames
static const char* const TOP = "event_pics_top";
static const string QUERY_REC = "./event_pics_query.nts";

static void _whack()
{
    for(const auto& rec : {REC, REC_B, QUERY_REC})
        for(const auto& f : camera_picture_files(rec))
        {
            std::error_code ec;
            std::filesystem::remove(f, ec);
        }
    std::error_code ec;
    std::filesystem::remove_all(TOP, ec);
    const auto base = QUERY_REC.substr(0, QUERY_REC.find_last_of('.'));
    for(const char* ext : {".nts", ".nts.db", ".nts.db-wal", ".nts.db-shm", ".db", ".db-wal", ".db-shm"})
        std::filesystem::remove(base + ext, ec);
}

void test_r_event_pictures::setup() { _whack(); }
void test_r_event_pictures::teardown() { _whack(); }

namespace
{
// A size x size letterbox with a picture of w x h in its middle, every byte of it `value`.
vector<uint8_t> letterbox(uint16_t w, uint16_t h, uint8_t value = 0x80, uint16_t size = 640)
{
    vector<uint8_t> rgb((size_t)size * size * 3, 0);
    const int x = (size - w) / 2, y = (size - h) / 2;
    for(int row = 0; row < h; ++row)
        for(int column = 0; column < w; ++column)
            for(int c = 0; c < 3; ++c)
                rgb[((size_t)(y + row) * size + x + column) * 3 + c] = value;
    return rgb;
}

// A recorder as the keeper sees it: one camera's recording, a clock, a disk.
struct fake_recorder
{
    int64_t now {5000000};
    bool recording {true};
    double days {1.0};
    uint64_t disk_size {500ULL << 30};
    uint64_t disk_free {400ULL << 30};
    int encoded {0};
    bool encode_fails {false};
    // The newest key frame of the camera's stream: its time (0: none), and how many were made into pictures.
    int64_t key_ts {0};
    int key_pictures {0};

    r_event_picture_deps deps()
    {
        r_event_picture_deps d;
        d.record_file_path = [this](const string& camera_id) {
            if(!recording)
                return string();
            return camera_id == "cam-b" ? REC_B : REC;
        };
        d.days = [this](const string&) { return days; };
        d.source_size = [](const string&) { return std::pair<uint16_t, uint16_t>(2560, 1440); };
        // Not a real picture, but a JPEG as far as its header goes (a kept picture may be one): the size it says is the picture's, and its filler says
        // which shade the picture was.
        d.encode = [this](const uint8_t* rgb, uint16_t w, uint16_t h) {
            ++encoded;
            if(encode_fails)
                return vector<uint8_t>();
            vector<uint8_t> j = {0xff, 0xd8, 0xff, 0xc0, 0x00, 0x11, 0x08, (uint8_t)(h >> 8), (uint8_t)h, (uint8_t)(w >> 8), (uint8_t)w, 0x03};
            j.resize(1000, rgb[0]);
            return j;
        };
        // The key frame as a picture: 640 x 360, its filler the low byte of its time.
        d.key_frame_picture = [this](const string&, int64_t newer_than_ms, int64_t& ts_ms, vector<uint8_t>& image) {
            if(key_ts <= 0)
                return false;
            ts_ms = key_ts;
            // The one a picture was last made of: its time, and nothing decoded.
            if(key_ts <= newer_than_ms)
                return false;
            ++key_pictures;
            image = {0xff, 0xd8, 0xff, 0xc0, 0x00, 0x11, 0x08, 0x01, 0x68, 0x02, 0x80, 0x03};
            image.resize(1000, (uint8_t)(key_ts & 0xff));
            return true;
        };
        d.disk = [this](const string&, uint64_t& size, uint64_t& free) {
            size = disk_size;
            free = disk_free;
        };
        d.now_ms = [this]() { return now; };
        return d;
    }
};

vector<r_thumbnail> kept(const string& rec = REC)
{
    return read_thumbnails(event_pictures_file_path(rec), T0 - 3600000, T0 + 3600000);
}

// A motion event of `frames` key frames `every_ms` apart from `from`: a start, updates and an end.
void an_event(r_event_picture_keeper& k, int64_t from, int frames, int64_t every_ms, const string& camera = "cam-a")
{
    for(int i = 0; i < frames; ++i)
        k.offer(camera, from + i * every_ms, letterbox(640, 360, (uint8_t)(i + 1)), 640,
                i == 0 ? event_frame_start : (i == frames - 1 ? event_frame_end : event_frame_update));
}

const int64_t GRACE = r_event_picture_keeper::GRACE_MS;
}

void test_r_event_pictures::test_the_picture_is_found_inside_its_letterbox()
{
    uint16_t x = 9, y = 9, w = 9, h = 9;
    // A wide picture: bars above and below.
    auto wide = letterbox(640, 360);
    RTF_ASSERT(letterbox_content(wide.data(), wide.size(), 640, x, y, w, h));
    RTF_ASSERT(x == 0 && y == 140 && w == 640 && h == 360);
    // A tall one: bars left and right.
    auto tall = letterbox(480, 640);
    RTF_ASSERT(letterbox_content(tall.data(), tall.size(), 640, x, y, w, h));
    RTF_ASSERT(x == 80 && y == 0 && w == 480 && h == 640);
    // A square one fills it.
    auto square = letterbox(640, 640);
    RTF_ASSERT(letterbox_content(square.data(), square.size(), 640, x, y, w, h));
    RTF_ASSERT(x == 0 && y == 0 && w == 640 && h == 640);
    // A picture whose own top rows are black (a night sky) is still found whole: the bars are the same on both sides.
    auto night = letterbox(640, 360);
    for(size_t i = (size_t)140 * 640 * 3; i < (size_t)170 * 640 * 3; ++i)
        night[i] = 0;
    RTF_ASSERT(letterbox_content(night.data(), night.size(), 640, x, y, w, h));
    RTF_ASSERT(x == 0 && y == 140 && w == 640 && h == 360);
    // And one whose left columns are.
    auto side = letterbox(480, 640);
    for(int row = 0; row < 640; ++row)
        for(int column = 80; column < 100; ++column)
            for(int c = 0; c < 3; ++c)
                side[((size_t)row * 640 + column) * 3 + c] = 0;
    RTF_ASSERT(letterbox_content(side.data(), side.size(), 640, x, y, w, h));
    RTF_ASSERT(x == 80 && y == 0 && w == 480 && h == 640);
    // One pixel that isn't black is a picture's.
    auto dot = letterbox(640, 360);
    dot[((size_t)139 * 640 + 300) * 3 + 2] = 1;
    RTF_ASSERT(letterbox_content(dot.data(), dot.size(), 640, x, y, w, h));
    RTF_ASSERT(y == 139 && h == 362);
    // All black, a sliver, a buffer too short for its size, and nothing: no picture.
    vector<uint8_t> black((size_t)640 * 640 * 3, 0);
    RTF_ASSERT(!letterbox_content(black.data(), black.size(), 640, x, y, w, h));
    auto sliver = letterbox(640, 8);
    RTF_ASSERT(!letterbox_content(sliver.data(), sliver.size(), 640, x, y, w, h));
    RTF_ASSERT(!letterbox_content(wide.data(), wide.size() - 1, 640, x, y, w, h));
    RTF_ASSERT(!letterbox_content(nullptr, 0, 640, x, y, w, h));
    RTF_ASSERT(!letterbox_content(wide.data(), wide.size(), 0, x, y, w, h));
}

void test_r_event_pictures::test_which_waiting_frames_are_written()
{
    const int64_t thin = r_event_picture_keeper::THIN_MS;
    // The first and last of an event, a looked-at frame and one something was found in: always.
    RTF_ASSERT(r_event_picture_keeper::keeps(true, false, false, false, T0 + 1, T0));
    RTF_ASSERT(r_event_picture_keeper::keeps(false, true, false, false, T0 + 1, T0));
    RTF_ASSERT(r_event_picture_keeper::keeps(false, false, true, false, T0 + 1, T0));
    RTF_ASSERT(r_event_picture_keeper::keeps(false, false, false, true, T0 + 1, T0));
    // Another only two seconds after the last one written.
    RTF_ASSERT(!r_event_picture_keeper::keeps(false, false, false, false, T0 + 1, T0));
    RTF_ASSERT(!r_event_picture_keeper::keeps(false, false, false, false, T0 + thin - 1, T0));
    RTF_ASSERT(r_event_picture_keeper::keeps(false, false, false, false, T0 + thin, T0));
    // Nothing written yet: it is.
    RTF_ASSERT(r_event_picture_keeper::keeps(false, false, false, false, T0, 0));
}

void test_r_event_pictures::test_a_file_is_sized_again_only_when_far_off()
{
    const double MB = 1024.0 * 1024.0;
    const uint32_t start = event_picture_blocks_for_days(14.0);   // 684
    // About what it was made for (49 MB a day): left alone. With the headroom that is 854 blocks, not 1.5 times off.
    RTF_ASSERT_EQUAL(r_event_picture_keeper::right_blocks(start, 48.8 * MB, 14.0), 0u);
    // A busy camera: 120 MB a day wants 2,100 blocks, and gets the most there is for 14 days.
    RTF_ASSERT_EQUAL(r_event_picture_keeper::right_blocks(start, 120.0 * MB, 14.0), event_picture_blocks_for_days(14.0, THUMB_EVENT_PER_DAY_MAX));
    // 70 MB a day: 1,225 blocks, more than 1.5 times 684.
    RTF_ASSERT_EQUAL(r_event_picture_keeper::right_blocks(start, 70.0 * MB, 14.0), 1225u);
    // 55 MB a day: 963 blocks, not 1.5 times off.
    RTF_ASSERT_EQUAL(r_event_picture_keeper::right_blocks(start, 55.0 * MB, 14.0), 0u);
    // A quiet camera: 20 MB a day wants 350 blocks, half of what it has.
    RTF_ASSERT_EQUAL(r_event_picture_keeper::right_blocks(start, 20.0 * MB, 14.0), 350u);
    // Never under the least: almost nothing a day still keeps 250 pictures a day's room.
    RTF_ASSERT_EQUAL(r_event_picture_keeper::right_blocks(start, 0.5 * MB, 14.0), event_picture_blocks_for_days(14.0, THUMB_EVENT_PER_DAY_MIN));
    RTF_ASSERT_EQUAL(r_event_picture_keeper::right_blocks(start, 0.0, 14.0), event_picture_blocks_for_days(14.0, THUMB_EVENT_PER_DAY_MIN));
    // Already at the most, and busier still: left alone.
    RTF_ASSERT_EQUAL(r_event_picture_keeper::right_blocks(event_picture_blocks_for_days(14.0, THUMB_EVENT_PER_DAY_MAX), 500.0 * MB, 14.0), 0u);
    // A recording that keeps fewer days than the file was made for: sized for those days.
    RTF_ASSERT_EQUAL(r_event_picture_keeper::right_blocks(start, 48.0 * MB, 3.0), 180u);
    // More days than event pictures are kept for count as fourteen.
    RTF_ASSERT_EQUAL(r_event_picture_keeper::right_blocks(start, 70.0 * MB, 60.0), 1225u);
    // Days not known, no file, or a rate that isn't one: left alone.
    RTF_ASSERT_EQUAL(r_event_picture_keeper::right_blocks(start, 120.0 * MB, 0.0), 0u);
    RTF_ASSERT_EQUAL(r_event_picture_keeper::right_blocks(0, 120.0 * MB, 14.0), 0u);
    RTF_ASSERT_EQUAL(r_event_picture_keeper::right_blocks(start, -1.0, 14.0), 0u);
}

void test_r_event_pictures::test_an_events_frames_are_written_when_it_has_ended()
{
    fake_recorder rec;
    r_thumb_storage_file::allocate(event_pictures_file_path(REC), 8);
    r_event_picture_keeper k(rec.deps());

    // Nine key frames half a second apart: all wait while the event is open.
    for(int i = 0; i < 8; ++i)
        k.offer("cam-a", T0 + i * 500, letterbox(640, 360, (uint8_t)(i + 1)), 640, i == 0 ? event_frame_start : event_frame_update);
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 8u);
    RTF_ASSERT_EQUAL(rec.encoded, 8);
    RTF_ASSERT(!k.has_open("cam-a"));
    rec.now += 60000;
    RTF_ASSERT_EQUAL(k.run_once(), 0u);

    // It ends: still waiting for what was found in it.
    k.offer("cam-a", T0 + 4000, letterbox(640, 360, 9), 640, event_frame_end);
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    rec.now += GRACE - 1;
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 9u);

    // Then written: the first, one every two seconds, and the last.
    rec.now += 1;
    RTF_ASSERT_EQUAL(k.run_once(), 3u);
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 0u);
    RTF_ASSERT(k.has_open("cam-a"));
    auto pictures = kept();
    RTF_ASSERT_EQUAL(pictures.size(), 3u);
    RTF_ASSERT_EQUAL(pictures[0].ts_ms, T0);
    RTF_ASSERT_EQUAL(pictures[1].ts_ms, T0 + 2000);
    RTF_ASSERT_EQUAL(pictures[2].ts_ms, T0 + 4000);
    for(const auto& p : pictures)
    {
        RTF_ASSERT(p.kind == thumb_motion);
        RTF_ASSERT(p.classes.empty());
        RTF_ASSERT_EQUAL(p.event_start_ms, T0);
        RTF_ASSERT(p.source_width == 2560 && p.source_height == 1440);
        // The picture out of its letterbox: 640 x 360.
        uint16_t w = 0, h = 0;
        RTF_ASSERT(picture_size(p.image.data(), p.image.size(), w, h));
        RTF_ASSERT(w == 640 && h == 360);
    }
    RTF_ASSERT(pictures[0].image.back() == 1 && pictures[1].image.back() == 5 && pictures[2].image.back() == 9);

    // The next event's first frame is written however soon it comes after.
    an_event(k, T0 + 4500, 2, 500);
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 2u);
    pictures = kept();
    RTF_ASSERT_EQUAL(pictures.size(), 5u);
    RTF_ASSERT_EQUAL(pictures[3].ts_ms, T0 + 4500);
    RTF_ASSERT_EQUAL(pictures[3].event_start_ms, T0 + 4500);
    RTF_ASSERT_EQUAL(pictures[4].ts_ms, T0 + 5000);

    // A frame no picture can be made of is passed over.
    rec.encode_fails = true;
    an_event(k, T0 + 60000, 3, 1000);
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 0u);
    // And an all-black frame isn't even handed over.
    rec.encode_fails = false;
    const int before = rec.encoded;
    k.offer("cam-a", T0 + 70000, vector<uint8_t>((size_t)640 * 640 * 3, 0), 640, event_frame_update);
    k.run_once();
    RTF_ASSERT_EQUAL(rec.encoded, before);
}

void test_r_event_pictures::test_a_frame_something_was_found_in_is_an_event_picture()
{
    fake_recorder rec;
    r_thumb_storage_file::allocate(event_pictures_file_path(REC), 8);
    r_event_picture_keeper k(rec.deps());

    an_event(k, T0, 9, 500);
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    // What was found is told when the event is over, by the frame's own time: frames that thinning would pass over.
    k.found("cam-a", T0 + 500, "person");
    k.found("cam-a", T0 + 500, "car");
    k.found("cam-a", T0 + 500, "person");
    k.found("cam-a", T0 + 3000, "dog");
    // A little off a frame's time is the nearest frame's; far off is nobody's.
    k.found("cam-a", T0 + 1600, "cat");
    k.found("cam-a", T0 + 300000, "bear");
    k.found("cam-a", T0 + 1000, "");
    k.found("cam-nobody", T0, "person");
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 5u);

    // The first, the three something was found in, and the last. The rest are within two seconds of one written.
    auto pictures = kept();
    RTF_ASSERT_EQUAL(pictures.size(), 5u);
    const int64_t at[] = {0, 500, 1500, 3000, 4000};
    for(int i = 0; i < 5; ++i)
        RTF_ASSERT_EQUAL(pictures[i].ts_ms, T0 + at[i]);
    RTF_ASSERT(pictures[0].kind == thumb_motion && pictures[0].classes.empty());
    RTF_ASSERT(pictures[1].kind == thumb_event);
    RTF_ASSERT_EQUAL(pictures[1].classes, string("person,car"));
    RTF_ASSERT(pictures[2].kind == thumb_event);
    RTF_ASSERT_EQUAL(pictures[2].classes, string("cat"));
    RTF_ASSERT(pictures[3].kind == thumb_event);
    RTF_ASSERT_EQUAL(pictures[3].classes, string("dog"));
    RTF_ASSERT(pictures[4].kind == thumb_motion && pictures[4].classes.empty());
    for(const auto& p : pictures)
        RTF_ASSERT_EQUAL(p.event_start_ms, T0);
}

void test_r_event_pictures::test_looked_at_frames_are_all_kept_in_order()
{
    fake_recorder rec;
    r_thumb_storage_file::allocate(event_pictures_file_path(REC), 8);
    r_event_picture_keeper k(rec.deps());

    // The first look, then the event's start (an older frame, fetched after), then follow-ups close together.
    k.offer("cam-a", T0 + 2000, letterbox(640, 360, 2), 640, event_frame_look);
    // What was found in a frame can come before its picture is made.
    k.found("cam-a", T0 + 2000, "person");
    k.offer("cam-a", T0, letterbox(640, 360, 1), 640, event_frame_look);
    k.offer("cam-a", T0 + 2500, letterbox(640, 360, 3), 640, event_frame_look);
    k.offer("cam-a", T0 + 3000, letterbox(640, 360, 4), 640, event_frame_look);
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 4u);
    k.found("cam-a", T0 + 3000, "person");
    rec.now += GRACE - 1;
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    rec.now += 1;
    RTF_ASSERT_EQUAL(k.run_once(), 4u);

    auto pictures = kept();
    RTF_ASSERT_EQUAL(pictures.size(), 4u);
    const int64_t at[] = {0, 2000, 2500, 3000};
    for(int i = 0; i < 4; ++i)
    {
        RTF_ASSERT_EQUAL(pictures[i].ts_ms, T0 + at[i]);
        RTF_ASSERT_EQUAL(pictures[i].event_start_ms, 0);
        RTF_ASSERT(pictures[i].image.back() == i + 1);
    }
    RTF_ASSERT(pictures[0].kind == thumb_motion && pictures[2].kind == thumb_motion);
    RTF_ASSERT(pictures[1].kind == thumb_event && pictures[1].classes == "person");
    RTF_ASSERT(pictures[3].kind == thumb_event && pictures[3].classes == "person");

    // A look at a frame older than what is written can't be kept (the file only goes forward), and isn't made.
    const int before = rec.encoded;
    k.offer("cam-a", T0 + 1000, letterbox(640, 360, 9), 640, event_frame_look);
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 0u);
    RTF_ASSERT_EQUAL(rec.encoded, before + 1);
    RTF_ASSERT_EQUAL(kept().size(), 4u);

    // A look while one of Revere's own events is open is written on its own time, not held for the event.
    k.offer("cam-a", T0 + 10000, letterbox(640, 360, 1), 640, event_frame_start);
    k.offer("cam-a", T0 + 10500, letterbox(640, 360, 2), 640, event_frame_look);
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    k.run_once();
    rec.now += GRACE;
    // The start is before it and still waits, so the look does too: the file only goes forward.
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    k.offer("cam-a", T0 + 11000, letterbox(640, 360, 3), 640, event_frame_end);
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 3u);
}

void test_r_event_pictures::test_an_end_with_no_picture_and_an_event_cut_at_its_longest()
{
    fake_recorder rec;
    r_thumb_storage_file::allocate(event_pictures_file_path(REC), 8);
    r_event_picture_keeper k(rec.deps());

    // An end that comes with no picture (the camera's stream stopped): the event's newest frame is its last.
    k.offer("cam-a", T0, letterbox(640, 360, 1), 640, event_frame_start);
    k.offer("cam-a", T0 + 500, letterbox(640, 360, 2), 640, event_frame_update);
    k.offer("cam-a", T0 + 1000, letterbox(640, 360, 3), 640, event_frame_update);
    k.offer("cam-a", T0 + 1200, vector<uint8_t>(), 0, event_frame_end);
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 2u);
    auto pictures = kept();
    RTF_ASSERT_EQUAL(pictures.size(), 2u);
    RTF_ASSERT_EQUAL(pictures[0].ts_ms, T0);
    RTF_ASSERT_EQUAL(pictures[1].ts_ms, T0 + 1000);

    // An event cut at its longest ends and starts again on one frame: one picture, and the next event's frames carry
    // the new start.
    k.offer("cam-a", T0 + 10000, letterbox(640, 360, 1), 640, event_frame_start);
    k.offer("cam-a", T0 + 10500, letterbox(640, 360, 2), 640, event_frame_end);
    k.offer("cam-a", T0 + 10500, letterbox(640, 360, 2), 640, event_frame_start);
    k.offer("cam-a", T0 + 11000, letterbox(640, 360, 3), 640, event_frame_update);
    k.run_once();
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 3u);
    k.run_once();
    rec.now += GRACE;
    // The first event's two are due; the frame after still waits for its own event's end.
    RTF_ASSERT_EQUAL(k.run_once(), 2u);
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 1u);
    k.offer("cam-a", T0 + 11500, letterbox(640, 360, 4), 640, event_frame_end);
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 1u);
    pictures = kept();
    RTF_ASSERT_EQUAL(pictures.size(), 5u);
    RTF_ASSERT_EQUAL(pictures[2].ts_ms, T0 + 10000);
    RTF_ASSERT_EQUAL(pictures[3].ts_ms, T0 + 10500);
    RTF_ASSERT_EQUAL(pictures[3].event_start_ms, T0 + 10000);
    // 11000 was passed over (half a second after one written); the end is always written.
    RTF_ASSERT_EQUAL(pictures[4].ts_ms, T0 + 11500);
    RTF_ASSERT_EQUAL(pictures[4].event_start_ms, T0 + 10500);

    // An update with no start before it (the start was missed) opens an event all the same; its start isn't known.
    k.offer("cam-a", T0 + 20000, letterbox(640, 360, 1), 640, event_frame_update);
    k.offer("cam-a", T0 + 20500, letterbox(640, 360, 2), 640, event_frame_end);
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 2u);
    pictures = kept();
    RTF_ASSERT_EQUAL(pictures[5].ts_ms, T0 + 20000);
    RTF_ASSERT_EQUAL(pictures[5].event_start_ms, 0);

    // Such an update is its event's first frame and is kept as one, even half a second after a picture written (where
    // a later frame of an event is passed over).
    k.offer("cam-a", T0 + 21000, letterbox(640, 360, 3), 640, event_frame_update);
    k.offer("cam-a", T0 + 23000, letterbox(640, 360, 4), 640, event_frame_end);
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 2u);
    pictures = kept();
    RTF_ASSERT_EQUAL(pictures.size(), 9u);
    RTF_ASSERT_EQUAL(pictures[7].ts_ms, T0 + 21000);
    RTF_ASSERT_EQUAL(pictures[7].event_start_ms, 0);
    RTF_ASSERT_EQUAL(pictures[8].ts_ms, T0 + 23000);
}

void test_r_event_pictures::test_an_event_that_never_ends_is_written_all_the_same()
{
    fake_recorder rec;
    r_thumb_storage_file::allocate(event_pictures_file_path(REC), 8);
    r_event_picture_keeper k(rec.deps());

    k.offer("cam-a", T0, letterbox(640, 360, 1), 640, event_frame_start);
    k.offer("cam-a", T0 + 3000, letterbox(640, 360, 2), 640, event_frame_update);
    k.run_once();
    rec.now += r_event_picture_keeper::HOLD_MAX_MS - 1;
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    rec.now += 1;
    RTF_ASSERT_EQUAL(k.run_once(), 2u);
    RTF_ASSERT_EQUAL(kept().size(), 2u);

    // Stopping writes what waits, due or not.
    k.offer("cam-a", T0 + 60000, letterbox(640, 360, 3), 640, event_frame_update);
    k.offer("cam-a", T0 + 63000, letterbox(640, 360, 4), 640, event_frame_update);
    RTF_ASSERT_EQUAL(k.run_once(true), 2u);
    RTF_ASSERT_EQUAL(kept().size(), 4u);
}

void test_r_event_pictures::test_a_camera_with_no_file_gets_one_when_there_is_room()
{
    const auto path = event_pictures_file_path(REC);
    {
        // Its recording's days are known: a file for those days at the starting rate.
        fake_recorder rec;
        rec.days = 1.0;
        r_event_picture_keeper k(rec.deps());
        an_event(k, T0, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        RTF_ASSERT_EQUAL(k.run_once(), 2u);
        RTF_ASSERT(k.has_open("cam-a"));
        RTF_ASSERT_EQUAL(thumb_blocks_of_file(path), event_picture_blocks_for_days(1.0));
        RTF_ASSERT_EQUAL(kept().size(), 2u);
    }
    _whack();
    {
        // Not known yet: a file at once all the same, so the first event's pictures are kept, for the most days the
        // disk has room for (two here, of the fourteen it would be with room for all).
        fake_recorder rec;
        rec.days = 0.0;
        rec.disk_size = 20ULL << 30;
        rec.disk_free = (2ULL << 30) + thumb_file_bytes(event_picture_blocks_for_days(2.0));
        r_event_picture_keeper k(rec.deps());
        an_event(k, T0, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        RTF_ASSERT_EQUAL(k.run_once(), 2u);
        RTF_ASSERT(k.has_open("cam-a"));
        RTF_ASSERT_EQUAL(thumb_blocks_of_file(path), event_picture_blocks_for_days(2.0));
        RTF_ASSERT_EQUAL(kept().size(), 2u);
    }
    _whack();
    {
        // A large disk its recordings fill (allocated whole): 33 GB free of 2.8 TB is room enough, the margin being
        // 2 GiB whatever the disk's size.
        fake_recorder rec;
        rec.disk_size = 2800ULL * 1000 * 1000 * 1000;
        rec.disk_free = 33ULL * 1000 * 1000 * 1000;
        r_event_picture_keeper k(rec.deps());
        an_event(k, T0, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        RTF_ASSERT_EQUAL(k.run_once(), 2u);
        RTF_ASSERT(k.has_open("cam-a"));
    }
    _whack();
    {
        // Not known, and no room for even a day: none, as for a camera whose days are known.
        fake_recorder rec;
        rec.days = 0.0;
        rec.disk_size = 20ULL << 30;
        rec.disk_free = (2ULL << 30) + thumb_file_bytes(event_picture_blocks_for_days(1.0)) - 1;
        r_event_picture_keeper k(rec.deps());
        an_event(k, T0, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        RTF_ASSERT_EQUAL(k.run_once(), 0u);
        RTF_ASSERT(!r_fs::file_exists(path));
        RTF_ASSERT(!k.has_open("cam-a"));
        RTF_ASSERT_EQUAL(k.waiting("cam-a"), 0u);
    }
    _whack();
    {
        // No room: the disk must keep its margin (2 GiB) free after the file.
        fake_recorder rec;
        rec.disk_size = 20ULL << 30;
        rec.disk_free = (2ULL << 30) + thumb_file_bytes(event_picture_blocks_for_days(1.0)) - 1;
        r_event_picture_keeper k(rec.deps());
        an_event(k, T0, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        RTF_ASSERT_EQUAL(k.run_once(), 0u);
        RTF_ASSERT(!r_fs::file_exists(path));

        // Room now, but it is only looked at again after a day.
        rec.disk_free += 1;
        an_event(k, T0 + 10000, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        RTF_ASSERT_EQUAL(k.run_once(), 0u);
        RTF_ASSERT(!r_fs::file_exists(path));
        rec.now += r_event_picture_keeper::RECHECK_MS;
        an_event(k, T0 + 20000, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        RTF_ASSERT_EQUAL(k.run_once(), 2u);
        RTF_ASSERT(r_fs::file_exists(path));
    }
    _whack();
    {
        // A file made with the recording (a dialog's) is written into as it is, whatever its size.
        fake_recorder rec;
        rec.days = 0.0;
        rec.disk_free = 0;
        r_thumb_storage_file::allocate(path, 3);
        r_event_picture_keeper k(rec.deps());
        an_event(k, T0, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        RTF_ASSERT_EQUAL(k.run_once(), 2u);
        RTF_ASSERT_EQUAL(thumb_blocks_of_file(path), 3u);
    }
}

void test_r_event_pictures::test_a_released_or_stopped_camera_keeps_nothing()
{
    fake_recorder rec;
    r_thumb_storage_file::allocate(event_pictures_file_path(REC), 8);
    r_thumb_storage_file::allocate(event_pictures_file_path(REC_B), 8);
    r_event_picture_keeper k(rec.deps());

    an_event(k, T0, 2, 1000, "cam-a");
    an_event(k, T0, 2, 1000, "cam-b");
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 4u);
    RTF_ASSERT(k.has_open("cam-a") && k.has_open("cam-b"));

    // Released: its file is closed at once (it can be deleted), and what waited for it is gone. The other goes on.
    k.offer("cam-a", T0 + 10000, letterbox(640, 360, 1), 640, event_frame_start);
    k.offer("cam-b", T0 + 10000, letterbox(640, 360, 1), 640, event_frame_start);
    k.run_once();
    k.release("cam-a");
    RTF_ASSERT(!k.has_open("cam-a"));
    RTF_ASSERT(k.has_open("cam-b"));
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 0u);
    RTF_ASSERT_EQUAL(k.waiting("cam-b"), 1u);
    RTF_ASSERT(thumb_remove_files(event_pictures_file_path(REC)));
    k.release("cam-nobody");

    // A camera that isn't recording keeps nothing, and no file is made for it.
    rec.recording = false;
    an_event(k, T0 + 20000, 2, 1000, "cam-a");
    k.run_once();
    rec.now += GRACE;
    k.run_once();
    RTF_ASSERT(!r_fs::file_exists(event_pictures_file_path(REC)));
    RTF_ASSERT(!k.has_open("cam-a"));
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 0u);

    // Recording again: picked up afresh.
    rec.recording = true;
    an_event(k, T0 + 30000, 2, 1000, "cam-a");
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT(k.run_once() >= 2u);
    RTF_ASSERT(k.has_open("cam-a"));
    RTF_ASSERT_EQUAL(kept().size(), 2u);
}

void test_r_event_pictures::test_the_file_is_made_again_from_what_the_camera_writes()
{
    const auto path = event_pictures_file_path(REC);
    const uint32_t least = event_picture_blocks_for_days(1.0, THUMB_EVENT_PER_DAY_MIN);   // 7
    {
        // A file far bigger than a quiet camera needs: after three days of measuring it is made again, smaller.
        fake_recorder rec;
        r_thumb_storage_file::allocate(path, 40);
        r_event_picture_keeper k(rec.deps());
        an_event(k, T0, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        RTF_ASSERT_EQUAL(k.run_once(), 2u);
        RTF_ASSERT_EQUAL(thumb_blocks_of_file(path), 40u);

        // Not yet: a moment short of three days.
        rec.now += r_event_picture_keeper::MEASURE_MS - GRACE - 1;
        an_event(k, T0 + 100000, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        RTF_ASSERT_EQUAL(k.run_once(), 2u);
        RTF_ASSERT_EQUAL(thumb_blocks_of_file(path), 40u);
        RTF_ASSERT_EQUAL(kept().size(), 4u);

        // Now: it writes next to nothing a day, so the file is made again at the least there is for its days.
        an_event(k, T0 + 200000, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        RTF_ASSERT_EQUAL(k.run_once(), 2u);
        RTF_ASSERT_EQUAL(thumb_blocks_of_file(path), least);
        RTF_ASSERT(k.has_open("cam-a"));
        // The pictures the old file held are gone (they are decoded when asked for); new ones are kept.
        RTF_ASSERT_EQUAL(kept().size(), 0u);
        an_event(k, T0 + 300000, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        RTF_ASSERT_EQUAL(k.run_once(), 2u);
        RTF_ASSERT_EQUAL(kept().size(), 2u);
        // And it measures afresh: no second remake at once.
        RTF_ASSERT_EQUAL(thumb_blocks_of_file(path), least);
    }
    _whack();
    {
        // The recording's days aren't known: left as it is.
        fake_recorder rec;
        rec.days = 0.0;
        r_thumb_storage_file::allocate(path, 40);
        r_event_picture_keeper k(rec.deps());
        an_event(k, T0, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        k.run_once();
        rec.now += r_event_picture_keeper::MEASURE_MS;
        an_event(k, T0 + 100000, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        RTF_ASSERT_EQUAL(k.run_once(), 2u);
        RTF_ASSERT_EQUAL(thumb_blocks_of_file(path), 40u);
        RTF_ASSERT_EQUAL(kept().size(), 4u);
    }
    _whack();
    {
        // A file smaller than the least for its days, and no room for a bigger one: left as it is, pictures and all.
        fake_recorder rec;
        rec.days = 14.0;
        r_thumb_storage_file::allocate(path, 2);
        rec.disk_size = 20ULL << 30;
        rec.disk_free = 1ULL << 30;
        r_event_picture_keeper k(rec.deps());
        an_event(k, T0, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        k.run_once();
        rec.now += r_event_picture_keeper::MEASURE_MS;
        an_event(k, T0 + 100000, 2, 1000);
        k.run_once();
        rec.now += GRACE;
        RTF_ASSERT_EQUAL(k.run_once(), 2u);
        RTF_ASSERT_EQUAL(thumb_blocks_of_file(path), 2u);
        RTF_ASSERT_EQUAL(kept().size(), 4u);
    }
}

void test_r_event_pictures::test_frames_past_what_can_wait_are_dropped_but_an_end_still_ends()
{
    fake_recorder rec;
    r_thumb_storage_file::allocate(event_pictures_file_path(REC), 8);
    r_event_picture_keeper k(rec.deps());

    // More handed over than the keeper takes before its thread gets to them: the rest are dropped.
    const int over = 5;
    k.offer("cam-a", T0, letterbox(640, 360, 1), 640, event_frame_start);
    for(int i = 1; i < (int)r_event_picture_keeper::QUEUE_MAX + over; ++i)
        k.offer("cam-a", T0 + i * 3000, letterbox(640, 360, 2), 640, event_frame_update);
    RTF_ASSERT_EQUAL(k.dropped(), (size_t)over);
    // The end is dropped as a picture, but still ends the event.
    k.offer("cam-a", T0 + 1000000, letterbox(640, 360, 3), 640, event_frame_end);
    RTF_ASSERT_EQUAL(k.dropped(), (size_t)over + 1);
    k.run_once();
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), r_event_picture_keeper::QUEUE_MAX);
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), r_event_picture_keeper::QUEUE_MAX);

    // A camera with more waiting than it may have: the oldest are written before their event ends.
    k.offer("cam-a", T0 + 2000000, letterbox(640, 360, 1), 640, event_frame_start);
    k.run_once();
    size_t offered = 1;
    while(offered < r_event_picture_keeper::WAITING_MAX + 10)
    {
        for(size_t i = 0; i < 50; ++i, ++offered)
            k.offer("cam-a", T0 + 2000000 + (int64_t)offered * 3000, letterbox(640, 360, 2), 640, event_frame_update);
        k.run_once();
    }
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), r_event_picture_keeper::WAITING_MAX);
    RTF_ASSERT_EQUAL(kept().size(), 0u + r_event_picture_keeper::QUEUE_MAX + (offered - r_event_picture_keeper::WAITING_MAX));
}

// A camera that reports its own motion and classes, with nothing here looking at its video: its newest key frame is
// made into a picture on purpose at the start of its motion, at each thing it reports, and at the end.
void test_r_event_pictures::test_a_camera_nothing_looks_at_has_pictures_made_on_purpose()
{
    fake_recorder rec;
    r_thumb_storage_file::allocate(event_pictures_file_path(REC), 8);
    r_event_picture_keeper k(rec.deps());

    // Its motion starts at T0: the newest key frame is from 0.8 s before.
    rec.key_ts = T0 - 800;
    k.take("cam-a", T0, event_frame_start);
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 1u);
    RTF_ASSERT_EQUAL(rec.key_pictures, 1);
    RTF_ASSERT_EQUAL(rec.encoded, 0);
    // It reports a person, and from the same key frame a vehicle: one picture, with both.
    rec.key_ts = T0 + 1200;
    k.take("cam-a", T0 + 2000, event_frame_update, "person");
    k.take("cam-a", T0 + 2500, event_frame_update, "vehicle");
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 2u);
    // Decoded once for the two.
    RTF_ASSERT_EQUAL(rec.key_pictures, 2);
    // Its motion ends.
    rec.key_ts = T0 + 9200;
    k.take("cam-a", T0 + 10000, event_frame_end);
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 3u);
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 3u);

    auto pictures = kept();
    RTF_ASSERT_EQUAL(pictures.size(), 3u);
    // Each has its key frame's time: the frame a picture asked for at the event's moment would be decoded from.
    RTF_ASSERT_EQUAL(pictures[0].ts_ms, T0 - 800);
    RTF_ASSERT_EQUAL(pictures[1].ts_ms, T0 + 1200);
    RTF_ASSERT_EQUAL(pictures[2].ts_ms, T0 + 9200);
    RTF_ASSERT(pictures[0].kind == thumb_motion && pictures[0].classes.empty());
    RTF_ASSERT(pictures[1].kind == thumb_event);
    RTF_ASSERT_EQUAL(pictures[1].classes, string("person,vehicle"));
    RTF_ASSERT(pictures[2].kind == thumb_motion && pictures[2].classes.empty());
    for(const auto& p : pictures)
    {
        // The event started when the camera said, not at the key frame before it.
        RTF_ASSERT_EQUAL(p.event_start_ms, T0);
        RTF_ASSERT(p.source_width == 2560 && p.source_height == 1440);
        RTF_ASSERT(p.image.back() == (uint8_t)(p.ts_ms & 0xff));
    }

    // A short event, over before the next key frame: its start and its end are one picture.
    rec.key_ts = T0 + 20000;
    k.take("cam-a", T0 + 20500, event_frame_start);
    k.take("cam-a", T0 + 21000, event_frame_end);
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 1u);
    pictures = kept();
    RTF_ASSERT_EQUAL(pictures.size(), 4u);
    RTF_ASSERT_EQUAL(pictures[3].ts_ms, T0 + 20000);
    RTF_ASSERT_EQUAL(pictures[3].event_start_ms, T0 + 20500);

    // The same key frame still (a camera that sends one rarely): nothing decoded or kept again, and the event still ends.
    RTF_ASSERT_EQUAL(rec.key_pictures, 4);
    k.take("cam-a", T0 + 30000, event_frame_start);
    k.take("cam-a", T0 + 31000, event_frame_update, "animal");
    k.take("cam-a", T0 + 32000, event_frame_end);
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 0u);
    RTF_ASSERT_EQUAL(rec.key_pictures, 4);

    // No key frame to be had: no picture, and the event still ends.
    rec.key_ts = 0;
    k.take("cam-a", T0 + 40000, event_frame_start);
    k.take("cam-a", T0 + 41000, event_frame_end);
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    RTF_ASSERT_EQUAL(k.waiting("cam-a"), 0u);
    // And the next event is its own: its start is its first picture's.
    rec.key_ts = T0 + 50000;
    k.take("cam-a", T0 + 50400, event_frame_start);
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    rec.key_ts = T0 + 52000;
    k.take("cam-a", T0 + 52400, event_frame_end);
    k.run_once();
    rec.now += GRACE;
    RTF_ASSERT_EQUAL(k.run_once(), 2u);
    pictures = kept();
    RTF_ASSERT_EQUAL(pictures.size(), 6u);
    RTF_ASSERT_EQUAL(pictures[4].ts_ms, T0 + 50000);
    RTF_ASSERT_EQUAL(pictures[4].event_start_ms, T0 + 50400);
    RTF_ASSERT_EQUAL(pictures[5].ts_ms, T0 + 52000);
    RTF_ASSERT_EQUAL(pictures[5].event_start_ms, T0 + 50400);

    // A look is never taken this way, and a keeper told of no key frames takes nothing.
    const int before = rec.key_pictures;
    k.take("cam-a", T0 + 60000, event_frame_look);
    RTF_ASSERT_EQUAL(k.run_once(), 0u);
    RTF_ASSERT_EQUAL(rec.key_pictures, before);
    auto bare = rec.deps();
    bare.key_frame_picture = nullptr;
    r_event_picture_keeper none(bare);
    none.take("cam-b", T0, event_frame_start);
    RTF_ASSERT_EQUAL(none.run_once(), 0u);
    RTF_ASSERT_EQUAL(none.waiting("cam-b"), 0u);
}

void test_r_event_pictures::test_a_kept_picture_answers_a_box_it_fills()
{
    // A 640 x 360 picture of a 2560 x 1440 frame: any box it fills, never one that wants more.
    RTF_ASSERT(kept_picture_fits(640, 360, 2560, 1440, 640, 360));
    RTF_ASSERT(kept_picture_fits(640, 360, 2560, 1440, 640, 480));   // /jpg's own default box
    RTF_ASSERT(kept_picture_fits(640, 360, 2560, 1440, 240, 135));
    RTF_ASSERT(kept_picture_fits(640, 360, 2560, 1440, 120, 68));
    RTF_ASSERT(kept_picture_fits(640, 360, 2560, 1440, 1920, 360));
    RTF_ASSERT(!kept_picture_fits(640, 360, 2560, 1440, 641, 361));
    RTF_ASSERT(!kept_picture_fits(640, 360, 2560, 1440, 1024, 576));
    RTF_ASSERT(!kept_picture_fits(640, 360, 2560, 1440, 1600, 1600));
    RTF_ASSERT(!kept_picture_fits(640, 360, 2560, 1440, 1920, 1080));
    // What it was made from isn't known: the same.
    RTF_ASSERT(kept_picture_fits(640, 360, 0, 0, 640, 360));
    RTF_ASSERT(!kept_picture_fits(640, 360, 0, 0, 1920, 1080));
    // A picture as big as its source (a camera's small stream) is all any box can have.
    RTF_ASSERT(kept_picture_fits(640, 360, 640, 360, 1920, 1080));
    RTF_ASSERT(kept_picture_fits(640, 360, 640, 361, 1600, 1600));
    RTF_ASSERT(!kept_picture_fits(640, 360, 704, 480, 1920, 1080));
    // Nothing to measure.
    RTF_ASSERT(!kept_picture_fits(0, 0, 2560, 1440, 640, 360));
    RTF_ASSERT(!kept_picture_fits(640, 360, 2560, 1440, 0, 360));
    RTF_ASSERT(!kept_picture_fits(640, 360, 2560, 1440, 640, 0));
}

void test_r_event_pictures::test_a_kept_picture_is_made_over_for_a_smaller_box()
{
    // A real picture: a gradient, 640 x 360.
    vector<uint8_t> rgb((size_t)640 * 360 * 3);
    for(int row = 0; row < 360; ++row)
        for(int column = 0; column < 640; ++column)
        {
            rgb[((size_t)row * 640 + column) * 3] = (uint8_t)(column / 3);
            rgb[((size_t)row * 640 + column) * 3 + 1] = (uint8_t)(row / 2);
            rgb[((size_t)row * 640 + column) * 3 + 2] = 90;
        }
    const auto webp = rgb_to_webp(rgb.data(), 640, 360);
    uint16_t w = 0, h = 0;
    RTF_ASSERT(picture_format(webp.data(), webp.size()) == picture_webp);
    RTF_ASSERT(picture_size(webp.data(), webp.size(), w, h));
    RTF_ASSERT(w == 640 && h == 360);
    RTF_ASSERT(rgb_to_webp(nullptr, 640, 360).empty());
    RTF_ASSERT(rgb_to_webp(rgb.data(), 0, 360).empty());
    RTF_ASSERT(rgb_to_webp(rgb.data(), 1, 360).empty());
    // The quality asked for is the one a picture is made at: a busy picture is smaller at a lower one, and the
    // encoder's own quality (75) lies between 30 and 90. The effort changes how it is made, not what it is.
    vector<uint8_t> busy((size_t)640 * 360 * 3 / 2);
    uint32_t seed = 12345;
    for(size_t i = 0; i < busy.size(); ++i)
    {
        seed = seed * 1664525u + 1013904223u;
        // A slope with noise on it, so there is something for a lower quality to leave out.
        busy[i] = (uint8_t)(((i % 640) / 4) + ((seed >> 24) & 0x3f));
    }
    const auto fine = yuv420_to_webp(busy.data(), busy.size(), 640, 360, 90, 2);
    const auto coarse = yuv420_to_webp(busy.data(), busy.size(), 640, 360, 30, 2);
    const auto own = yuv420_to_webp(busy.data(), busy.size(), 640, 360, -1, 2);
    RTF_ASSERT(!fine.empty() && !coarse.empty() && !own.empty());
    RTF_ASSERT(coarse.size() < own.size());
    RTF_ASSERT(own.size() < fine.size());
    RTF_ASSERT(coarse.size() * 5 < fine.size() * 4);
    for(int effort = 0; effort <= 6; effort += 3)
    {
        const auto made = yuv420_to_webp(busy.data(), busy.size(), 640, 360, 70, effort);
        RTF_ASSERT(picture_format(made.data(), made.size()) == picture_webp);
        RTF_ASSERT(picture_size(made.data(), made.size(), w, h));
        RTF_ASSERT(w == 640 && h == 360);
    }
    // An odd width or height loses its last column or row: the encoder takes even sizes.
    const vector<uint8_t> odd((size_t)641 * 361 * 3, 90);
    const auto evened = rgb_to_webp(odd.data(), 641, 361);
    RTF_ASSERT(picture_size(evened.data(), evened.size(), w, h));
    RTF_ASSERT(w == 640 && h == 360);

    // The size it is, as a WebP: itself, byte for byte.
    RTF_ASSERT(kept_picture_as(webp, 640, 360, true) == webp);
    RTF_ASSERT(kept_picture_as(webp, 640, 480, true) == webp);
    // As a JPEG: decoded and encoded again, at its own size.
    const auto jpeg = kept_picture_as(webp, 640, 360, false);
    RTF_ASSERT(picture_format(jpeg.data(), jpeg.size()) == picture_jpeg);
    RTF_ASSERT(picture_size(jpeg.data(), jpeg.size(), w, h));
    RTF_ASSERT(w == 640 && h == 360);
    // Smaller: scaled down inside the box, as a decoded key frame's snapshot is.
    auto little = kept_picture_as(webp, 240, 135, false);
    RTF_ASSERT(picture_format(little.data(), little.size()) == picture_jpeg);
    RTF_ASSERT(picture_size(little.data(), little.size(), w, h));
    RTF_ASSERT(w == 240 && h == 134);
    RTF_ASSERT(little.size() < jpeg.size());
    little = kept_picture_as(webp, 320, 320, false);
    RTF_ASSERT(picture_size(little.data(), little.size(), w, h));
    RTF_ASSERT(w == 320 && h == 180);
    auto small_webp = kept_picture_as(webp, 320, 180, true);
    RTF_ASSERT(picture_format(small_webp.data(), small_webp.size()) == picture_webp);
    RTF_ASSERT(picture_size(small_webp.data(), small_webp.size(), w, h));
    RTF_ASSERT(w == 320 && h == 180);
    RTF_ASSERT(small_webp.size() < webp.size());
    // A JPEG, as a file written before pictures were kept as WebP holds: itself as a JPEG, made over as a WebP.
    RTF_ASSERT(kept_picture_as(jpeg, 640, 360, false) == jpeg);
    auto from_jpeg = kept_picture_as(jpeg, 640, 360, true);
    RTF_ASSERT(picture_format(from_jpeg.data(), from_jpeg.size()) == picture_webp);
    RTF_ASSERT(picture_size(from_jpeg.data(), from_jpeg.size(), w, h));
    RTF_ASSERT(w == 640 && h == 360);
    little = kept_picture_as(jpeg, 240, 135, false);
    RTF_ASSERT(picture_size(little.data(), little.size(), w, h));
    RTF_ASSERT(w == 240 && h == 134);
    // What isn't a picture can't be made over.
    RTF_ASSERT(kept_picture_as(vector<uint8_t>(500, 0x41), 240, 135, false).empty());
    RTF_ASSERT(kept_picture_as(vector<uint8_t>(), 240, 135, false).empty());
    auto cut = webp;
    cut.resize(40);
    RTF_ASSERT(kept_picture_as(cut, 240, 135, false).empty());
    cut = jpeg;
    cut.resize(40);
    RTF_ASSERT(kept_picture_as(cut, 240, 135, true).empty());
}

namespace
{
// A camera in a recorder's devices, with a recording of one key frame at each end (no real video in it).
void a_camera(r_disco::r_devices& devices, int64_t first_ms, int64_t last_ms)
{
    r_storage_file::allocate(QUERY_REC, 65536, 40);
    {
        r_storage_file sf(QUERY_REC);
        r_nullable<string> vp;
        vp.set_value(string(""));
        auto wc = sf.create_write_context("h264", vp, R_STORAGE_MEDIA_TYPE_VIDEO);
        const vector<uint8_t> frame(64, 0x41);
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), true, first_ms, 0);
        sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), true, last_ms, last_ms - first_ms);
    }
    r_disco::r_camera cam;
    cam.id = "cam-q";
    cam.state = "assigned";
    cam.record_file_path.set_value(QUERY_REC);
    devices.save_camera(cam);
}

vector<uint8_t> a_real_picture(uint8_t shade)
{
    vector<uint8_t> rgb((size_t)640 * 360 * 3, shade);
    for(size_t i = 0; i < rgb.size(); i += 7)
        rgb[i] = (uint8_t)(i / 640);
    return rgb_to_webp(rgb.data(), 640, 360);
}
}

void test_r_event_pictures::test_a_snapshot_at_an_event_pictures_time_is_read_not_decoded()
{
    const int64_t now = chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
    const int64_t base = now - 3600000LL;
    const auto at = [](int64_t ms) { return r_time_utils::epoch_millis_to_tp(ms); };

    r_fs::mkdir(TOP);
    r_disco::r_devices devices(TOP);
    devices.start();
    a_camera(devices, base, base + 600000);

    const auto first = a_real_picture(40);
    const auto second = a_real_picture(200);
    {
        const auto path = event_pictures_file_path(QUERY_REC);
        r_thumb_storage_file::allocate(path, 4);
        r_thumb_storage_file f(path);
        r_thumbnail p;
        p.kind = thumb_event;
        p.classes = "person";
        p.source_width = 2560;
        p.source_height = 1440;
        p.ts_ms = base + 100000;
        p.image = first;
        RTF_ASSERT(f.write(p));
        p.ts_ms = base + 110000;
        p.image = second;
        RTF_ASSERT(f.write(p));
    }

    // At a kept picture's time, and within two seconds either side of it: the picture itself, and its own time.
    int64_t frame_ts = 0;
    RTF_ASSERT(query_get_webp(TOP, devices, "cam-q", at(base + 100000), 640, 360, &frame_ts) == first);
    RTF_ASSERT_EQUAL(frame_ts, base + 100000);
    RTF_ASSERT(query_get_webp(TOP, devices, "cam-q", at(base + 101900), 640, 480, &frame_ts) == first);
    RTF_ASSERT_EQUAL(frame_ts, base + 100000);
    RTF_ASSERT(query_get_webp(TOP, devices, "cam-q", at(base + 108100), 640, 360, &frame_ts) == second);
    RTF_ASSERT_EQUAL(frame_ts, base + 110000);
    // A smaller box, and JPEG: made from it.
    auto little = query_get_jpg(TOP, devices, "cam-q", at(base + 100000), 240, 135, &frame_ts);
    uint16_t w = 0, h = 0;
    RTF_ASSERT(picture_format(little.data(), little.size()) == picture_jpeg);
    RTF_ASSERT(picture_size(little.data(), little.size(), w, h));
    RTF_ASSERT(w == 240 && h == 134);
    RTF_ASSERT_EQUAL(frame_ts, base + 100000);
    auto jpg = query_get_jpg(TOP, devices, "cam-q", at(base + 110000), 640, 360, &frame_ts);
    RTF_ASSERT(picture_format(jpg.data(), jpg.size()) == picture_jpeg);
    RTF_ASSERT(picture_size(jpg.data(), jpg.size(), w, h));
    RTF_ASSERT(w == 640 && h == 360);
    RTF_ASSERT_EQUAL(frame_ts, base + 110000);

    // Not near one, or a box that wants more than it has: the recording's key frame is decoded as before. This
    // recording's frames are not video, so that fails here, which shows the kept picture was not used.
    RTF_ASSERT_THROWS(query_get_jpg(TOP, devices, "cam-q", at(base + 104000), 640, 360, &frame_ts), std::exception);
    RTF_ASSERT_THROWS(query_get_jpg(TOP, devices, "cam-q", at(base + 100000), 1920, 1080, &frame_ts), std::exception);
    RTF_ASSERT_THROWS(query_get_jpg(TOP, devices, "cam-q", at(base + 100000), 1600, 1600, &frame_ts), std::exception);
    RTF_ASSERT_THROWS(query_get_webp(TOP, devices, "cam-q", at(base + 104000), 640, 360, &frame_ts), std::exception);
    // A camera that isn't there is still not found.
    RTF_ASSERT_THROWS(query_get_jpg(TOP, devices, "cam-nope", at(base + 100000), 640, 360, &frame_ts), r_not_found_exception);
}

void test_r_event_pictures::test_event_pictures_are_read_as_a_span()
{
    const int64_t now = chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
    const int64_t base = now - 3600000LL;
    const auto at = [](int64_t ms) { return r_time_utils::epoch_millis_to_tp(ms); };

    r_fs::mkdir(TOP);
    r_disco::r_devices devices(TOP);
    devices.start();
    a_camera(devices, base, base + 600000);

    // No event pictures yet: none, and none said to begin anywhere. Its strip is another file.
    auto none = query_get_thumbnails(TOP, devices, "cam-q", at(base), at(now), 0, true);
    RTF_ASSERT(none.pictures.empty() && none.strip_from_ms == 0);

    {
        const auto path = event_pictures_file_path(QUERY_REC);
        r_thumb_storage_file::allocate(path, 4);
        r_thumb_storage_file f(path);
        for(int i = 0; i < 6; ++i)
        {
            r_thumbnail p;
            p.kind = i % 2 ? thumb_event : thumb_motion;
            p.classes = i % 2 ? "person" : "";
            p.event_start_ms = base + 50000;
            // The first is from before what is left of the recording.
            p.ts_ms = base - 5000 + i * 3000;
            p.image = vector<uint8_t>(800, (uint8_t)i);
            p.image[0] = 0xff;
            p.image[1] = 0xd8;
            RTF_ASSERT(f.write(p));
        }
    }
    auto all = query_get_thumbnails(TOP, devices, "cam-q", at(base - 60000), at(now), 0, true);
    RTF_ASSERT_EQUAL(all.pictures.size(), 4u);
    RTF_ASSERT_EQUAL(all.pictures[0].ts_ms, base + 1000);
    RTF_ASSERT_EQUAL(all.strip_from_ms, base);
    RTF_ASSERT(!all.more);
    RTF_ASSERT(all.pictures[0].kind == thumb_motion && all.pictures[1].kind == thumb_event);
    RTF_ASSERT_EQUAL(all.pictures[1].classes, string("person"));
    RTF_ASSERT_EQUAL(all.pictures[1].event_start_ms, base + 50000);
    // The strip is read as before, and has none of these.
    auto strip = query_get_thumbnails(TOP, devices, "cam-q", at(base - 60000), at(now), 0);
    RTF_ASSERT(strip.pictures.empty());
}
