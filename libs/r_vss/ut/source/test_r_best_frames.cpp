#include "test_r_best_frames.h"
#include "r_vss/r_best_frames.h"
#include "r_vss/r_event_split.h"
#include "r_vss/r_query.h"
#include "r_storage/r_thumb_storage_file.h"
#include "r_av/r_video_encoder.h"
#include <cmath>
#include <string>
#include <utility>
#include <vector>

using namespace std;
using namespace r_vss;

REGISTER_TEST_FIXTURE(test_r_best_frames);

namespace
{
const int64_t T0 = 1790000000000LL;

// A find at `ts` with a box of w x h (in the 640 letterbox) and a confidence.
r_detection found(int64_t ts, float w, float h, float confidence, const string& class_name = "person")
{
    r_detection d;
    d.camera_id = "cam-a";
    d.ts = ts;
    d.class_name = class_name;
    d.confidence = confidence;
    d.x1 = 10.0f;
    d.y1 = 20.0f;
    d.x2 = 10.0f + w;
    d.y2 = 20.0f + h;
    return d;
}

bool nearly(double a, double b) { return fabs(a - b) < 1e-9; }

struct fake_store
{
    vector<pair<string, r_best_frame>> kept;
    bool fails {false};
    int made {0};

    r_best_frame_deps deps()
    {
        r_best_frame_deps d;
        d.keep = [this](const string& camera_id, const r_best_frame& frame) {
            if(fails)
                return false;
            kept.push_back({camera_id, frame});
            return true;
        };
        return d;
    }

    // A frame's picture: a byte that says which.
    function<vector<uint8_t>()> picture(uint8_t which)
    {
        return [this, which]() {
            ++made;
            return vector<uint8_t>{0xff, 0xd8, which};
        };
    }
};
}

void test_r_best_frames::test_a_find_scores_by_its_box_and_its_confidence()
{
    // A box a quarter of the frame each way is a sixteenth of it.
    RTF_ASSERT(nearly(detection_score(found(T0, 160, 160, 0.8f)), 0.0625 * (double)0.8f));
    // Twice the box at half the confidence scores the same.
    RTF_ASSERT(nearly(detection_score(found(T0, 320, 160, 0.4f)), detection_score(found(T0, 160, 160, 0.8f))));
    // No box (a class the camera reported itself has none, and no confidence): the confidence alone.
    RTF_ASSERT(nearly(detection_score(found(T0, 0, 0, 0.5f)), (double)0.5f));
    RTF_ASSERT(nearly(detection_score(found(T0, 0, 0, 0.0f)), 0.0));
    // A box turned inside out is no box.
    RTF_ASSERT(nearly(detection_score(found(T0, -50, 100, 0.5f)), (double)0.5f));

    // A frame's score is its best find's.
    RTF_ASSERT(nearly(frame_score({found(T0, 64, 64, 0.9f), found(T0, 320, 320, 0.6f), found(T0, 32, 32, 0.99f)}), 0.25 * (double)0.6f));
    RTF_ASSERT(nearly(frame_score({}), 0.0));
}

void test_r_best_frames::test_an_events_best_frame_times_are_ranked_by_each_times_best_find()
{
    vector<r_detection> finds = {
        found(T0, 64, 64, 0.9f),            // 0.009
        found(T0 + 1000, 320, 320, 0.5f),   // 0.125
        found(T0 + 2000, 160, 160, 0.8f),   // 0.05
        found(T0, 320, 640, 0.6f),          // 0.3: T0's best
        found(T0 + 3000, 160, 160, 0.8f),   // 0.05 again: after T0 + 2000, which was reported first
        found(T0 + 4000, 32, 32, 0.5f),     // 0.00125
    };
    auto all = best_frame_times(finds, 10);
    RTF_ASSERT(all == (vector<int64_t>{T0, T0 + 1000, T0 + 2000, T0 + 3000, T0 + 4000}));
    RTF_ASSERT(best_frame_times(finds, 2) == (vector<int64_t>{T0, T0 + 1000}));
    RTF_ASSERT(best_frame_times(finds, 3) == (vector<int64_t>{T0, T0 + 1000, T0 + 2000}));
    RTF_ASSERT(best_frame_times(finds, 0).empty());
    RTF_ASSERT(best_frame_times({}, 6).empty());
    // A find with no box ranks by its confidence alone, which can put it over a small box that is surer: but the
    // surest find's frame is the event's hero, and the hero is always first.
    vector<r_detection> mixed = {found(T0, 0, 0, 0.3f), found(T0 + 1000, 64, 64, 0.9f), found(T0 + 2000, 0, 0, 0.0f)};
    RTF_ASSERT(best_frame_times(mixed, 6) == (vector<int64_t>{T0 + 1000, T0, T0 + 2000}));
    RTF_ASSERT(best_frame_times(mixed, 1) == (vector<int64_t>{T0 + 1000}));
}

