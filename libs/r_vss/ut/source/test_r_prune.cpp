#include "test_r_prune.h"
#include "r_vss/r_prune.h"
#include "r_disco/r_devices.h"
#include "r_storage/r_storage_file.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_storage/r_ring.h"
#include "r_vss/r_motion_engine.h"
#include "nanots.h"
#include <set>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace r_vss;
using namespace r_disco;
using namespace r_storage;
using namespace r_utils;
using namespace std;
using namespace std::chrono;

REGISTER_TEST_FIXTURE(test_r_prune);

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
    // A ring answers from when it was made (its first four bytes), so make it as old as the recording.
    {
        fstream f(motion, ios::in | ios::out | ios::binary);
        const uint32_t made = (uint32_t)(base / 1000 - 60);
        f.write(reinterpret_cast<const char*>(&made), sizeof(made));
    }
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
