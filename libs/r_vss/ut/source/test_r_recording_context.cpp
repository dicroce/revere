
#include "test_r_recording_context.h"
#include "r_vss/r_recording_context.h"
#include "r_disco/r_camera.h"
#include "r_vss/r_frame_feeds.h"
#include "r_pipeline/r_gst_source.h"
#include "r_utils/r_string_utils.h"
#include <deque>
#include <fstream>
#include <sstream>
#include <type_traits>
#include <vector>

using namespace std;
using namespace r_vss;
using namespace r_disco;

REGISTER_TEST_FIXTURE(test_r_recording_context);

void test_r_recording_context::test_source_name_prefix()
{
    r_camera camera;
    camera.id = "cam-1234";

    // No friendly name: the camera id
    RTF_ASSERT(recording_source_name_prefix(camera) == "cam-1234_");

    camera.friendly_name.set_value(string());
    RTF_ASSERT(recording_source_name_prefix(camera) == "cam-1234_");

    // A friendly name: used as is
    camera.friendly_name.set_value("Raccoon Cam 5");
    RTF_ASSERT(recording_source_name_prefix(camera) == "Raccoon Cam 5_");
}

void test_r_recording_context::test_a_feed_starts_from_the_stamped_gop_cache()
{
    // The cache as the video callback keeps it: each frame pushed before its write, then
    // stamped with the time storage gave it. A re-anchored source (stored ts not pts) keeps
    // storage's time in the burst.
    r_pipeline::gstreamer_init();
    std::deque<_gop_cache_entry> cache;
    auto push = [&](uint8_t v, size_t n, bool key, int64_t pts) {
        std::vector<uint8_t> bytes(n, v);
        cache.push_back({pts, key, r_pipeline::r_gst_buffer(bytes.data(), bytes.size())});
    };
    push(1, 100, true, 10);  stamp_newest_gop_frame(cache, 5010);
    push(2, 50, false, 11);  stamp_newest_gop_frame(cache, 5011);
    push(3, 40, false, 12);  stamp_newest_gop_frame(cache, 5012);

    std::vector<r_pipeline::r_gst_buffer::r_map_info> maps;
    auto gop = gop_for_feeds(cache, maps);
    RTF_ASSERT_EQUAL(gop.size(), (size_t)3);
    RTF_ASSERT(gop[0].key && gop[0].stored && gop[0].ts == 5010 && gop[0].size == 100 && gop[0].data[0] == 1);
    RTF_ASSERT(!gop[2].key && gop[2].ts == 5012 && gop[2].data[0] == 3);

    r_frame_feeds feeds;
    auto id = feeds.subscribe("cam1", "", r_frame_feeds::VIDEO, 0, true);
    feeds.post_video("cam1", "main", gop.back().data, gop.back().size, false, 5012, "h264", "sps1", &gop);
    r_feed_frame f;
    std::vector<int64_t> ts;
    while(feeds.next(id, 0, f) == 1)
        ts.push_back(f.ts);
    RTF_ASSERT((ts == std::vector<int64_t>{5010, 5011, 5012}));

    // A frame whose write threw is never stamped: no GOP, the next key frame.
    push(4, 30, false, 13);
    auto gop2 = gop_for_feeds(cache, maps);
    RTF_ASSERT(!gop2.back().stored);
    auto id2 = feeds.subscribe("cam1", "", r_frame_feeds::VIDEO, 0, true);
    push(5, 30, false, 14);  stamp_newest_gop_frame(cache, 5014);
    auto gop3 = gop_for_feeds(cache, maps);
    feeds.post_video("cam1", "main", gop3.back().data, gop3.back().size, false, 5014, "h264", "sps1", &gop3);
    RTF_ASSERT(feeds.next(id2, 0, f) == 0);
    RTF_ASSERT(!feeds.gop_wanted());
}

