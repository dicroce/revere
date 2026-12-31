#include "test_r_restream_mount.h"
#include <gst/gst.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/rtsp-server/rtsp-server.h>
#include "r_av/r_video_encoder.h"
#include "r_pipeline/r_gst_source.h"
#include "r_utils/r_socket.h"
#include "r_vss/r_live_restream_host.h"
#include "r_vss/r_stream_keeper.h"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using namespace std;
using namespace r_vss;
using namespace r_utils;
using r_pipeline::r_encoding;

REGISTER_TEST_FIXTURE(test_r_restream_mount);

void test_r_restream_mount::setup()
{
    r_pipeline::gstreamer_init();
}

void test_r_restream_mount::test_url()
{
    RTF_ASSERT(restream_url("127.0.0.1", 8554, "Street View", "revere", "s3cret") == "rtsp://revere:s3cret@127.0.0.1:8554/Street_View");
    RTF_ASSERT(restream_url("192.168.1.20", 8554, "Front") == "rtsp://192.168.1.20:8554/Front");
    // The reserved "camera/" prefix is kept clear, as the mount is (friendly_mount_path).
    RTF_ASSERT(restream_url("127.0.0.1", 8554, "camera") == "rtsp://127.0.0.1:8554/camera_");
}

// The path gst-rtsp-server takes from a request for url, as it does on DESCRIBE.
static string _requested_path(GstRTSPMountPoints* mounts, const string& url)
{
    GstRTSPUrl* u = nullptr;
    if(gst_rtsp_url_parse(url.c_str(), &u) != GST_RTSP_OK || !u)
        return string();
    auto p = gst_rtsp_mount_points_make_path(mounts, u);
    gst_rtsp_url_free(u);
    string path = p ? p : "";
    g_free(p);
    return path;
}

// Whether a request for url finds the factory mounted for the camera, by the server's own lookup (an exact match:
// a shorter mount matching a prefix doesn't count).
static bool _reaches(GstRTSPMountPoints* mounts, GstRTSPMediaFactory* factory, const string& url)
{
    auto path = _requested_path(mounts, url);
    if(path.empty())
        return false;
    gint matched = 0;
    auto found = gst_rtsp_mount_points_match(mounts, path.c_str(), &matched);
    bool same = found == factory && matched == (gint)path.size();
    if(found)
        g_object_unref(found);
    return same;
}

void test_r_restream_mount::test_url_reaches_the_mount()
{
    // The camera's mount at its friendly name's path, as the stream keeper adds it, and the URL the UI copies.
    const string name = "Street View";
    auto mounts = gst_rtsp_mount_points_new();
    auto factory = gst_rtsp_media_factory_new();
    g_object_ref(factory);   // add_factory takes one reference; the test keeps its own
    gst_rtsp_mount_points_add_factory(mounts, friendly_mount_path(name).c_str(), factory);

    RTF_ASSERT(_reaches(mounts, factory, restream_url("127.0.0.1", 8554, name, "revere", "s3cret")));

    // The URL as it was built before, from the raw name: no such mount, so a 404.
    RTF_ASSERT(!_reaches(mounts, factory, "rtsp://revere:s3cret@127.0.0.1:8554/Street View"));
    RTF_ASSERT(!_reaches(mounts, factory, "rtsp://revere:s3cret@127.0.0.1:8554/Street%20View"));

    g_object_unref(factory);
    g_object_unref(mounts);
}

// Ten pictures, the first a key frame with its parameter sets, as a camera sends them.
static vector<vector<uint8_t>> _camera_pictures()
{
    const uint16_t w = 160, h = 120;
    r_av::r_video_encoder enc(AV_CODEC_ID_H264, 200000, w, h, AVRational{10, 1}, AV_PIX_FMT_YUV420P, 0, 10,
                              AV_PROFILE_H264_HIGH, 41, "veryfast", "zerolatency");
    vector<vector<uint8_t>> pictures;
    for(int i = 0; i < 10; ++i)
    {
        vector<uint8_t> yuv((size_t)w * h * 3 / 2, (uint8_t)(60 + i * 10));
        enc.attach_buffer(yuv.data(), yuv.size(), i);
        while(enc.encode() == r_av::R_CODEC_STATE_HAS_OUTPUT)
        {
            auto pi = enc.get();
            auto au = pi.key ? enc.get_extradata() : vector<uint8_t>();
            au.insert(au.end(), pi.data, pi.data + pi.size);
            pictures.push_back(au);
        }
    }
    return pictures;
}