void test_r_best_frames::test_the_hero_is_the_most_confident_finds_frame_and_is_always_kept()
{
    // The surest find is a small box late in the event: it ranks last by score.
    vector<r_detection> finds = {
        found(T0, 320, 320, 0.6f), found(T0 + 1000, 320, 320, 0.7f), found(T0 + 2000, 320, 320, 0.5f),
        found(T0 + 3000, 32, 32, 0.95f), found(T0 + 4000, 32, 32, 0.95f),
    };
    int64_t hero = 0;
    RTF_ASSERT(hero_frame_time(finds, hero));
    // Of two as sure as each other, the first.
    RTF_ASSERT_EQUAL(hero, T0 + 3000);
    RTF_ASSERT(best_frame_times(finds, 2) == (vector<int64_t>{T0 + 3000, T0 + 1000}));
    RTF_ASSERT(!hero_frame_time({}, hero));
    // Finds with no confidence (a camera's own reports): the first.
    RTF_ASSERT(hero_frame_time({found(T0 + 9000, 0, 0, 0.0f), found(T0 + 9500, 0, 0, 0.0f)}, hero));
    RTF_ASSERT_EQUAL(hero, T0 + 9000);
    RTF_ASSERT(nearly(frame_confidence(finds), (double)0.95f));
    RTF_ASSERT(nearly(frame_confidence({}), 0.0));

    // Held while the event lasts though four frames score higher: the most confident so far never makes room.
    fake_store s;
    r_best_frame_keeper k(s.deps());
    k.set(2);
    RTF_ASSERT(k.looked("cam-a", T0, 0.20, s.picture(1), 0.6));
    RTF_ASSERT(k.looked("cam-a", T0 + 3000, 0.002, s.picture(2), 0.95));
    RTF_ASSERT(k.looked("cam-a", T0 + 5000, 0.30, s.picture(3), 0.5));
    RTF_ASSERT(k.looked("cam-a", T0 + 6000, 0.40, s.picture(4), 0.5));
    RTF_ASSERT(k.looked("cam-a", T0 + 7000, 0.50, s.picture(5), 0.5));
    RTF_ASSERT_EQUAL(k.held("cam-a"), 4u);
    // A surer frame that scores below all held is held too: it is now the one that may be the hero.
    RTF_ASSERT(k.looked("cam-a", T0 + 8000, 0.001, s.picture(6), 0.99));
    RTF_ASSERT_EQUAL(k.held("cam-a"), 4u);
    // One that scores below all held and is no surer is not.
    RTF_ASSERT(!k.looked("cam-a", T0 + 9000, 0.001, s.picture(7), 0.5));
    vector<r_detection> record = {
        found(T0 + 5000, 320, 320, 0.5f), found(T0 + 6000, 400, 400, 0.5f), found(T0 + 7000, 500, 500, 0.5f),
        found(T0 + 8000, 16, 16, 0.99f),
    };
    RTF_ASSERT_EQUAL(k.ended("cam-a", T0, T0 + 10000, record), 2u);
    RTF_ASSERT_EQUAL(s.kept[0].second.ts_ms, T0 + 7000);
    RTF_ASSERT_EQUAL(s.kept[0].second.rank, 1);
    RTF_ASSERT_EQUAL(s.kept[1].second.ts_ms, T0 + 8000);
    RTF_ASSERT_EQUAL(s.kept[1].second.rank, 0);
}

void test_r_best_frames::test_nothing_is_held_or_made_while_it_is_off()
{
    fake_store s;
    r_best_frame_keeper k(s.deps());
    RTF_ASSERT_EQUAL(k.per_event(), 0u);
    RTF_ASSERT(!k.looked("cam-a", T0, 0.5, s.picture(1)));
    RTF_ASSERT_EQUAL(s.made, 0);
    RTF_ASSERT_EQUAL(k.held("cam-a"), 0u);
    RTF_ASSERT_EQUAL(k.ended("cam-a", T0, T0 + 1000, {found(T0, 64, 64, 0.9f)}), 0u);
    RTF_ASSERT(s.kept.empty());

    // On, a frame is held; turned off again, what is held goes.
    k.set(6);
    RTF_ASSERT_EQUAL(k.per_event(), 6u);
    RTF_ASSERT(k.looked("cam-a", T0, 0.5, s.picture(1)));
    RTF_ASSERT_EQUAL(k.held("cam-a"), 1u);
    k.set(0);
    RTF_ASSERT_EQUAL(k.held("cam-a"), 0u);
    RTF_ASSERT_EQUAL(k.ended("cam-a", T0, T0 + 1000, {found(T0, 64, 64, 0.9f)}), 0u);
    RTF_ASSERT(s.kept.empty());
    // No way to make a picture: nothing held.
    k.set(6);
    RTF_ASSERT(!k.looked("cam-a", T0, 0.5, nullptr));
    RTF_ASSERT(!k.looked("cam-a", T0, 0.5, []() { return vector<uint8_t>(); }));
    RTF_ASSERT_EQUAL(k.held("cam-a"), 0u);
}

