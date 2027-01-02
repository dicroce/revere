#include "test_r_prune.h"
#include "r_vss/r_prune.h"
#include "r_disco/r_devices.h"
#include "r_storage/r_storage_file.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_storage/r_ring.h"
#include "r_vss/r_motion_engine.h"
#include "r_vss/r_query.h"
#include "r_utils/r_logger.h"
#include "nanots.h"
#include <algorithm>
#include <memory>
#include <set>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <thread>

using namespace r_vss;
using namespace r_disco;
using namespace r_storage;
using namespace r_utils;
using namespace std;
using namespace std::chrono;

REGISTER_TEST_FIXTURE(test_r_prune);

// A ring answers from when it was made (its first four bytes): here, as if that had been earlier.
static void _made_at(const string& ring, int64_t ms)
{
    fstream f(ring, ios::in | ios::out | ios::binary);
    const uint32_t made = (uint32_t)(ms / 1000);
    f.write(reinterpret_cast<const char*>(&made), sizeof(made));
}

namespace
{

const int64_t MINUTE = 60 * 1000;
const int64_t NOT_WRITTEN = INT64_MIN;

// A camera that recorded for six hours and keeps everything for one. Before that, by the minutes after it began: some
// video and sound without motion (0 and 200), and some with (47). All of it can go but that with motion.
struct old_camera
{
    string dir, recording, motion;
    int64_t base;
    unique_ptr<r_devices> devices;
    unique_ptr<r_prune> prune;
    mutex lines_lock;
    vector<string> lines;

    explicit old_camera(const string& name, int64_t motion_file_made = -1, bool detection = true) :
        dir((filesystem::temp_directory_path() / name).string()),
        recording((filesystem::path(dir) / "cam-1.nts").string()),
        motion((filesystem::path(dir) / "cam-1.mdb").string())
    {
        filesystem::remove_all(dir);
        filesystem::create_directories(dir);
        const int64_t now = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
        base = (now / 1000) * 1000 - 6 * 60 * MINUTE;
        r_storage_file::allocate(recording, 65536, 20);
        {
            r_storage_file sf(recording);
            r_nullable<string> params;
            params.set_value(string("params"));
            vector<uint8_t> frame(64, 0x11);
            for(int64_t at : {0, 47, 200, 330})
                for(auto type : {R_STORAGE_MEDIA_TYPE_VIDEO, R_STORAGE_MEDIA_TYPE_AUDIO})
                {
                    auto wc = sf.create_write_context(type == R_STORAGE_MEDIA_TYPE_VIDEO ? "h264" : "pcma", params, type);
                    sf.write_frame(wc, type, frame.data(), frame.size(), true, base + at * MINUTE, 0);
                    sf.write_frame(wc, type, frame.data(), frame.size(), true, base + (at + 5) * MINUTE, 5 * MINUTE);
                }
        }
        r_ring::allocate(motion, RING_MOTION_FLAG_SIZE, 8 * 60 * 60);
        _made_at(motion, motion_file_made == NOT_WRITTEN ? 0 : base + motion_file_made * MINUTE);
        {
            r_ring ring(motion, RING_MOTION_FLAG_SIZE);
            const uint8_t moving = 1;
            const auto at = system_clock::time_point(milliseconds(base + 49 * MINUTE));
            ring.write_range(at, at + seconds(5), &moving);
        }

        devices = make_unique<r_devices>(dir);
        devices->start();
        r_stream_config sc;
        sc.id = "cam-1";
        sc.ipv4 = "10.0.0.5";
        sc.rtsp_url = "rtsp://10.0.0.5/stream1";
        devices->insert_or_update_devices({{sc, hash_stream_config(sc)}});
        auto camera = devices->get_camera_by_id("cam-1").value();
        camera.state = "assigned";
        camera.record_file_path.set_value(recording);
        camera.motion_detection_file_path.set_value(motion);
        camera.do_motion_detection.set_value(detection);
        camera.do_motion_pruning.set_value(true);
        camera.min_continuous_recording_hours.set_value(1);
        devices->save_camera(camera);
        r_logger::set_log_callback([this](r_logger::LOG_LEVEL, const string& line) { lock_guard<mutex> g(lines_lock); lines.push_back(line); });
        prune = make_unique<r_prune>(dir, *devices, milliseconds(500));
    }
    ~old_camera()
    {
        prune.reset();
        r_logger::clear_log_callback();
        devices->stop();
        devices.reset();
        error_code ec;
        filesystem::remove_all(dir, ec);
    }