void test_r_recording_context::test_the_video_callback_stamps_the_gop_cache()
{
    // The wiring, read from the source (no test here runs a camera's pipeline): in the video
    // callback, the cache's newest frame is stamped after its write, and the GOP built from
    // the cache, for this camera's waiting feeds, goes with the feed post. Without the stamp,
    // no feed would ever start at the newest key frame, and nothing would say so.
    std::ifstream in(std::string(R_VSS_SOURCE_DIR) + "/r_recording_context.cpp");
    RTF_ASSERT(in.good());
    std::stringstream ss;
    ss << in.rdbuf();
    auto src = ss.str();
    auto write = src.find("R_STORAGE_MEDIA_TYPE_VIDEO,\n                mi.data(),");
    RTF_ASSERT(write != std::string::npos);
    auto stamp = src.find("_video_fanout.stamp_newest(stored_ts);", write);
    auto wanted = src.find("if(this->_sk->feeds_want_gop(this->_camera.id))", write);
    auto built = src.find("gop = _video_fanout.gop_for_feeds(gop_maps);", write);
    auto post = src.find("this->_sk->post_video_to_feeds(", write);
    auto passed = src.find("gop.empty() ? nullptr : &gop", write);
    RTF_ASSERT(stamp != std::string::npos && wanted != std::string::npos && built != std::string::npos);
    RTF_ASSERT(post != std::string::npos && passed != std::string::npos);
    RTF_ASSERT(stamp < wanted && wanted < built && built < post && post < passed);
    // And the push to the cache (r_live_video_fanout::post) comes before the write, so the stamp lands on this frame.
    auto pushed = src.find("_video_fanout.post(pts, key, buffer,");
    RTF_ASSERT(pushed != std::string::npos && pushed < write);
}

void test_r_recording_context::test_audio_off_stops_audio_before_storage_feeds_and_restream()
{
    // The wiring, read from the source like the test above (a recording context can't be run here: it needs a stream
    // keeper, whose web API listens on the recorder's own ports as it's made). What the gate does is
    // test_route_audio_sample's; this is that the callback goes through it: the session takes the policy before its
    // callbacks are set, and the audio callback's write context, storage write, feed post and restream queueing are
    // all inside the sinks it hands route_audio_sample with the session's _records_audio. The SDP and the restream
    // mount leave audio out too.
    std::ifstream in(std::string(R_VSS_SOURCE_DIR) + "/r_recording_context.cpp");
    RTF_ASSERT(in.good());
    std::stringstream ss;
    ss << in.rdbuf();
    auto src = ss.str();
    auto taken = src.find("_records_audio = sk ? sk->records_audio(camera.id) : true;");
    auto cb = src.find("_source.set_audio_sample_cb([this](");
    RTF_ASSERT(taken != std::string::npos && cb != std::string::npos && taken < cb);
    auto next_cb = src.find("_source.set_video_sample_cb(", cb);
    RTF_ASSERT(next_cb != std::string::npos);
    auto in_cb = [&](const std::string& what) { auto at = src.find(what, cb); return at < next_cb ? at : std::string::npos; };
    auto sinks = in_cb("r_audio_sinks sinks;");
    auto prepare = in_cb("sinks.prepare = [&]() {");
    auto store = in_cb("sinks.store = [&](const r_audio_sample& a) {");
    auto feed = in_cb("sinks.feed = [&](const r_audio_sample& a) {");
    auto restream = in_cb("sinks.restream = [&](const r_audio_sample&) {");
    auto routed = in_cb("route_audio_sample(this->_records_audio, sample, sinks);");
    auto write_context = in_cb("create_write_context(audio_codec_name, audio_codec_parameters, R_STORAGE_MEDIA_TYPE_AUDIO);");
    auto write = in_cb("R_STORAGE_MEDIA_TYPE_AUDIO,\n                    a.data,");
    auto posted = in_cb("this->_sk->post_audio_to_feeds(");
    auto queued = in_cb("this->_sk->iterate_live_restreaming_states(this->_camera.id,");
    for(auto at : {sinks, prepare, store, feed, restream, routed, write_context, write, posted, queued})
        RTF_ASSERT(at != std::string::npos);
    RTF_ASSERT(sinks < prepare && prepare < write_context && write_context < store);
    RTF_ASSERT(store < write && write < feed && feed < posted && posted < restream && restream < queued && queued < routed);
    // Nothing is written, posted or queued before the sinks are set up, and none of it happens a second time outside them.
    RTF_ASSERT(src.find("R_STORAGE_MEDIA_TYPE_AUDIO,", cb) > sinks);
    RTF_ASSERT(in_cb("this->_sk->post_audio_to_feeds(") == posted && src.find("this->_sk->post_audio_to_feeds(", posted + 1) > next_cb);
    // The SDP the session keeps, and the restream mount the video callback makes, leave audio out too.
    RTF_ASSERT(src.find("this->_sdp_medias = recording_sdp_medias(sdp_medias, this->_records_audio);") != std::string::npos);
    auto mount = src.find("recording_audio_encoding(sc.audio_encoding(), this->_records_audio)");
    RTF_ASSERT(mount != std::string::npos && mount > next_cb);
}