void test_r_best_frames::test_a_picture_is_made_only_for_a_frame_among_the_best_held()
{
    fake_store s;
    r_best_frame_keeper k(s.deps());
    k.set(2);
    // Twice the number to keep are held: four.
    RTF_ASSERT_EQUAL(r_best_frame_keeper::HELD_FACTOR, 2u);
    RTF_ASSERT(k.looked("cam-a", T0, 0.30, s.picture(1)));
    RTF_ASSERT(k.looked("cam-a", T0 + 1000, 0.10, s.picture(2)));
    RTF_ASSERT(k.looked("cam-a", T0 + 2000, 0.20, s.picture(3)));
    RTF_ASSERT(k.looked("cam-a", T0 + 3000, 0.10, s.picture(4)));
    RTF_ASSERT_EQUAL(s.made, 4);
    RTF_ASSERT_EQUAL(k.held("cam-a"), 4u);
    // One that beats none of them: not held, and its picture is never made.
    RTF_ASSERT(!k.looked("cam-a", T0 + 4000, 0.10, s.picture(5)));
    RTF_ASSERT(!k.looked("cam-a", T0 + 5000, 0.05, s.picture(6)));
    RTF_ASSERT_EQUAL(s.made, 4);
    // One that beats the lowest takes its place: of the two lowest, the later one goes.
    RTF_ASSERT(k.looked("cam-a", T0 + 6000, 0.15, s.picture(7)));
    RTF_ASSERT_EQUAL(s.made, 5);
    RTF_ASSERT_EQUAL(k.held("cam-a"), 4u);
    // The same frame again (found in twice) is still one frame, with one picture.
    RTF_ASSERT(k.looked("cam-a", T0 + 6000, 0.90, s.picture(8)));
    RTF_ASSERT_EQUAL(s.made, 5);
    RTF_ASSERT_EQUAL(k.held("cam-a"), 4u);
    // Another camera's frames are its own.
    RTF_ASSERT(k.looked("cam-b", T0, 0.01, s.picture(9)));
    RTF_ASSERT_EQUAL(k.held("cam-b"), 1u);

    // The record ranks all seven times; the two best of those still held are kept: T0 + 3000 fell out.
    vector<r_detection> record = {
        found(T0 + 3000, 600, 600, 0.9f), found(T0, 320, 320, 0.9f), found(T0 + 1000, 300, 300, 0.9f),
        found(T0 + 2000, 100, 100, 0.9f), found(T0 + 6000, 64, 64, 0.9f),
    };
    RTF_ASSERT_EQUAL(k.ended("cam-a", T0 - 500, T0 + 7000, record), 1u);
    RTF_ASSERT_EQUAL(s.kept.size(), 1u);
    RTF_ASSERT_EQUAL(s.kept[0].second.ts_ms, T0);
    RTF_ASSERT_EQUAL(s.kept[0].second.rank, 1);
    RTF_ASSERT_EQUAL(k.held("cam-a"), 0u);
    RTF_ASSERT_EQUAL(k.held("cam-b"), 1u);
    k.drop("cam-b");
    RTF_ASSERT_EQUAL(k.held("cam-b"), 0u);
}

void test_r_best_frames::test_the_record_decides_which_frames_are_kept()
{
    fake_store s;
    r_best_frame_keeper k(s.deps());
    k.set(3);
    // Five frames something was found in. The third scored highest as it was looked at.
    k.looked("cam-a", T0, 0.10, s.picture(1));
    k.looked("cam-a", T0 + 1000, 0.20, s.picture(2));
    k.looked("cam-a", T0 + 2000, 0.90, s.picture(3));
    k.looked("cam-a", T0 + 3000, 0.30, s.picture(4));
    k.looked("cam-a", T0 + 4000, 0.05, s.picture(5));
    RTF_ASSERT_EQUAL(k.held("cam-a"), 5u);

    // The record leaves out what made the third score (a parked car), and has two finds in the fourth.
    vector<r_detection> record = {
        found(T0, 160, 160, 0.5f, "person"),            // 0.03125
        found(T0 + 1000, 320, 160, 0.8f, "car"),        // 0.1
        found(T0 + 3000, 320, 320, 0.8f, "person"),     // 0.2
        found(T0 + 3000, 64, 64, 0.9f, "dog"),
        found(T0 + 3000, 32, 32, 0.9f, "person"),
        found(T0 + 4000, 64, 64, 0.5f, "person"),       // 0.005
    };
    RTF_ASSERT_EQUAL(k.ended("cam-a", T0 - 2000, T0 + 9000, record), 3u);
    RTF_ASSERT_EQUAL(s.kept.size(), 3u);
    // Kept oldest first, each with its rank, its score by the record, what was found and the event's span.
    const auto& a = s.kept[0].second;
    const auto& b = s.kept[1].second;
    const auto& c = s.kept[2].second;
    RTF_ASSERT(s.kept[0].first == "cam-a");
    RTF_ASSERT_EQUAL(a.ts_ms, T0);
    RTF_ASSERT_EQUAL(a.rank, 2);
    RTF_ASSERT_EQUAL(b.ts_ms, T0 + 1000);
    RTF_ASSERT_EQUAL(b.rank, 1);
    RTF_ASSERT_EQUAL(c.ts_ms, T0 + 3000);
    RTF_ASSERT_EQUAL(c.rank, 0);
    RTF_ASSERT(nearly(c.score, 0.25 * (double)0.8f));
    RTF_ASSERT(nearly(b.score, 0.125 * (double)0.8f));
    RTF_ASSERT_EQUAL(c.classes, string("person,dog"));
    RTF_ASSERT_EQUAL(b.classes, string("car"));
    RTF_ASSERT(a.jpeg == (vector<uint8_t>{0xff, 0xd8, 1}));
    RTF_ASSERT(c.jpeg == (vector<uint8_t>{0xff, 0xd8, 4}));
    for(const auto& kept : s.kept)
    {
        RTF_ASSERT_EQUAL(kept.second.event_start_ms, T0 - 2000);
        RTF_ASSERT_EQUAL(kept.second.event_end_ms, T0 + 9000);
    }
    // Nothing is held after: the next event starts from none.
    RTF_ASSERT_EQUAL(k.held("cam-a"), 0u);
    RTF_ASSERT_EQUAL(k.ended("cam-a", T0 + 10000, T0 + 11000, record), 0u);

    // A frame that can't be kept isn't counted.
    k.looked("cam-a", T0 + 20000, 0.5, s.picture(6));
    s.fails = true;
    RTF_ASSERT_EQUAL(k.ended("cam-a", T0 + 19000, T0 + 21000, {found(T0 + 20000, 64, 64, 0.9f)}), 0u);
    RTF_ASSERT_EQUAL(s.kept.size(), 3u);
}