    // The minutes at which something of the stream is still there.
    set<int64_t> left(const string& stream) const
    {
        set<int64_t> minutes;
        nanots_iterator it(recording, stream);
        for(; it.valid(); ++it)
            minutes.insert(((int64_t)it->timestamp - base) / MINUTE / 10 * 10);
        return minutes;
    }
    bool all_there() const
    {
        const set<int64_t> all {0, 40, 50, 200, 330};
        return left("video") == all && left("audio") == all;
    }
    // Until only this is left of both, for 40 s at most.
    bool becomes(const set<int64_t>& minutes) const
    {
        for(int i = 0; i < 400; ++i, this_thread::sleep_for(milliseconds(100)))
            if(left("video") == minutes && left("audio") == minutes)
                return true;
        for(const char* stream : {"video", "audio"})
        {
            printf("still there of the %s:", stream);
            for(auto minute : left(stream))
                printf(" %lld", (long long)minute);
            printf("\n");
        }
        return false;
    }
    size_t said(const string& what)
    {
        lock_guard<mutex> g(lines_lock);
        return count_if(lines.begin(), lines.end(), [&](const string& l) { return l.find(what) != string::npos; });
    }
};

}

// A camera whose files are being moved is left alone until that's done.
void test_r_prune::test_nothing_goes_while_a_camera_is_held()
{
    old_camera camera("r_prune_held");
    RTF_ASSERT(camera.prune->hold("cam-1", seconds(5)));
    camera.prune->start();
    this_thread::sleep_for(seconds(6));
    RTF_ASSERT(camera.all_there());
    camera.prune->release("cam-1");
    RTF_ASSERT(camera.becomes({40, 50, 330}));
    camera.prune->stop();
}

// Pruning starts at the oldest frame of either stream. A stream's blocks are freed only when a whole block lies in a
// pruned span, so a start taken from the video would pass over audio blocks older than it, for good.
void test_r_prune::test_frees_audio_older_than_the_oldest_video()
{
    const auto dir = (filesystem::temp_directory_path() / "r_prune_test").string();
    filesystem::remove_all(dir);
    filesystem::create_directories(dir);
    const auto recording = (filesystem::path(dir) / "cam-1.nts").string();

    // A second of audio from three hours ago, and video from twenty minutes after it; no motion in either.
    const int64_t base = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count() - 3 * 3600 * 1000;
    const int64_t video_from = base + 20 * 60 * 1000;
    r_storage_file::allocate(recording, 65536, 10);
    {
        r_storage_file sf(recording);
        r_nullable<string> params;
        params.set_value(string("params"));
        vector<uint8_t> frame(64, 0x11);
        auto awc = sf.create_write_context("pcma", params, R_STORAGE_MEDIA_TYPE_AUDIO);
        for(int i = 0; i < 50; ++i)
            sf.write_frame(awc, R_STORAGE_MEDIA_TYPE_AUDIO, frame.data(), frame.size(), true, base + i * 20, i * 20);
        auto vwc = sf.create_write_context("h264", params, R_STORAGE_MEDIA_TYPE_VIDEO);
        for(int i = 0; i < 30; ++i)
            sf.write_frame(vwc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), i == 0, video_from + i * 33, i * 33);
    }
    {
        r_storage_file_reader sfr(recording);
        RTF_ASSERT(sfr.first_ts().value() == video_from);
        RTF_ASSERT(sfr.oldest_media_ts().value() == base);
    }
    const auto motion = (filesystem::path(dir) / "cam-1.mdb").string();
    r_ring::allocate(motion, r_vss::RING_MOTION_FLAG_SIZE, 8 * 60 * 60);
    _made_at(motion, base - 60 * 1000);

    {
        r_devices devices(dir);
        devices.start();
        r_stream_config sc;
        sc.id = "cam-1";
        sc.ipv4 = "10.0.0.5";
        sc.rtsp_url = "rtsp://10.0.0.5/stream1";
        devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
        auto camera = devices.get_camera_by_id("cam-1").value();
        camera.state = "assigned";
        camera.record_file_path.set_value(recording);
        camera.motion_detection_file_path.set_value(motion);
        camera.do_motion_detection.set_value(true);
        camera.do_motion_pruning.set_value(true);
        camera.min_continuous_recording_hours.set_value(1);
        devices.save_camera(camera);

        r_prune prune(dir, devices);
        prune.start();
        // A span of 15 minutes a second: the audio's, then the video's.
        bool freed = false;
        for(int i = 0; i < 150 && !freed; ++i)
        {
            this_thread::sleep_for(milliseconds(100));
            freed = r_storage_file_reader(recording).oldest_media_ts().is_null();
        }
        prune.stop();
        devices.stop();
        RTF_ASSERT(freed);
    }

    filesystem::remove_all(dir);
}