void test_r_recording_context::test_route_audio_sample()
{
    // The audio callback's gate (route_audio_sample): with audio off, the sample goes nowhere, not even to prepare;
    // on, it's prepared and goes to storage, the feeds and the restream, in that order, as it came.
    const uint8_t bytes[] = {1, 2, 3, 4, 5};
    r_audio_sample sample {bytes, sizeof(bytes), true, 123456, 789};
    std::vector<std::string> got;
    auto check = [&](const r_audio_sample& a) {
        RTF_ASSERT(a.data == bytes && a.size == sizeof(bytes) && a.key && a.ts == 123456 && a.pts == 789);
    };
    bool prepared_ok = true;
    r_audio_sinks sinks;
    sinks.prepare = [&]() { got.push_back("prepare"); return prepared_ok; };
    sinks.store = [&](const r_audio_sample& a) { check(a); got.push_back("store"); };
    sinks.feed = [&](const r_audio_sample& a) { check(a); got.push_back("feed"); };
    sinks.restream = [&](const r_audio_sample& a) { check(a); got.push_back("restream"); };

    RTF_ASSERT(!route_audio_sample(false, sample, sinks));
    RTF_ASSERT(got.empty());

    RTF_ASSERT(route_audio_sample(true, sample, sinks));
    RTF_ASSERT((got == std::vector<std::string>{"prepare", "store", "feed", "restream"}));

    // A sample prepare can't set up (no write context yet) goes nowhere either.
    got.clear();
    prepared_ok = false;
    RTF_ASSERT(!route_audio_sample(true, sample, sinks));
    RTF_ASSERT((got == std::vector<std::string>{"prepare"}));

    // Off again: nothing, whatever prepare would say.
    got.clear();
    prepared_ok = true;
    RTF_ASSERT(!route_audio_sample(false, sample, sinks));
    RTF_ASSERT(got.empty());
}

void test_r_recording_context::test_a_stream_is_dead_by_its_picture_not_its_sound()
{
    using namespace std::chrono;
    // The picture alone decides, 20 s after the last one: as soon as before for a camera that's gone, with sound or not.
    RTF_ASSERT(!recording_stream_dead(false, seconds(0)));
    RTF_ASSERT(!recording_stream_dead(false, seconds(20)));
    RTF_ASSERT(recording_stream_dead(false, seconds(20) + milliseconds(1)));
    // One the camera closed, or that failed, at once.
    RTF_ASSERT(recording_stream_dead(true, seconds(0)));

    // The wiring, read from the source like the tests above: what dead() asks is that, with the time of the newest
    // picture. A camera that announces sound and sends it only while there is some was started again after every 20 s
    // of quiet, though its picture never stopped.
    std::ifstream in(std::string(R_VSS_SOURCE_DIR) + "/r_recording_context.cpp");
    RTF_ASSERT(in.good());
    std::stringstream ss;
    ss << in.rdbuf();
    auto src = ss.str();
    const std::string dead = "bool r_recording_context::dead() const\n{\n    return recording_stream_dead(_die, system_clock::now() - _last_v_time);\n}\n";
    RTF_ASSERT(src.find(dead) != std::string::npos);
    // And that time moves with each picture, in the video callback, nowhere else.
    auto moved = src.find("_last_v_time = system_clock::now();");
    RTF_ASSERT(moved != std::string::npos && moved > src.find("_source.set_video_sample_cb("));
    RTF_ASSERT(src.find("_last_v_time = ", moved + 1) == std::string::npos);

    // Sound that ran all the time and broke off drops the stream once (r_sound_watch), and nothing else about sound does.
    const auto watch = src.find("if(_has_audio && _records_audio && _sound_watch.picture(steady_ms))");
    const auto broke = src.find("if(_sound_watch.broke_off())", watch);
    const auto drop = src.find("drop(");
    RTF_ASSERT(watch != std::string::npos && broke != std::string::npos && drop != std::string::npos);
    RTF_ASSERT(watch < broke && broke < drop && drop < src.find("else R_LOG_INFO(", broke));
    RTF_ASSERT(src.find("drop(", drop + 1) == std::string::npos);
}