void test_r_best_frames::test_an_event_with_nothing_held_or_nothing_recorded_keeps_nothing()
{
    fake_store s;
    r_best_frame_keeper k(s.deps());
    k.set(6);
    // Nothing was looked at.
    RTF_ASSERT_EQUAL(k.ended("cam-a", T0, T0 + 1000, {found(T0, 64, 64, 0.9f)}), 0u);
    // Frames were held, and the record kept none of their finds: they are dropped.
    k.looked("cam-a", T0, 0.5, s.picture(1));
    k.looked("cam-a", T0 + 1000, 0.6, s.picture(2));
    RTF_ASSERT_EQUAL(k.ended("cam-a", T0, T0 + 2000, {}), 0u);
    RTF_ASSERT_EQUAL(k.held("cam-a"), 0u);
    // The record's finds are at other times than the frames held.
    k.looked("cam-a", T0 + 5000, 0.5, s.picture(3));
    RTF_ASSERT_EQUAL(k.ended("cam-a", T0 + 4000, T0 + 6000, {found(T0 + 5500, 64, 64, 0.9f)}), 0u);
    RTF_ASSERT(s.kept.empty());
    // No way to keep: nothing kept, and nothing held after.
    r_best_frame_keeper none{r_best_frame_deps()};
    none.set(6);
    none.looked("cam-a", T0, 0.5, s.picture(4));
    RTF_ASSERT_EQUAL(none.ended("cam-a", T0, T0 + 1000, {found(T0, 64, 64, 0.9f)}), 0u);
    RTF_ASSERT_EQUAL(none.held("cam-a"), 0u);
}

void test_r_best_frames::test_posting_how_many_best_frames_are_kept()
{
    size_t n = 99;
    // Only the local token: anyone else is refused before the body is read.
    RTF_ASSERT_EQUAL(best_frames_post(false, "{\"per_event\": 4}", 12, n), 403);
    RTF_ASSERT_EQUAL(n, (size_t)99);
    // 0 to the most, and nothing else.
    RTF_ASSERT_EQUAL(best_frames_post(true, "{\"per_event\": 13}", 12, n), 400);
    RTF_ASSERT_EQUAL(best_frames_post(true, "{\"per_event\": -1}", 12, n), 400);
    RTF_ASSERT_EQUAL(best_frames_post(true, "{\"per_event\": \"4\"}", 12, n), 400);
    RTF_ASSERT_EQUAL(best_frames_post(true, "{}", 12, n), 400);
    RTF_ASSERT_EQUAL(best_frames_post(true, "not json", 12, n), 400);
    RTF_ASSERT_EQUAL(n, (size_t)99);
    RTF_ASSERT_EQUAL(best_frames_post(true, "{\"per_event\": 12}", 12, n), 200);
    RTF_ASSERT_EQUAL(n, (size_t)12);
    RTF_ASSERT_EQUAL(best_frames_post(true, "{\"per_event\": 0}", 12, n), 200);
    RTF_ASSERT_EQUAL(n, (size_t)0);
}

