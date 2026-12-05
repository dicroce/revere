#include "test_r_prune.h"
#include "r_vss/r_prune.h"
#include "r_disco/r_devices.h"
#include "r_storage/r_storage_file.h"
#include "r_storage/r_storage_file_reader.h"
#include <chrono>
#include <filesystem>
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