void test_r_recording_context::test_sound_is_placed_for_storage_feeds_and_restream_alike()
{
    // The wiring of r_sound_place, read from the source like the tests above (its rules: test_r_ts_discipline).
    std::ifstream in(std::string(R_VSS_SOURCE_DIR) + "/r_recording_context.cpp");
    RTF_ASSERT(in.good());
    std::stringstream ss;
    ss << in.rdbuf();
    auto src = ss.str();
    const auto audio = src.find("_source.set_audio_sample_cb(");
    const auto video = src.find("_source.set_video_sample_cb(");
    RTF_ASSERT(audio != std::string::npos && video != std::string::npos && audio < video);

    // Each picture is told as it is stored, by its arrival; the picture's own time is not touched by the sound's.
    auto told = src.find("_sound_place.picture(ts, steady_ms);");
    // By the steady clock, in both callbacks: the wall clock can be set.
    const std::string steady = "const auto steady_ms = duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();";
    RTF_ASSERT(src.find(steady, video) < told && src.find(steady, audio) < src.find("_sound_place.sound(camera_ts, now_ms, steady_ms)"));
    RTF_ASSERT(told != std::string::npos && told > video);
    RTF_ASSERT(told > src.find("const auto ts = raw_ts + _ts_discipline.video_frame(raw_ts, arrived,"));
    RTF_ASSERT(src.find("_sound_place.sound(", video) == std::string::npos);

    // In the sound callback the camera's own pts goes into the stored time and into the moved pts, and nowhere else:
    // storage and the feeds take the sample's, the restream the moved one. An old use of it would play sound at another
    // moment live than in the recording.
    const auto cb = src.substr(audio, video - audio);
    RTF_ASSERT(cb.find("bool key, int64_t camera_pts){") != std::string::npos);
    RTF_ASSERT(cb.find("const auto camera_ts = (sc.stream_start_ts() + camera_pts) + _ts_discipline.correction_ms();") != std::string::npos);
    RTF_ASSERT(cb.find("const auto pts = camera_pts + moved;") != std::string::npos);
    RTF_ASSERT(cb.find("const r_audio_sample sample {mi.data(), mi.size(), key, camera_ts + moved, pts};") != std::string::npos);
    size_t uses = 0;
    for(auto at = cb.find("camera_pts"); at != std::string::npos; at = cb.find("camera_pts", at + 1))
        ++uses;
    RTF_ASSERT(uses == 3);
}