// One H.264 key frame of w x h, its parameter sets in band as the recorder stores them: a picture that brightens from
// left to right, so a scaled copy can be told from a flat one.
static vector<uint8_t> _key_frame(uint16_t w, uint16_t h)
{
    vector<uint8_t> yuv((size_t)w * h * 3 / 2, 128);
    for(size_t y = 0; y < h; ++y)
        for(size_t x = 0; x < w; ++x)
            yuv[y * w + x] = (uint8_t)(16 + (x * 200) / w);
    r_av::r_video_encoder enc(AV_CODEC_ID_H264, 4000000, w, h, AVRational{10, 1}, AV_PIX_FMT_YUV420P, 0, 10,
                              AV_PROFILE_H264_HIGH, 51, "veryfast", "zerolatency");
    auto au = enc.get_extradata();
    enc.attach_buffer(yuv.data(), yuv.size(), 0);
    RTF_ASSERT(enc.encode() == r_av::R_CODEC_STATE_HAS_OUTPUT);
    auto pi = enc.get();
    RTF_ASSERT(pi.key);
    au.insert(au.end(), pi.data, pi.data + pi.size);
    return au;
}

void test_r_best_frames::test_a_look_gives_the_larger_picture_from_its_one_decode()
{
    const auto frame = _key_frame(2560, 1440);
    const auto plain = decode_letterboxed_key_frame("h264", "", frame);
    RTF_ASSERT(!plain.large);
    RTF_ASSERT_EQUAL(plain.large_w, (uint16_t)0);

    // With a larger picture asked for: the letterbox is the same picture, and the larger one fits the edge.
    const auto with = decode_letterboxed_key_frame("h264", "", frame, 640, r_storage::BEST_FRAME_EDGE);
    RTF_ASSERT(with.rgb == plain.rgb);
    RTF_ASSERT(with.large != nullptr);
    RTF_ASSERT_EQUAL(with.large_w, (uint16_t)1920);
    RTF_ASSERT_EQUAL(with.large_h, (uint16_t)1080);
    RTF_ASSERT(with.large->size() >= (size_t)1920 * 1080 * 3 / 2);
    // It is the picture, not a blank: darker at its left edge than its right.
    const uint8_t* luma = with.large->data();
    RTF_ASSERT(luma[540 * 1920 + 100] + 60 < luma[540 * 1920 + 1800]);

    // As a JPEG it has that size.
    const auto jpeg = yuvj420p_to_jpg(with.large->data(), with.large->size(), with.large_w, with.large_h);
    uint16_t w = 0, h = 0;
    RTF_ASSERT(r_storage::picture_format(jpeg.data(), jpeg.size()) == r_storage::picture_jpeg);
    RTF_ASSERT(r_storage::picture_size(jpeg.data(), jpeg.size(), w, h) && w == 1920 && h == 1080);
    RTF_ASSERT(yuvj420p_to_jpg(nullptr, 0, 1920, 1080).empty());
    RTF_ASSERT(yuvj420p_to_jpg(with.large->data(), 100, 1920, 1080).empty());

    // A frame smaller than the edge is given at its own size, never made bigger.
    const auto small_frame = decode_letterboxed_key_frame("h264", "", _key_frame(1280, 720), 640, r_storage::BEST_FRAME_EDGE);
    RTF_ASSERT(small_frame.large != nullptr);
    RTF_ASSERT_EQUAL(small_frame.large_w, (uint16_t)1280);
    RTF_ASSERT_EQUAL(small_frame.large_h, (uint16_t)720);
}

void test_r_best_frames::test_a_kept_frame_answers_a_smaller_box_by_being_made_over()
{
    const auto with = decode_letterboxed_key_frame("h264", "", _key_frame(2560, 1440), 640, r_storage::BEST_FRAME_EDGE);
    RTF_ASSERT(with.large != nullptr);
    const auto jpeg = yuvj420p_to_jpg(with.large->data(), with.large->size(), with.large_w, with.large_h);
    RTF_ASSERT(!jpeg.empty());

    // A 1920 picture of a 2560 frame is all a 1600 box asks for, and a 1920 one; a 2560 box asks for more than it has.
    RTF_ASSERT(kept_picture_fits(1920, 1080, 2560, 1440, 1600, 1600));
    RTF_ASSERT(kept_picture_fits(1920, 1080, 2560, 1440, 1920, 1920));
    RTF_ASSERT(!kept_picture_fits(1920, 1080, 2560, 1440, 2560, 2560));
    // A picture as big as its frame answers any box.
    RTF_ASSERT(kept_picture_fits(1280, 720, 1280, 720, 1600, 1600));

    // The box it was kept at gives it back as it is; a smaller one gives it made over at that size.
    RTF_ASSERT(kept_picture_as(jpeg, 1920, 1920, false) == jpeg);
    const auto smaller = kept_picture_as(jpeg, 1600, 1600, false);
    uint16_t w = 0, h = 0;
    RTF_ASSERT(r_storage::picture_format(smaller.data(), smaller.size()) == r_storage::picture_jpeg);
    RTF_ASSERT(r_storage::picture_size(smaller.data(), smaller.size(), w, h) && w == 1600 && h == 900);
    RTF_ASSERT(smaller.size() < jpeg.size());
}