// A server of its own that serves the live restream's launch strings, for a camera with ten pictures a second and a
// sound that can be quiet: its appsrc then waits for data, as the restream's does (restream_feed).
class _camera_server final
{
public:
    _camera_server() : _pictures(_camera_pictures()), _port(RTF_NEXT_PORT()), _server(gst_rtsp_server_new()), _ctx(g_main_context_new()), _loop(g_main_loop_new(_ctx, FALSE))
    {
        gst_rtsp_server_set_address(_server, "127.0.0.1");
        gst_rtsp_server_set_service(_server, to_string(_port).c_str());
        _source_id = gst_rtsp_server_attach(_server, _ctx);
        _th = thread([this](){ g_main_loop_run(_loop); });
    }
    ~_camera_server()
    {
        g_list_free(gst_rtsp_server_client_filter(_server, [](GstRTSPServer*, GstRTSPClient*, gpointer){ return GST_RTSP_FILTER_REMOVE; }, nullptr));
        g_main_loop_quit(_loop);
        _th.join();
        if(auto src = g_main_context_find_source_by_id(_ctx, _source_id))
            g_source_destroy(src);
        g_main_loop_unref(_loop);
        g_main_context_unref(_ctx);
        g_object_unref(_server);
    }

    atomic<bool> sound {true};

    // What the stream keeper does for r_restream_offer: mounts the camera (again), with its sound or without.
    void offer(bool with_sound)
    {
        auto audio = with_sound ? r_nullable<r_encoding>(r_encoding::PCMU_ENCODING) : r_nullable<r_encoding>();
        auto factory = gst_rtsp_media_factory_new();
        gst_rtsp_media_factory_set_launch(factory, r_stream_keeper::create_restream_launch_string(r_encoding::H264_ENCODING, 96, audio, 0).c_str());
        g_signal_connect(factory, "media-configure", (GCallback)_configure, this);
        auto mounts = gst_rtsp_server_get_mount_points(_server);
        add_factory_at_both(mounts, factory, "/cam", "/camera/1");
        g_object_unref(mounts);
    }

    string url(const string& path) const { return "rtsp://127.0.0.1:" + to_string(_port) + path; }

    // The answer to a new viewer's DESCRIBE, head and SDP: empty when none comes in time.
    string describe(const string& path, uint64_t timeout_ms) const
    {
        r_socket sok;
        sok.connect("127.0.0.1", _port);
        const string req = "DESCRIBE " + url(path) + " RTSP/1.0\r\nCSeq: 1\r\nAccept: application/sdp\r\n\r\n";
        uint64_t left = 5000;
        r_networking::r_send(sok, req.data(), req.size(), left);
        string answer;
        size_t whole = string::npos;
        left = timeout_ms;
        while(answer.size() < whole && sok.wait_till_recv_wont_block(left))
        {
            char b[4096];
            auto n = sok.recv(b, sizeof(b));
            if(n <= 0)
                break;
            answer.append(b, (size_t)n);
            auto head = answer.find("\r\n\r\n");
            auto length = answer.find("Content-Length: ");
            if(head != string::npos)
                whole = head + 4 + (length < head ? (size_t)atoi(answer.c_str() + length + 16) : 0);
        }
        return answer;
    }

private:
    static void _configure(GstRTSPMediaFactory*, GstRTSPMedia* media, _camera_server* self)
    {
        auto element = gst_rtsp_media_get_element(media);
        for(auto what : {make_pair("videosrc", "video/x-h264,stream-format=byte-stream,alignment=au"), make_pair("audiosrc", "audio/x-mulaw,rate=8000,channels=1")})
        {
            auto src = gst_bin_get_by_name_recurse_up(GST_BIN(element), what.first);
            if(!src)
                continue;
            auto caps = gst_caps_from_string(what.second);
            gst_util_set_object_arg(G_OBJECT(src), "format", "time");
            g_object_set(G_OBJECT(src), "caps", caps, "is-live", TRUE, NULL);
            gst_caps_unref(caps);
            g_signal_connect(src, "need-data", (GCallback)(string(what.first) == "videosrc" ? _need_picture : _need_sound), self);
            gst_object_unref(src);
        }
        gst_object_unref(element);
    }