void test_r_recording_context::test_a_viewers_sound_starts_with_its_picture()
{
    const uint64_t MS = 1000000, start = 5000 * MS;
    // The time a viewer gets for its first sound.
    auto first = [&](uint64_t pts, uint64_t skew) { return restream_sound_time(pts, restream_sound_base(pts, skew, start), skew); };
    // Ten minutes after the picture's start: heard there, not at the start.
    RTF_ASSERT_EQUAL(first(start + 600000 * MS, 0), 600000 * MS);
    RTF_ASSERT_EQUAL(first(start + 600000 * MS, 700 * MS), 599300 * MS);   // as much earlier as the picture by then
    RTF_ASSERT_EQUAL(first(start, 0), (uint64_t)0);
    // From just before the picture, or later by less than the skew: at 0, not at the far end of the unsigned range.
    RTF_ASSERT_EQUAL(first(start - 40 * MS, 0), (uint64_t)0);
    RTF_ASSERT_EQUAL(first(start + 300 * MS, 700 * MS), (uint64_t)0);
    RTF_ASSERT_EQUAL(first(100 * MS, 700 * MS), (uint64_t)0);
    // And the next one follows it: it doesn't stay at 0 until the skew is over.
    RTF_ASSERT_EQUAL(restream_sound_time(start + 320 * MS, restream_sound_base(start + 300 * MS, 700 * MS, start), 700 * MS), 20 * MS);
    // Moved back by 4 s one second into the session: at 0 until it has caught up, then in step again.
    RTF_ASSERT_EQUAL(restream_sound_time(start - 3000 * MS, start, 0), (uint64_t)0);
    RTF_ASSERT_EQUAL(restream_sound_time(start + 500 * MS, start, 700 * MS), (uint64_t)0);
    RTF_ASSERT_EQUAL(restream_sound_time(start + 20 * MS, start, 0), 20 * MS);

    // And it's what the audio callback uses, for pts and dts.
    std::ifstream in(std::string(R_VSS_SOURCE_DIR) + "/r_recording_context.cpp");
    RTF_ASSERT(in.good());
    std::stringstream ss;
    ss << in.rdbuf();
    auto src = ss.str();
    RTF_ASSERT(src.find("lrs.first_restream_a_pts = restream_sound_base(pts * 1000000, skew_at_set, lrs.first_restream_v_pts);") != std::string::npos);
    RTF_ASSERT(src.find("lrs.first_restream_a_dts = restream_sound_base(pts * 1000000, skew_at_set, lrs.first_restream_v_dts);") != std::string::npos);
    RTF_ASSERT(src.find("fc.gst_pts = restream_sound_time(pts * 1000000, lrs.first_restream_a_pts, skew);") != std::string::npos);
    RTF_ASSERT(src.find("fc.gst_dts = restream_sound_time(pts * 1000000, lrs.first_restream_a_dts, skew);") != std::string::npos);

    // The sound comes on a thread of its own and reads the picture's start once it sees live_restream_key_sent, so that
    // is set after every one of those times, both for a viewer that gets the kept pictures and for one that waits for a
    // key frame. Before them, its sound would be late by the whole time the camera has been connected.
    const auto post = src.find("void r_live_video_fanout::post(");
    RTF_ASSERT(post != std::string::npos);
    const auto fanout = src.substr(post, src.find("\n}\n", post) - post);
    const std::string sent = "live_restream_key_sent = true;", v_pts = "lrs.first_restream_v_pts = ", v_dts = "lrs.first_restream_v_dts = ";
    size_t from = 0;
    for(int path = 0; path < 2; ++path)
    {
        const auto at = fanout.find(sent, from);
        RTF_ASSERT(at != std::string::npos);
        const auto p = fanout.find(v_pts, from), d = fanout.find(v_dts, from);
        RTF_ASSERT(p < at && d < at);
        from = at + 1;
    }
    RTF_ASSERT(fanout.find(sent, from) == std::string::npos && fanout.find(v_pts, from) == std::string::npos && fanout.find(v_dts, from) == std::string::npos);
    RTF_ASSERT((std::is_same<decltype(live_restreaming_state::live_restream_key_sent), std::atomic<bool>>::value));
}