void test_r_best_frames::test_a_motion_split_into_events_gives_each_its_own_best_frames()
{
    // A person at the start of the motion and a cat 85 s later: two events, each choosing from the frames of its own
    // finds and carrying its own bounds.
    fake_store s;
    r_best_frame_keeper k(s.deps());
    // Up to two each: the frames held for the motion (up to HELD_FACTOR times that) are shared between its events.
    k.set(2);
    k.looked("cam-a", T0 + 1000, 0.5, s.picture(1));
    k.looked("cam-a", T0 + 86000, 0.4, s.picture(2));
    k.looked("cam-a", T0 + 90000, 0.3, s.picture(3));
    vector<r_best_frame_event> events = {
        {T0, T0 + 6000, {found(T0 + 1000, 320, 320, 0.9f)}},
        {T0 + 81000, T0 + 95000, {found(T0 + 86000, 64, 64, 0.6f, "cat"), found(T0 + 90000, 320, 320, 0.9f, "cat")}},
    };
    RTF_ASSERT_EQUAL(k.ended("cam-a", events), 3u);
    RTF_ASSERT_EQUAL(k.held("cam-a"), 0u);
    RTF_ASSERT_EQUAL(s.kept.size(), 3u);
    RTF_ASSERT_EQUAL(s.kept[0].second.ts_ms, T0 + 1000);
    RTF_ASSERT_EQUAL(s.kept[0].second.event_start_ms, T0);
    RTF_ASSERT_EQUAL(s.kept[0].second.event_end_ms, T0 + 6000);
    RTF_ASSERT(s.kept[0].second.classes == "person");
    // The cat's two, ranked by its own record: its surest find first, though held at the lower score.
    for(size_t c = 1; c < 3; ++c)
    {
        RTF_ASSERT_EQUAL(s.kept[c].second.event_start_ms, T0 + 81000);
        RTF_ASSERT_EQUAL(s.kept[c].second.event_end_ms, T0 + 95000);
        RTF_ASSERT(s.kept[c].second.classes == "cat");
    }
    RTF_ASSERT_EQUAL(s.kept[1].second.ts_ms, T0 + 86000);
    RTF_ASSERT_EQUAL(s.kept[1].second.rank, 1);
    RTF_ASSERT_EQUAL(s.kept[2].second.ts_ms, T0 + 90000);
    RTF_ASSERT_EQUAL(s.kept[2].second.rank, 0);
    // An event with an empty record keeps nothing, and the others still do.
    s.kept.clear();
    k.looked("cam-a", T0 + 1000, 0.5, s.picture(4));
    RTF_ASSERT_EQUAL(k.ended("cam-a", {{T0, T0 + 6000, {}}, {T0 + 81000, T0 + 95000, {found(T0 + 1000, 320, 320, 0.9f)}}}), 1u);
    RTF_ASSERT_EQUAL(s.kept[0].second.event_start_ms, T0 + 81000);
}

void test_r_best_frames::test_a_frames_kinds_are_its_finds_groups_at_their_surest()
{
    auto kinds = frame_kinds({found(T0, 64, 64, 0.6f, "cat"), found(T0, 64, 64, 0.8f, "dog"), found(T0, 64, 64, 0.7f, "person"),
                              found(T0, 64, 64, 0.9f, "bowl"), found(T0, 64, 64, 0.5f, "car")});
    RTF_ASSERT_EQUAL(kinds.size(), 3u);
    RTF_ASSERT(nearly(kinds["animal"], (double)0.8f));
    RTF_ASSERT(nearly(kinds["person"], (double)0.7f));
    RTF_ASSERT(nearly(kinds["vehicle"], (double)0.5f));
    RTF_ASSERT(frame_kinds({found(T0, 64, 64, 0.9f, "bowl")}).empty());
    RTF_ASSERT(frame_kinds({}).empty());
    // A train, an airplane or a boat is no kind worth a frame; the detector's "motorbike" is a vehicle.
    RTF_ASSERT(frame_kinds({found(T0, 64, 64, 0.9f, "train"), found(T0, 64, 64, 0.9f, "airplane"), found(T0, 64, 64, 0.9f, "boat")}).empty());
    auto bike = frame_kinds({found(T0, 64, 64, 0.9f, "train"), found(T0, 64, 64, 0.6f, "motorbike")});
    RTF_ASSERT_EQUAL(bike.size(), 1u);
    RTF_ASSERT(nearly(bike["vehicle"], (double)0.6f));
}

namespace
{
// A frame's look, as the detection pass makes it: its score, confidence and kinds from its finds.
bool look(r_best_frame_keeper& k, fake_store& s, const r_detection& d, uint8_t which)
{
    return k.looked("cam-a", d.ts, frame_score({d}), s.picture(which), frame_confidence({d}), frame_kinds({d}));
}
}