    // How many buffers this source has had, counting this one.
    static int64_t _count(GstElement* src)
    {
        auto n = GPOINTER_TO_SIZE(g_object_get_data(G_OBJECT(src), "n"));
        g_object_set_data(G_OBJECT(src), "n", GSIZE_TO_POINTER(n + 1));
        return (int64_t)n;
    }
    static void _push(GstElement* src, const vector<uint8_t>& data, int64_t pts_ns)
    {
        auto buf = gst_buffer_new_memdup(data.data(), data.size());
        GST_BUFFER_PTS(buf) = GST_BUFFER_DTS(buf) = (GstClockTime)pts_ns;
        gst_app_src_push_buffer(GST_APP_SRC(src), buf);   // takes buf
    }
    static void _need_picture(GstElement* src, guint, _camera_server* self)
    {
        this_thread::sleep_for(chrono::milliseconds(100));
        const auto n = _count(src);
        _push(src, self->_pictures[(size_t)n % self->_pictures.size()], n * 100000000);
    }
    static void _need_sound(GstElement* src, guint, _camera_server* self)
    {
        auto pad = gst_element_get_static_pad(src, "src");
        do
            this_thread::sleep_for(chrono::milliseconds(100));
        while(!self->sound && !GST_PAD_IS_FLUSHING(pad));
        gst_object_unref(pad);
        _push(src, vector<uint8_t>(800, 0xff), _count(src) * 100000000);
    }

    const vector<vector<uint8_t>> _pictures;
    int _port;
    GstRTSPServer* _server;
    GMainContext* _ctx;
    GMainLoop* _loop;
    guint _source_id {0};
    thread _th;
};

// Why the picture is offered alone while the sound is quiet (r_restream_offer).
void test_r_restream_mount::test_a_quiet_sound_and_the_picture()
{
    // With its sound running, a viewer gets both.
    {
        _camera_server camera;
        camera.offer(true);
        auto answer = camera.describe("/cam", 10000);
        RTF_ASSERT(answer.find("RTSP/1.0 200") == 0);
        RTF_ASSERT(answer.find("m=video") != string::npos && answer.find("m=audio") != string::npos);
    }
    // The same while the sound is quiet: no answer, though there are pictures.
    {
        _camera_server camera;
        camera.sound = false;
        camera.offer(true);
        RTF_ASSERT(camera.describe("/cam", 3000).empty());
    }
    // The picture alone in its place: an answer at once, at both addresses.
    {
        _camera_server camera;
        camera.sound = false;
        camera.offer(true);
        camera.offer(false);
        for(auto path : {"/cam", "/camera/1"})
        {
            auto answer = camera.describe(path, 10000);
            RTF_ASSERT(answer.find("RTSP/1.0 200") == 0);
            RTF_ASSERT(answer.find("m=video") != string::npos && answer.find("m=audio") == string::npos);
        }
    }
}

// The sound stops and comes back under a viewer who has both: their picture goes on through both changes of the mount,
// and new viewers get what is offered then.
void test_r_restream_mount::test_a_viewer_stays_when_the_mount_changes()
{
    _camera_server camera;
    camera.offer(true);

    GError* err = nullptr;
    auto viewer = gst_parse_launch(("rtspsrc name=s protocols=tcp latency=0 location=" + camera.url("/cam") +
        " s. ! application/x-rtp,media=video ! rtph264depay ! appsink name=pictures sync=false"
        " s. ! application/x-rtp,media=audio ! appsink name=sounds sync=false max-buffers=5 drop=true").c_str(), &err);
    if(err)
        g_error_free(err);
    RTF_ASSERT(viewer != nullptr);
    auto pictures = gst_bin_get_by_name(GST_BIN(viewer), "pictures");
    auto sounds = gst_bin_get_by_name(GST_BIN(viewer), "sounds");
    gst_element_set_state(viewer, GST_STATE_PLAYING);
    auto get = [](GstElement* from, int n) {
        int got = 0;
        while(got < n)
        {
            auto s = gst_app_sink_try_pull_sample(GST_APP_SINK(from), 10 * GST_SECOND);
            if(!s)
                break;
            gst_sample_unref(s);
            ++got;
        }
        return got;
    };
    const int at_first = get(pictures, 5), heard = get(sounds, 3);

    camera.sound = false;
    camera.offer(false);
    const int in_the_quiet = get(pictures, 30);     // 3 s, more than was on its way already
    const auto quiet = camera.describe("/cam", 10000);

    camera.sound = true;
    camera.offer(true);
    get(sounds, 5);                                 // what it still held from before
    const int heard_again = get(sounds, 5);
    const int afterwards = get(pictures, 30);
    const auto again = camera.describe("/cam", 10000);

    gst_element_set_state(viewer, GST_STATE_NULL);
    gst_object_unref(pictures);
    gst_object_unref(sounds);
    gst_object_unref(viewer);
    RTF_ASSERT(at_first == 5 && heard == 3);
    RTF_ASSERT(in_the_quiet == 30);
    RTF_ASSERT(quiet.find("m=video") != string::npos && quiet.find("m=audio") == string::npos);
    RTF_ASSERT(heard_again == 5 && afterwards == 30);
    RTF_ASSERT(again.find("m=video") != string::npos && again.find("m=audio") != string::npos);
}