void test_r_recording_context::test_the_live_address_isnt_made_again_after_its_end()
{
    // The wiring, read from the source (see above why): the destructor closes the address before it takes it away, and
    // while the source still runs. A picture or a sound that comes in between would make it again, for a context that is
    // about to be gone. All three places that make it ask first, under the same lock.
    std::ifstream in(std::string(R_VSS_SOURCE_DIR) + "/r_recording_context.cpp");
    RTF_ASSERT(in.good());
    std::stringstream ss;
    ss << in.rdbuf();
    auto src = ss.str();
    auto end = src.find("r_recording_context::~r_recording_context() noexcept");
    RTF_ASSERT(end != std::string::npos);
    auto lock = src.find("std::lock_guard<std::mutex> g(_restream_mount_lock);", end);
    auto closed = src.find("_restream_closed = true;", end);
    auto removed = src.find("_sk->remove_restream_mount(_restream_mount_path);", end);
    auto stopped = src.find("_source.stop();", end);
    for(auto at : {lock, closed, removed, stopped})
        RTF_ASSERT(at != std::string::npos);
    RTF_ASSERT(lock < closed && closed < removed && removed < stopped);

    // The first picture of a camera without sound makes it there and then.
    auto without = src.find("if(!this->_has_audio)", src.find("_source.set_video_sample_cb("));
    auto locked_there = src.find("std::lock_guard<std::mutex> g(_restream_mount_lock);", without);
    auto asked_there = src.find("if(!_restream_closed)", without);
    auto made_there = src.find("this->_sk->add_restream_mount(", without);
    RTF_ASSERT(without != std::string::npos && made_there != std::string::npos);
    RTF_ASSERT(locked_there < asked_there && asked_there < made_there && made_there < src.find("_ts_discipline.video_frame(", without));

    // Each picture of a camera that announces sound asks, and each sound packet that isn't left out (route_audio_sample).
    auto sound_cb = src.find("_source.set_audio_sample_cb([this](");
    auto picture_cb = src.find("_source.set_video_sample_cb(", sound_cb);
    auto prepare = src.find("sinks.prepare = [&]() {", sound_cb);
    auto by_sound = src.find("this->_offer_restream_for_sound(sc);", prepare);
    auto by_picture = src.find("            if(_has_audio)\n                _offer_restream_for_picture(sc, steady_ms);", picture_cb);
    for(auto at : {sound_cb, picture_cb, prepare, by_sound, by_picture})
        RTF_ASSERT(at != std::string::npos);
    RTF_ASSERT(by_sound < src.find("sinks.store = [&]", prepare));
    RTF_ASSERT(by_picture < src.find("_source.set_sdp_media_cb(", picture_cb));

    for(auto maker : {"void r_recording_context::_offer_restream_for_picture(", "void r_recording_context::_offer_restream_for_sound("})
    {
        auto at = src.find(maker);
        RTF_ASSERT(at != std::string::npos);
        auto locked = src.find("std::lock_guard<std::mutex> g(_restream_mount_lock);", at);
        auto asked = src.find("|| _restream_closed)", at);
        auto made = src.find("_sk->add_restream_mount(", at);
        RTF_ASSERT(locked < asked && asked < made && made < src.find("\n}\n", at));
    }
}

void test_r_recording_context::test_nothing_written_yet_isnt_up_to_now()
{
    const int64_t now = 1800000000000;
    // Video arrives and none of it has been written since the recording was opened: not known, which isn't 0.
    RTF_ASSERT_EQUAL(recording_timeline_lag_ms(true, -1, now), (int64_t)-1);
    // From the first frame written on, how far the newest one trails the clock; one ahead of the clock doesn't trail it.
    RTF_ASSERT_EQUAL(recording_timeline_lag_ms(true, now, now), (int64_t)0);
    RTF_ASSERT_EQUAL(recording_timeline_lag_ms(true, now - 1500, now), (int64_t)1500);
    RTF_ASSERT_EQUAL(recording_timeline_lag_ms(true, now - 3600000, now), (int64_t)3600000);
    RTF_ASSERT_EQUAL(recording_timeline_lag_ms(true, now + 200, now), (int64_t)0);
    // No video has arrived: nothing to be behind with.
    RTF_ASSERT_EQUAL(recording_timeline_lag_ms(false, -1, now), (int64_t)0);

    // The wiring, read from the source like the tests above: the recording asks that, with what its file has written.
    std::ifstream in(std::string(R_VSS_SOURCE_DIR) + "/r_recording_context.cpp");
    RTF_ASSERT(in.good());
    std::stringstream ss;
    ss << in.rdbuf();
    RTF_ASSERT(ss.str().find("return recording_timeline_lag_ms(_got_first_video_sample, _storage_file.written_video_ts(),") != std::string::npos);
}