// An audio block lasts about an hour, longer than the span pruning frees at a time.
void test_r_prune::test_frees_long_audio_blocks_without_motion()
{
    const auto dir = (filesystem::temp_directory_path() / "r_prune_audio_test").string();
    filesystem::remove_all(dir);
    filesystem::create_directories(dir);
    const auto recording = (filesystem::path(dir) / "cam-1.nts").string();
    const auto motion = (filesystem::path(dir) / "cam-1.mdb").string();

    const int64_t now = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
    const int64_t minute = 60 * 1000;
    const int64_t base = (now / 1000) * 1000 - 6 * 60 * minute;
    // Audio blocks of two frames each, by the minutes after base they start and end.
    const int64_t before_video = base;                     // 0-20, with motion, all before the first video
    const int64_t quiet = base + 40 * minute;              // 40-80, no motion
    const int64_t with_motion = base + 90 * minute;        // 90-130, motion at 110
    const int64_t recent = now - 90 * minute;              // ends after the cutoff, an hour ago

    r_storage_file::allocate(recording, 65536, 10);
    {
        r_storage_file sf(recording);
        r_nullable<string> params;
        params.set_value(string("params"));
        vector<uint8_t> frame(64, 0x11);
        auto audio_block = [&](int64_t from, int64_t length){
            auto wc = sf.create_write_context("pcma", params, R_STORAGE_MEDIA_TYPE_AUDIO);
            sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_AUDIO, frame.data(), frame.size(), true, from, 0);
            sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_AUDIO, frame.data(), frame.size(), true, from + length, length);
        };
        auto video_block = [&](int64_t at){
            auto wc = sf.create_write_context("h264", params, R_STORAGE_MEDIA_TYPE_VIDEO);
            sf.write_frame(wc, R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), true, at, 0);
        };
        audio_block(before_video, 20 * minute);
        video_block(base + 30 * minute);
        audio_block(quiet, 40 * minute);
        audio_block(with_motion, 40 * minute);
        video_block(base + 110 * minute);
        audio_block(recent, 60 * minute);
    }

    r_ring::allocate(motion, r_vss::RING_MOTION_FLAG_SIZE, 8 * 60 * 60);
    _made_at(motion, base - 60 * 1000);
    {
        r_ring ring(motion, r_vss::RING_MOTION_FLAG_SIZE);
        const uint8_t none = 0, moving = 1;
        ring.write(system_clock::time_point(milliseconds(base)), &none);
        for(auto at : {base + 10 * minute, base + 110 * minute})
        {
            for(int s = 0; s < 5; ++s)
                ring.write(system_clock::time_point(milliseconds(at + s * 1000)), &moving);
            ring.write(system_clock::time_point(milliseconds(at + 5000)), &none);
        }
    }

    // Which of the blocks still have their first frame.
    auto audio_starts = [&](){
        set<int64_t> starts;
        nanots_iterator it(recording, "audio");
        for(; it.valid(); ++it)
            starts.insert(it->timestamp);
        return starts;
    };
    RTF_ASSERT(audio_starts().size() == 8);

    {
        r_devices devices(dir);
        devices.start();
        r_stream_config sc;
        sc.id = "cam-1";
        sc.ipv4 = "10.0.0.5";
        sc.rtsp_url = "rtsp://10.0.0.5/stream1";
        devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
        auto camera = devices.get_camera_by_id("cam-1").value();
        camera.state = "assigned";
        camera.record_file_path.set_value(recording);
        camera.motion_detection_file_path.set_value(motion);
        camera.do_motion_detection.set_value(true);
        camera.do_motion_pruning.set_value(true);
        camera.min_continuous_recording_hours.set_value(1);
        devices.save_camera(camera);

        r_prune prune(dir, devices);
        prune.start();
        for(int i = 0; i < 150 && audio_starts().count(quiet) != 0; ++i)
            this_thread::sleep_for(milliseconds(100));
        // And some more passes, which must leave the rest.
        this_thread::sleep_for(seconds(5));
        prune.stop();
        devices.stop();
    }

    auto left = audio_starts();
    RTF_ASSERT(left.count(before_video) == 0);
    RTF_ASSERT(left.count(quiet) == 0);
    RTF_ASSERT(left.count(with_motion) == 1);
    RTF_ASSERT(left.count(recent) == 1);

    filesystem::remove_all(dir);
}