void test_r_best_frames::test_a_quieter_kind_after_a_busy_one_still_has_its_frame_held()
{
    // One frame an event, so two held: a person in large boxes fills them, then a cat arrives 85 s later, small and
    // less sure. Its frame scores lower than every one held, and is held all the same: the cat's event chooses from it.
    fake_store s;
    r_best_frame_keeper k(s.deps());
    k.set(1);
    vector<r_detection> person = {found(T0, 320, 320, 0.9f), found(T0 + 4000, 320, 400, 0.8f), found(T0 + 8000, 400, 400, 0.85f)};
    for(size_t i = 0; i < person.size(); ++i)
        look(k, s, person[i], (uint8_t)i);
    RTF_ASSERT_EQUAL(k.held("cam-a"), 2u);
    const auto cat = found(T0 + 93000, 48, 48, 0.6f, "cat");
    RTF_ASSERT(look(k, s, cat, 9));
    // It takes the place of the person's frame that is neither the person's surest nor the hero.
    RTF_ASSERT_EQUAL(k.held("cam-a"), 2u);
    // A surer sighting of the cat takes the first one's place.
    const auto surer = found(T0 + 105000, 40, 40, 0.75f, "cat");
    RTF_ASSERT(look(k, s, surer, 10));
    RTF_ASSERT_EQUAL(k.held("cam-a"), 2u);
    // A less sure one is not held: the cat has its frame.
    RTF_ASSERT(!look(k, s, found(T0 + 110000, 40, 40, 0.5f, "cat"), 11));

    vector<r_best_frame_event> events = {
        {T0 - 1000, T0 + 13000, person},
        {T0 + 88000, T0 + 115000, {cat, surer}},
    };
    RTF_ASSERT_EQUAL(k.ended("cam-a", events), 2u);
    RTF_ASSERT_EQUAL(s.kept.size(), 2u);
    RTF_ASSERT_EQUAL(s.kept[0].second.ts_ms, T0);
    RTF_ASSERT_EQUAL(s.kept[1].second.ts_ms, T0 + 105000);
    RTF_ASSERT(s.kept[1].second.classes == "cat");
    RTF_ASSERT(s.kept[1].second.jpeg == (vector<uint8_t>{0xff, 0xd8, 10}));
}

void test_r_best_frames::test_over_the_limit_only_one_frame_a_kind_is_held()
{
    // Two held at most, then over that only the surest of each kind: a person, a car and a dog, many frames of each,
    // never hold more than the two plus one a kind.
    fake_store s;
    r_best_frame_keeper k(s.deps());
    k.set(1);
    const char* classes[] = {"person", "car", "dog"};
    for(int i = 0; i < 60; ++i)
    {
        const float conf = 0.5f + 0.4f * (float)((i * 7) % 11) / 10.0f;
        look(k, s, found(T0 + i * 1000, 64.0f + (float)((i * 13) % 17) * 10.0f, 64, conf, classes[i % 3]), (uint8_t)i);
        RTF_ASSERT(k.held("cam-a") <= 2u + 3u);
    }
    // Each held frame the surest of its kind: a third kind is held too, over the two.
    fake_store s3;
    r_best_frame_keeper three(s3.deps());
    three.set(1);
    RTF_ASSERT(look(three, s3, found(T0, 320, 320, 0.9f, "person"), 1));
    RTF_ASSERT(look(three, s3, found(T0 + 1000, 64, 64, 0.6f, "car"), 2));
    RTF_ASSERT(look(three, s3, found(T0 + 2000, 48, 48, 0.5f, "dog"), 3));
    RTF_ASSERT_EQUAL(three.held("cam-a"), 3u);
    // One kind only: no more than the two, as before.
    fake_store s2;
    r_best_frame_keeper one(s2.deps());
    one.set(1);
    for(int i = 0; i < 20; ++i)
    {
        look(one, s2, found(T0 + i * 1000, 64.0f + (float)i * 10.0f, 64, 0.5f + 0.02f * (float)i), (uint8_t)i);
        RTF_ASSERT(one.held("cam-a") <= 2u);
    }
}

void test_r_best_frames::test_a_frame_looked_at_again_surer_of_a_kind_is_that_kinds_surest()
{
    // Two an event, four held: two person frames (the first the hero), then two cat frames, the second the surer, so
    // the first may go.
    fake_store s;
    r_best_frame_keeper k(s.deps());
    k.set(2);
    RTF_ASSERT(look(k, s, found(T0, 320, 320, 0.9f), 1));
    RTF_ASSERT(look(k, s, found(T0 + 500, 200, 200, 0.7f), 6));
    const auto first_cat = found(T0 + 1000, 16, 16, 0.5f, "cat");
    RTF_ASSERT(look(k, s, first_cat, 2));
    RTF_ASSERT(look(k, s, found(T0 + 2000, 64, 64, 0.6f, "cat"), 3));
    // The first cat frame is looked at again, and found surer this time: it is now the cat's surest, and kept so.
    const auto again = found(T0 + 1000, 16, 16, 0.8f, "cat");
    RTF_ASSERT(look(k, s, again, 4));
    RTF_ASSERT_EQUAL(s.made, 4);
    // A person frame makes room: the other cat frame goes, not this one, though it scores lowest of all.
    RTF_ASSERT(look(k, s, found(T0 + 3000, 320, 320, 0.7f), 5));
    RTF_ASSERT_EQUAL(k.ended("cam-a", {{T0 + 500, T0 + 1500, {again}}}), 1u);
    RTF_ASSERT_EQUAL(s.kept.size(), 1u);
    RTF_ASSERT_EQUAL(s.kept[0].second.ts_ms, T0 + 1000);
}