// "It can't be read" isn't "there was no motion": nothing is deleted then, neither video nor sound, and it's said once.
void test_r_prune::test_nothing_goes_while_motion_cant_be_read()
{
    for(bool missing : {true, false})
    {
        old_camera c("r_prune_unreadable_test");
        RTF_ASSERT(c.all_there());
        filesystem::rename(c.motion, c.motion + ".away");
        if(!missing)
            filesystem::create_directory(c.motion);   // it's there, and can't be opened as a file
        c.prune->start();
        this_thread::sleep_for(seconds(5));
        RTF_ASSERT(c.all_there());
        RTF_ASSERT(c.said("can't be read, so none of its older video is deleted") == 1);

        // The file is back: what had no motion goes, and the rest stays.
        filesystem::remove(c.motion);
        filesystem::rename(c.motion + ".away", c.motion);
        RTF_ASSERT(c.becomes({40, 50, 330}));
        RTF_ASSERT(c.said("can be read again") == 1);
        c.prune->stop();
    }
}

// The file goes while older video is being looked through, a quarter of an hour of it a second. No stretch is passed over.
void test_r_prune::test_it_stops_and_goes_on_in_the_middle()
{
    old_camera c("r_prune_middle_test");
    c.prune->start();
    for(int i = 0; i < 200 && c.left("video").count(0) != 0; ++i)
        this_thread::sleep_for(milliseconds(50));
    RTF_ASSERT(c.left("video").count(0) == 0);
    // It's some 12 s from here to minute 200, which is long enough for a slow computer to take the file away.
    error_code ec;
    for(int i = 0; i < 100; ++i, this_thread::sleep_for(milliseconds(10)))   // on Windows not while it's being read
    {
        filesystem::rename(c.motion, c.motion + ".away", ec);
        if(!ec)
            break;
    }
    RTF_ASSERT(!ec);
    this_thread::sleep_for(seconds(18));   // longer than it would take to get there
    RTF_ASSERT(c.left("video") == set<int64_t>({40, 50, 200, 330}));
    filesystem::rename(c.motion + ".away", c.motion);
    RTF_ASSERT(c.becomes({40, 50, 330}));
    c.prune->stop();
}

// Motion detection was switched on later, half an hour after recording began: whether there was motion before, nobody knows.
void test_r_prune::test_video_from_before_the_motion_file_stays()
{
    old_camera c("r_prune_before_test", 30);
    c.prune->start();
    RTF_ASSERT(c.becomes({0, 40, 50, 330}));
    this_thread::sleep_for(seconds(3));
    RTF_ASSERT(c.left("video").count(0) == 1 && c.left("audio").count(0) == 1);
    c.prune->stop();
}

// The power went right after the motion file was made: it's there in full, but the time it was made is zero. It could be
// newer than the video, so nothing is deleted. The motion in it is still shown.
void test_r_prune::test_a_motion_file_that_doesnt_say_since_when()
{
    old_camera c("r_prune_not_written_test", NOT_WRITTEN);
    c.prune->start();
    this_thread::sleep_for(seconds(5));
    RTF_ASSERT(c.all_there());
    RTF_ASSERT(c.said("doesn't say when it was made") == 1);
    const auto at = [&](int64_t minute) { return system_clock::time_point(milliseconds(c.base + minute * MINUTE)); };
    RTF_ASSERT(query_get_motion_events(c.dir, *c.devices, "cam-1", at(0), at(60)).size() == 1);
    RTF_ASSERT_THROWS(query_get_known_motion(c.dir, *c.devices, "cam-1", at(0), at(60)), std::exception);
    c.prune->stop();
}

void test_r_prune::test_nothing_goes_without_motion_detection()
{
    old_camera c("r_prune_off_test", -1, false);
    c.prune->start();
    this_thread::sleep_for(seconds(4));
    RTF_ASSERT(c.all_there());
    c.prune->stop();
}

void test_r_prune::test_known_motion()
{
    old_camera c("r_prune_known_test", 30);
    const auto at = [&](int64_t minute) { return system_clock::time_point(milliseconds(c.base + minute * MINUTE)); };
    auto known = query_get_known_motion(c.dir, *c.devices, "cam-1", at(0), at(60));
    RTF_ASSERT(known.events.size() == 1 && known.events[0].start == at(49) && known.since == at(30));
    RTF_ASSERT(query_get_motion_events(c.dir, *c.devices, "cam-1", at(0), at(60)).size() == 1);
    filesystem::remove(c.motion);
    RTF_ASSERT_THROWS(query_get_known_motion(c.dir, *c.devices, "cam-1", at(0), at(60)), std::exception);
    // For showing it stays as it was.
    RTF_ASSERT(query_get_motion_events(c.dir, *c.devices, "cam-1", at(0), at(60)).empty());
}