void test_r_best_frames::test_of_two_frames_as_sure_of_a_kind_the_first_is_kept()
{
    fake_store s;
    r_best_frame_keeper k(s.deps());
    k.set(1);
    RTF_ASSERT(look(k, s, found(T0, 320, 320, 0.9f), 1));
    const auto first_cat = found(T0 + 1000, 16, 16, 0.6f, "cat");
    RTF_ASSERT(look(k, s, first_cat, 2));
    // As sure, in a larger box: it scores higher and is looked at, but the cat's surest is the first, which stays.
    RTF_ASSERT(!look(k, s, found(T0 + 2000, 64, 64, 0.6f, "cat"), 3));
    RTF_ASSERT_EQUAL(k.held("cam-a"), 2u);
    // As sure and scoring lowest of all: not the surest of anything, so its picture isn't even made.
    const int made = s.made;
    RTF_ASSERT(!look(k, s, found(T0 + 3000, 8, 8, 0.6f, "cat"), 4));
    RTF_ASSERT_EQUAL(s.made, made);
    RTF_ASSERT_EQUAL(k.ended("cam-a", {{T0 + 500, T0 + 3500, {first_cat}}}), 1u);
    RTF_ASSERT_EQUAL(s.kept[0].second.ts_ms, T0 + 1000);
}

void test_r_best_frames::test_a_second_person_after_a_gap_still_has_its_frame_held()
{
    // A person close up, then nothing seen for over 30 s, then another person far off and less sure: two events
    // (split_event). The second person's frame is the surest of its run, and held though it scores lowest of all.
    fake_store s;
    r_best_frame_keeper k(s.deps());
    k.set(1);
    const auto near_one = found(T0, 320, 320, 0.9f);
    RTF_ASSERT(look(k, s, near_one, 1));
    RTF_ASSERT(look(k, s, found(T0 + 4000, 320, 320, 0.85f), 2));
    const auto far_one = found(T0 + 4000 + EVENT_JOIN_GAP_MS + 1, 32, 32, 0.6f);
    RTF_ASSERT(look(k, s, far_one, 3));
    RTF_ASSERT_EQUAL(k.held("cam-a"), 2u);
    vector<r_best_frame_event> events = {{T0 - 1000, T0 + 9000, {near_one}}, {far_one.ts - 5000, far_one.ts + 5000, {far_one}}};
    RTF_ASSERT_EQUAL(k.ended("cam-a", events), 2u);
    RTF_ASSERT_EQUAL(s.kept[1].second.ts_ms, far_one.ts);

    // Something not reported in between (a bag) is no sighting: it doesn't join the two runs, as split_event doesn't
    // join the two events.
    fake_store s3;
    r_best_frame_keeper bag(s3.deps());
    bag.set(1);
    RTF_ASSERT(look(bag, s3, near_one, 1));
    RTF_ASSERT(look(bag, s3, found(T0 + 4000, 320, 320, 0.85f), 2));
    look(bag, s3, found(T0 + 20000, 16, 16, 0.5f, "backpack"), 3);
    RTF_ASSERT(look(bag, s3, far_one, 4));
    RTF_ASSERT_EQUAL(bag.ended("cam-a", events), 2u);
    RTF_ASSERT_EQUAL(s3.kept[1].second.ts_ms, far_one.ts);

    // Exactly 30 s after: the same run, and the same event, so it isn't held over the first person's.
    fake_store s2;
    r_best_frame_keeper same(s2.deps());
    same.set(1);
    RTF_ASSERT(look(same, s2, near_one, 1));
    RTF_ASSERT(look(same, s2, found(T0 + 4000, 320, 320, 0.85f), 2));
    RTF_ASSERT(!look(same, s2, found(T0 + 4000 + EVENT_JOIN_GAP_MS, 32, 32, 0.6f), 3));
    // A new motion starts its runs again.
    RTF_ASSERT_EQUAL(same.ended("cam-a", T0, T0 + 40000, {near_one}), 1u);
    RTF_ASSERT(look(same, s2, found(T0 + 100000, 320, 320, 0.9f), 4));
    RTF_ASSERT(look(same, s2, found(T0 + 101000, 320, 320, 0.8f), 5));
    RTF_ASSERT(!look(same, s2, found(T0 + 102000, 32, 32, 0.6f), 6));
}
