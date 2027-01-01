
#include "test_r_pipeline.h"
#include "utils.h"
#include "bad_guy.h"
#include "stream_probe_clips.h"
#include "r_pipeline/r_gst_source.h"
#include "r_pipeline/r_arg.h"
#include "r_pipeline/r_stream_info.h"
#include "r_fakey/r_fake_camera.h"
#include "r_utils/r_file.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_work_q.h"
#include "r_utils/r_std_utils.h"
#include "r_utils/r_socket.h"

#include <sys/types.h>
#include <thread>
#include <atomic>
#include <mutex>
#include <vector>
#include <functional>
#include <algorithm>
#include <iterator>
#include <chrono>
#include "r_utils/r_macro.h"
R_THIRD_PARTY_HEADERS_BEGIN
#include <gst/gst.h>
R_THIRD_PARTY_HEADERS_END

using namespace std;
using namespace std::chrono;
using namespace r_pipeline;
using namespace r_fakey;
using namespace r_utils;

REGISTER_TEST_FIXTURE(test_r_pipeline);

void test_r_pipeline::setup()
{
    r_pipeline::gstreamer_init();
}

void test_r_pipeline::teardown()
{
}

void test_r_pipeline::test_plugin_path_splits_at_the_platforms_separator()
{
    // Windows: ';', and the ':' after a drive stays in its path (a split at ':' gave "C" and "\revere\...").
    auto windows = gst_search_path_dirs("C:\\revere\\gstreamer_plugins;D:\\more plugins;;", ';');
    RTF_ASSERT(windows.size() == 2);
    RTF_ASSERT(windows[0] == "C:\\revere\\gstreamer_plugins");
    RTF_ASSERT(windows[1] == "D:\\more plugins");

    // Elsewhere: ':'.
    auto posix = gst_search_path_dirs("/opt/revere/gstreamer_plugins::/usr/lib/gstreamer-1.0:", ':');
    RTF_ASSERT(posix.size() == 2);
    RTF_ASSERT(posix[0] == "/opt/revere/gstreamer_plugins");
    RTF_ASSERT(posix[1] == "/usr/lib/gstreamer-1.0");

    RTF_ASSERT(gst_search_path_dirs("", ':').empty());
    RTF_ASSERT(gst_search_path_dirs("/one", ':') == vector<string>{"/one"});

    // gstreamer_init splits at GLib's separator, which is ';' on Windows.
#ifdef IS_WINDOWS
    RTF_ASSERT(G_SEARCHPATH_SEPARATOR == ';');
#else
    RTF_ASSERT(G_SEARCHPATH_SEPARATOR == ':');
#endif
}

void test_r_pipeline::test_stream_info_get_video_codec_framerate()
{
    // As build_video_codec_params writes it.
    auto fr = get_video_codec_framerate("sprop-parameter-sets=Z2QACqzZRifmwFqAgICgAAB9IAAXcAHiRLLA,aOvjyyLA,sc_framerate=15.000000");
    RTF_ASSERT(!fr.is_null());
    RTF_ASSERT(fr.value() == 15.0f);

    // As the recording context writes it (", " separators, other attributes around it).
    fr = get_video_codec_framerate("packetization-mode=1, encoded_video_sample_caps=dmlkZW8=, sc_framerate=29.97, sprop-parameter-sets=Z2QACqzZ,aOvjyyLA");
    RTF_ASSERT(!fr.is_null());
    RTF_ASSERT(fr.value() > 29.96f && fr.value() < 29.98f);

    // Missing, empty, non-numeric or non-positive: null.
    RTF_ASSERT(get_video_codec_framerate("sprop-parameter-sets=Z2QACqzZ,aOvjyyLA").is_null());
    RTF_ASSERT(get_video_codec_framerate("").is_null());
    RTF_ASSERT(get_video_codec_framerate("sc_framerate=abc").is_null());
    RTF_ASSERT(get_video_codec_framerate("sc_framerate=0").is_null());
    RTF_ASSERT(get_video_codec_framerate("sc_framerate=").is_null());
}

void test_r_pipeline::test_gst_source_h264_aac()
{
    printf("test_gst_source_h264_aac\n");
    int port = RTF_NEXT_PORT();

    // Skipped without FAKEY_ROOT (no media to serve). Checked before the main loop's thread starts: returning with it
    // still joinable ended the whole run (std::terminate), so none of the tests after this one ran.
    auto fc = _create_fc(port);
    if(!fc)
        return;

    GMainLoop *loop = g_main_loop_new(nullptr, FALSE);
    std::thread loopThread([&] {
        g_main_loop_run(loop);
    });

    auto fct = thread([&](){
        fc->start();
    });
    fct.detach();

    vector<r_arg> arguments;
    add_argument(arguments, "url", r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h264_aac_no_bf.mp4", port));

    bool got_audio = false, got_video = false;

    r_gst_source src;
    src.set_args(arguments);
    src.set_video_sample_cb(
        [&](const sample_context&, const r_gst_buffer&, bool, int64_t){
            got_video = true;
        }
    );

    uint8_t audio_channels;
    uint32_t audio_sample_rate;
    src.set_audio_sample_cb(
        [&](const sample_context& ctx, const r_gst_buffer&, bool, int64_t){
            got_audio = true;
            audio_channels = ctx.audio_channels().value();
            audio_sample_rate = ctx.audio_sample_rate().value();
        }
    );

    bool got_ready = false;
    src.set_ready_cb([&](){
        got_ready = true;
    });

    src.play();

    // No "protocols" argument: rtspsrc gets TCP alone, never UDP first
    RTF_ASSERT(src.protocol_flags() == 0x00000004);

    std::this_thread::sleep_for(std::chrono::seconds(5));

    g_main_loop_quit(loop);
    loopThread.join();
    g_main_loop_unref(loop);

    src.stop();

    fc->quit();

    RTF_ASSERT(got_ready && got_audio && got_video);

    gst_deinit();
}

void test_r_pipeline::test_rtsp_protocol_flags()
{
    // GstRTSPLowerTrans: UDP 0x1, TCP 0x4, TLS 0x20
    RTF_ASSERT(string(RTSP_DEFAULT_PROTOCOLS) == "TCP");
    RTF_ASSERT(rtsp_protocol_flags(RTSP_DEFAULT_PROTOCOLS) == 0x00000004);
    RTF_ASSERT(rtsp_protocol_flags("UDP") == 0x00000001);
    RTF_ASSERT(rtsp_protocol_flags("tcp,udp") == 0x00000005);
    RTF_ASSERT(rtsp_protocol_flags("TCP,UDP,TLS") == 0x00000025);
    RTF_ASSERT(rtsp_protocol_flags("bogus") == 0);
}

void test_r_pipeline::test_rtsp_jitterbuffer_latency()
{
    gst_init(nullptr, nullptr);
    GstElement* rtspsrc = gst_element_factory_make("rtspsrc", nullptr);
    RTF_ASSERT(rtspsrc != nullptr);
    guint latency = 0;
    g_object_get(G_OBJECT(rtspsrc), "latency", &latency, NULL);
    RTF_ASSERT(latency == 2000); // GStreamer's default, what every camera had
    rtsp_set_jitterbuffer_latency(rtspsrc);
    g_object_get(G_OBJECT(rtspsrc), "latency", &latency, NULL);
    RTF_ASSERT(latency == (guint)RTSP_JITTERBUFFER_LATENCY_MS && latency == 200);
    gst_object_unref(rtspsrc);
}

void test_r_pipeline::test_rtsp_teardown_timeout()
{
    gst_init(nullptr, nullptr);
    GstElement* rtspsrc = gst_element_factory_make("rtspsrc", nullptr);
    RTF_ASSERT(rtspsrc != nullptr);
    guint64 timeout = 0;
    g_object_get(G_OBJECT(rtspsrc), "teardown-timeout", &timeout, NULL);
    RTF_ASSERT(timeout == 100000000ULL); // GStreamer's default: 100 ms to get the TEARDOWN out
    rtsp_set_teardown_timeout(rtspsrc);
    g_object_get(G_OBJECT(rtspsrc), "teardown-timeout", &timeout, NULL);
    RTF_ASSERT(timeout == RTSP_TEARDOWN_TIMEOUT_NS && timeout == 2000000000ULL);
    gst_object_unref(rtspsrc);
}

// A camera that answers over RTSP/TCP but sends no video, as one with its sessions stuck did. It writes down each
// request's method and session.
namespace
{
struct fake_silent_camera
{
    int port;
    std::mutex lock;
    vector<string> requests;
    std::atomic<bool> listening{false};
    std::atomic<bool> done{false};
    std::atomic<bool> mute{false};      // stops answering: a path that has died under a session
    std::atomic<bool> hang_up{false};   // closes the connection and stops listening: its RTSP server stopped
    std::thread th;

    explicit fake_silent_camera(int p) : port(p)
    {
        th = std::thread([this](){ _serve(); });
        while(!listening)
            std::this_thread::yield();
    }
    ~fake_silent_camera() { done = true; if(th.joinable()) th.join(); }

    bool saw(const string& method)
    {
        std::lock_guard<std::mutex> g(lock);
        return std::any_of(requests.begin(), requests.end(), [&](const string& r){ return r.rfind(method, 0) == 0; });
    }

    void _serve()
    {
        r_socket listener;
        listener.bind(port, "127.0.0.1");
        listener.listen();
        listening = true;
        uint64_t wait = 10000;
        if(!listener.wait_till_recv_wont_block(wait))
            return;
        auto conn = listener.accept();
        string buf;
        const string sdp = "v=0\r\no=- 0 0 IN IP4 127.0.0.1\r\ns=cam\r\nc=IN IP4 0.0.0.0\r\nt=0 0\r\n"
                           "m=video 0 RTP/AVP 96\r\na=rtpmap:96 H264/90000\r\na=fmtp:96 packetization-mode=1\r\na=control:track1\r\n";
        while(!done)
        {
            if(hang_up)
            {
                conn.close();
                return;
            }
            uint64_t millis = 200;
            if(!conn.wait_till_recv_wont_block(millis))
                continue;
            char chunk[4096];
            int n = conn.recv(chunk, sizeof(chunk));
            if(n <= 0)
                return;
            buf.append(chunk, n);
            size_t end;
            while((end = buf.find("\r\n\r\n")) != string::npos)
            {
                string head = buf.substr(0, end);
                buf.erase(0, end + 4);
                string method = head.substr(0, head.find(' '));
                auto header = [&](const string& name){
                    auto at = head.find("\r\n" + name + ":");
                    if(at == string::npos) return string();
                    at += name.size() + 3;
                    auto stop = head.find("\r\n", at);
                    return r_string_utils::strip(head.substr(at, stop == string::npos ? string::npos : stop - at));
                };
                {
                    std::lock_guard<std::mutex> g(lock);
                    requests.push_back(method + " " + header("Session"));
                }
                string extra, body;
                if(method == "OPTIONS")
                    extra = "Public: OPTIONS, DESCRIBE, SETUP, PLAY, TEARDOWN, GET_PARAMETER\r\n";
                else if(method == "DESCRIBE")
                {
                    body = sdp;
                    extra = r_string_utils::format("Content-Type: application/sdp\r\nContent-Base: rtsp://127.0.0.1:%d/x/\r\n", port);
                }
                else if(method == "SETUP")
                    extra = "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\nSession: S1;timeout=60\r\n";
                else
                    extra = "Session: S1\r\n";
                if(mute)
                    continue;
                auto reply = r_string_utils::format("RTSP/1.0 200 OK\r\nCSeq: %s\r\n%sContent-Length: %d\r\n\r\n",
                                                    header("CSeq").c_str(), extra.c_str(), (int)body.size()) + body;
                conn.send(reply.data(), reply.size());
            }
        }
    }
};
}

void test_r_pipeline::test_gst_source_stop_sends_teardown()
{
    // Stopping a stream tells the camera to end its session. A camera never told may hold the session, and some
    // refuse new ones until they're power cycled: TCP connects, then nothing.
    int port = RTF_NEXT_PORT();
    fake_silent_camera cam(port);

    vector<r_arg> arguments;
    add_argument(arguments, "url", r_string_utils::format("rtsp://127.0.0.1:%d/x", port));
    r_gst_source src;
    src.set_args(arguments);
    src.play();
    // 2 s to get the TEARDOWN out, not rtspsrc's 100 ms
    RTF_ASSERT(src.teardown_timeout_ns() == RTSP_TEARDOWN_TIMEOUT_NS);

    auto deadline = steady_clock::now() + seconds(10);
    while(!cam.saw("PLAY") && steady_clock::now() < deadline)
        std::this_thread::sleep_for(milliseconds(20));
    RTF_ASSERT(cam.saw("PLAY S1"));

    src.stop();

    deadline = steady_clock::now() + seconds(5);
    while(!cam.saw("TEARDOWN") && steady_clock::now() < deadline)
        std::this_thread::sleep_for(milliseconds(20));
    RTF_ASSERT(cam.saw("TEARDOWN S1"));
}

void test_r_pipeline::test_gst_source_stop_is_bounded_when_the_camera_stops_answering()
{
    // A state change that blocks (the TEARDOWN write on a connection that died under the session): stop() gives up
    // waiting after its bound and returns, and the change finishes on its own thread. The bound is 1 s here and the
    // change takes 4 s, so a stop() that waited for the change would take 4 s.
    int port = RTF_NEXT_PORT();
    fake_silent_camera cam(port);

    vector<r_arg> arguments;
    add_argument(arguments, "url", r_string_utils::format("rtsp://127.0.0.1:%d/x", port));
    r_gst_source src;
    src.set_args(arguments);
    src.play();

    auto deadline = steady_clock::now() + seconds(10);
    while(!cam.saw("PLAY") && steady_clock::now() < deadline)
        std::this_thread::sleep_for(milliseconds(20));
    RTF_ASSERT(cam.saw("PLAY S1"));

    set_stop_for_tests(milliseconds(1000), [](){ std::this_thread::sleep_for(seconds(4)); });
    auto began = steady_clock::now();
    src.stop();
    auto took = duration_cast<milliseconds>(steady_clock::now() - began);
    set_stop_for_tests(milliseconds(0), nullptr);

    RTF_ASSERT(took >= milliseconds(900));
    RTF_ASSERT(took < milliseconds(2500));

    // The change goes on after stop() returned: the TEARDOWN still reaches the camera.
    deadline = steady_clock::now() + seconds(10);
    while(!cam.saw("TEARDOWN") && steady_clock::now() < deadline)
        std::this_thread::sleep_for(milliseconds(50));
    RTF_ASSERT(cam.saw("TEARDOWN S1"));
}

// Waits up to `limit` for an ended callback; its reason, or empty.
static string _wait_for_end(std::mutex& m, string& why, std::chrono::milliseconds limit)
{
    auto deadline = steady_clock::now() + limit;
    while(steady_clock::now() < deadline)
    {
        {
            std::lock_guard<std::mutex> g(m);
            if(!why.empty())
                return why;
        }
        std::this_thread::sleep_for(milliseconds(20));
    }
    return string();
}

void test_r_pipeline::test_gst_source_reports_a_camera_that_hangs_up()
{
    // The camera's RTSP server closes the connection: reported at once, with no GLib main loop running (as in the
    // recorder), rather than noticed only after 20 s without video.
    int port = RTF_NEXT_PORT();
    fake_silent_camera cam(port);

    std::mutex m;
    string why;
    vector<r_arg> arguments;
    add_argument(arguments, "url", r_string_utils::format("rtsp://127.0.0.1:%d/x", port));
    r_gst_source src;
    src.set_args(arguments);
    src.set_ended_cb([&](const string& w){ std::lock_guard<std::mutex> g(m); why = w; });
    src.play();

    auto deadline = steady_clock::now() + seconds(10);
    while(!cam.saw("PLAY") && steady_clock::now() < deadline)
        std::this_thread::sleep_for(milliseconds(20));
    RTF_ASSERT(cam.saw("PLAY S1"));
    {
        std::lock_guard<std::mutex> g(m);
        RTF_ASSERT(why.empty());   // playing, nothing ended yet
    }

    cam.hang_up = true;
    RTF_ASSERT(!_wait_for_end(m, why, milliseconds(5000)).empty());
    src.stop();
}

void test_r_pipeline::test_gst_source_reports_a_refused_connection()
{
    // Nothing listens there (the camera's RTSP server is down): reported at once, so a restart that fails is tried
    // again on the restart backoff's terms instead of after 20 s.
    int port = RTF_NEXT_PORT();
    std::mutex m;
    string why;
    vector<r_arg> arguments;
    add_argument(arguments, "url", r_string_utils::format("rtsp://127.0.0.1:%d/x", port));
    r_gst_source src;
    src.set_args(arguments);
    src.set_ended_cb([&](const string& w){ std::lock_guard<std::mutex> g(m); why = w; });
    src.play();
    auto got = _wait_for_end(m, why, milliseconds(5000));
    RTF_ASSERT(got.rfind("the stream failed: ", 0) == 0);
    src.stop();
}

void test_r_pipeline::test_gst_source_reports_nothing_after_stop()
{
    // stop() switches the callback off before the pipeline goes. Its state change can run on after stop() returned
    // (a bounded stop) and the source is freed: here the camera hangs up during that change, while rtspsrc still
    // reads, and nothing is reported.
    int port = RTF_NEXT_PORT();
    fake_silent_camera cam(port);
    std::atomic<int> calls{0};
    {
        vector<r_arg> arguments;
        add_argument(arguments, "url", r_string_utils::format("rtsp://127.0.0.1:%d/x", port));
        r_gst_source src;
        src.set_args(arguments);
        src.set_ended_cb([&](const string&){ ++calls; });
        src.play();
        auto deadline = steady_clock::now() + seconds(10);
        while(!cam.saw("PLAY") && steady_clock::now() < deadline)
            std::this_thread::sleep_for(milliseconds(20));
        RTF_ASSERT(cam.saw("PLAY S1"));
        set_stop_for_tests(milliseconds(300), [&cam](){ cam.hang_up = true; std::this_thread::sleep_for(milliseconds(1500)); });
        src.stop();
    }
    std::this_thread::sleep_for(milliseconds(2500));
    set_stop_for_tests(milliseconds(0), nullptr);
    RTF_ASSERT(calls == 0);
}

void test_r_pipeline::test_gst_source_stop_lets_go_of_rtspsrc_handlers()
{
    // After stop() the source is no longer called back by rtspsrc: its handlers hold `this`, and a reply landing during a
    // state change that outlived stop() must not fire them into a source that is gone. Here the source is destroyed while
    // the state change is still blocked, and the camera answers afterwards.
    int port = RTF_NEXT_PORT();
    fake_silent_camera cam(port);

    {
        vector<r_arg> arguments;
        add_argument(arguments, "url", r_string_utils::format("rtsp://127.0.0.1:%d/x", port));
        auto src = std::make_unique<r_gst_source>();
        src->set_args(arguments);
        src->play();
        auto deadline = steady_clock::now() + seconds(10);
        while(!cam.saw("PLAY") && steady_clock::now() < deadline)
            std::this_thread::sleep_for(milliseconds(20));
        RTF_ASSERT(cam.saw("PLAY S1"));

        set_stop_for_tests(milliseconds(300), [](){ std::this_thread::sleep_for(seconds(2)); });
        src->stop();
        src.reset();
        set_stop_for_tests(milliseconds(0), nullptr);
    }
    // The state change finishes on its thread against the pipeline alone.
    std::this_thread::sleep_for(seconds(3));
    RTF_ASSERT(cam.saw("TEARDOWN S1"));
}

void test_r_pipeline::test_rtsp_probe_retry_over_udp()
{
    // Answered over TCP but no video: the camera won't stream over TCP
    RTF_ASSERT(rtsp_probe_retry_over_udp(true, false));
    // Video came: TCP works
    RTF_ASSERT(!rtsp_probe_retry_over_udp(true, true));
    // No answer: unreachable or wrong URL, UDP won't help
    RTF_ASSERT(!rtsp_probe_retry_over_udp(false, false));
}

void test_r_pipeline::test_gst_source_describes_what_it_plays_now()
{
    // One source, as in View: live, then a recording from the camera's other stream. The description of the first
    // stream used to stay for good, so whoever asked for the codec of the second was told the first one's.
    std::atomic<int> described {-1};

    r_gst_source src;
    src.set_video_sample_cb(
        [&](const sample_context& ctx, const r_gst_buffer&, bool, int64_t){
            auto media = ctx.sdp_media(VIDEO_MEDIA);
            described = media.rtpmaps.at(media.formats.front()).encoding;
        }
    );

    // Plays a clip of two seconds from a camera of its own and says what its frames were described as; -1 when none
    // came within 10 s.
    auto described_as = [&](const string& codec, const unsigned char* clip, size_t size) {
        const string file = "describes_what_it_plays." + codec;
        r_fs::write_file(clip, size, file);
        auto fc = make_shared<r_fake_camera>("/clip",
            "( filesrc location=" + file + " ! " + codec + "parse ! rtp" + codec + "pay name=pay0 pt=96 config-interval=-1 )", 0);
        thread([fc]() { fc->start(); }).detach();

        described = -1;
        vector<r_arg> arguments;
        add_argument(arguments, "url", r_string_utils::format("rtsp://127.0.0.1:%d/clip", fc->bound_port()));
        src.set_args(arguments);
        src.play();
        for(int i = 0; i < 100 && described == -1; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        src.stop();
        fc->quit();
        r_fs::remove_file(file);
        return described.load();
    };

    auto first = described_as("h265", sp_h265_b0_h265, sp_h265_b0_h265_len);
    auto second = described_as("h264", sp_h264_cb_h264, sp_h264_cb_h264_len);
    auto third = described_as("h265", sp_h265_b0_h265, sp_h265_b0_h265_len);

    RTF_ASSERT_EQUAL(first, (int)H265_ENCODING);
    RTF_ASSERT_EQUAL(second, (int)H264_ENCODING);
    RTF_ASSERT_EQUAL(third, (int)H265_ENCODING);
}

#if 0
void test_r_pipeline::test_gst_source_h265_aac()
{

    int port = RTF_NEXT_PORT();

    auto fc = _create_fc(port);
    if(!fc)
        return;

    auto fct = thread([&](){
        fc->start();
    });
    fct.detach();

    vector<r_arg> arguments;
    add_argument(arguments, "url", r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h265_aac.mp4", port));

    bool got_audio = false, got_video = false;

    r_gst_source src;
    src.set_args(arguments);
    src.set_video_sample_cb(
        [&](const sample_context& ctx, const r_gst_buffer& buffer, bool key, int64_t pts){
            got_video = true;
        }
    );
    src.set_audio_sample_cb(
        [&](const sample_context& ctx, const r_gst_buffer& buffer, bool key, int64_t pts){
            got_audio = true;
        }
    );

    bool got_ready = false;
    src.set_ready_cb([&](){
        got_ready = true;
    });

    src.play();

    std::this_thread::sleep_for(std::chrono::seconds(5));

    src.stop();

    fc->quit();

    RTF_ASSERT(got_ready && got_audio && got_video);
}

void test_r_pipeline::test_gst_source_h264_mulaw()
{
    int port = RTF_NEXT_PORT();

    auto fc = _create_fc(port);
    if(!fc)
        return;

    auto fct = thread([&](){
        fc->start();
    });
    fct.detach();

    vector<r_arg> arguments;
    add_argument(arguments, "url", r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h264_mulaw.mkv", port));

    bool got_audio = false, got_video = false;

    r_gst_source src;
    src.set_args(arguments);
    src.set_video_sample_cb(
        [&](const sample_context& ctx, const r_gst_buffer& buffer, bool key, int64_t pts){
            got_video = true;
        }
    );
    src.set_audio_sample_cb(
        [&](const sample_context& ctx, const r_gst_buffer& buffer, bool key, int64_t pts){
            got_audio = true;
        }
    );
    bool got_ready = false;
    src.set_ready_cb([&](){
        got_ready = true;
    });

    src.play();

    std::this_thread::sleep_for(std::chrono::seconds(5));

    src.stop();

    fc->quit();

    RTF_ASSERT(got_ready && got_audio && got_video);
}

void test_r_pipeline::test_gst_source_h265_mulaw()
{
    int port = RTF_NEXT_PORT();

    auto fc = _create_fc(port);
    if(!fc)
        return;

    auto fct = thread([&](){
        fc->start();
    });
    fct.detach();

    vector<r_arg> arguments;
    add_argument(arguments, "url", r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h265_mulaw.mkv", port));

    bool got_audio = false, got_video = false;

    r_gst_source src;
    src.set_args(arguments);
    src.set_video_sample_cb(
        [&](const sample_context& ctx, const r_gst_buffer& buffer, bool key, int64_t pts){
            got_video = true;
        }
    );
    src.set_audio_sample_cb(
        [&](const sample_context& ctx, const r_gst_buffer& buffer, bool key, int64_t pts){
            got_audio = true;
        }
    );
    bool got_ready = false;
    src.set_ready_cb([&](){
        got_ready = true;
    });

    src.play();

    std::this_thread::sleep_for(std::chrono::seconds(5));

    src.stop();

    fc->quit();

    RTF_ASSERT(got_ready && got_audio && got_video);
}

void test_r_pipeline::test_gst_source_fetch_sdp()
{
    int port = RTF_NEXT_PORT();

    auto fc = _create_fc(port);
    if(!fc)
        return;

    auto fct = thread([&](){
        fc->start();
    });

    {
        auto medias = fetch_sdp_media(r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h264_aac.mkv", port));

        RTF_ASSERT(medias["video"].rtpmaps[96].encoding == H264_ENCODING);
        RTF_ASSERT(medias["video"].rtpmaps[96].time_base == 90000);
        RTF_ASSERT(medias["audio"].rtpmaps[97].encoding == AAC_LATM_ENCODING);
    }

    {
        auto medias = fetch_sdp_media(r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h265_aac.mkv", port));

        RTF_ASSERT(medias["video"].rtpmaps[96].encoding == H265_ENCODING);
        RTF_ASSERT(medias["video"].rtpmaps[96].time_base == 90000);
        RTF_ASSERT(medias["audio"].rtpmaps[97].encoding == AAC_LATM_ENCODING);
    }

    fc->quit();
    fct.join();

}

// A live test against a real camera: it needs REVERE_TEST_CAMERA_RTSP_URL, REVERE_TEST_CAMERA_USERNAME and
// REVERE_TEST_CAMERA_PASSWORD (never put a camera's credentials in this file) and is skipped without them.
void test_r_pipeline::test_gst_source_pull_real()
{
    auto url = r_std_utils::get_env("REVERE_TEST_CAMERA_RTSP_URL");
    auto user = r_std_utils::get_env("REVERE_TEST_CAMERA_USERNAME");
    auto pass = r_std_utils::get_env("REVERE_TEST_CAMERA_PASSWORD");
    if(url.empty() || user.empty() || pass.empty())
    {
        printf("skipped: set REVERE_TEST_CAMERA_RTSP_URL, REVERE_TEST_CAMERA_USERNAME and REVERE_TEST_CAMERA_PASSWORD to run\n");
        return;
    }

    vector<r_arg> arguments;
    add_argument(arguments, "url", url);
    add_argument(arguments, "username", user);
    add_argument(arguments, "password", pass);

    r_gst_source src;
    src.set_args(arguments);

    map<string, r_sdp_media> medias;
    src.set_sdp_media_cb([&](const map<string, r_sdp_media>& sdp_medias){
        medias = sdp_medias;
        for(auto ap : medias["video"].rtpmaps)
            printf("%d: %d\n", ap.first, ap.second.time_base);
    });

    src.set_video_sample_cb(
        [&](const sample_context& ctx, const r_gst_buffer& buffer, bool key, int64_t pts){
            auto mi = buffer.map(r_gst_buffer::MT_READ);
        }
    );

    src.play();

    std::this_thread::sleep_for(std::chrono::seconds(10));

    src.stop();
}

void test_r_pipeline::test_gst_source_bframes()
{
    int port = RTF_NEXT_PORT();

    auto fc = _create_fc(port);
    if(!fc)
        return;

    auto fct = thread([&](){
        fc->start();
    });
    fct.detach();

    vector<r_arg> arguments;
    add_argument(arguments, "url", r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h264_aac.mkv", port));

    r_gst_source src;
    src.set_args(arguments);
    src.set_video_sample_cb(
        [&](const sample_context& ctx, const r_gst_buffer& buffer, bool key, int64_t pts){
            //printf("bframes ts = %s, pts = %s, key = %s, size = %s\n", r_string_utils::int64_to_s(ts).c_str(), r_string_utils::int64_to_s(pts).c_str(), (key)?"true":"false", r_string_utils::size_t_to_s(sz).c_str());
        }
    );

    src.play();

    std::this_thread::sleep_for(std::chrono::seconds(10));

    src.stop();

    fc->quit();
}

void test_r_pipeline::test_gst_source_fetch_bytes_per_second()
{
    int port = RTF_NEXT_PORT();

    auto fc = _create_fc(port);
    if(!fc)
        return;

    auto fct = thread([&](){
        fc->start();
    });
    fct.detach();

    auto bytes_per_second = fetch_bytes_per_second(r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h264_aac.mkv", port), 15);

    fc->quit();

    RTF_ASSERT(bytes_per_second >= 16000 && bytes_per_second <= 24000);
}

void test_r_pipeline::test_stream_info_get_info_frames()
{
    int port = RTF_NEXT_PORT();

    auto fc = _create_fc(port);
    if(!fc)
        return;

    auto fct = thread([&](){
        fc->start();
    });
    fct.detach();

    auto medias = fetch_sdp_media(r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h264_aac.mkv", port));

    string video_codec_name, h264_codec_parameters;
    int video_timebase;
    tie(video_codec_name, h264_codec_parameters, video_timebase) = sdp_media_map_to_s(VIDEO_MEDIA, medias);

    auto h264_sps_b = get_h264_sps(h264_codec_parameters);
    RTF_ASSERT(!h264_sps_b.value().empty());
    auto h264_pps_b = get_h264_sps(h264_codec_parameters);
    RTF_ASSERT(!h264_pps_b.value().empty());

    medias = fetch_sdp_media(r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h265_aac.mkv", port));

    string h265_codec_parameters;
    tie(video_codec_name, h265_codec_parameters, video_timebase) = sdp_media_map_to_s(VIDEO_MEDIA, medias);

    auto h265_vps_b = get_h265_vps(h265_codec_parameters);
    RTF_ASSERT(!h265_vps_b.value().empty());
    auto h265_sps_b = get_h265_sps(h265_codec_parameters);
    RTF_ASSERT(!h265_sps_b.value().empty());
    auto h265_pps_b = get_h265_pps(h265_codec_parameters);
    RTF_ASSERT(!h265_pps_b.value().empty());

    fc->quit();
}

void test_r_pipeline::test_stream_info_make_extradata()
{
    int port = RTF_NEXT_PORT();

    auto fc = _create_fc(port);
    if(!fc)
        return;

    auto fct = thread([&](){
        fc->start();
    });
    fct.detach();

    auto medias = fetch_sdp_media(r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h264_aac.mkv", port));

    string video_codec_name, h264_codec_parameters;
    int video_timebase;
    tie(video_codec_name, h264_codec_parameters, video_timebase) = sdp_media_map_to_s(VIDEO_MEDIA, medias);

    auto h264_sps_b = get_h264_sps(h264_codec_parameters);
    auto h264_pps_b = get_h264_pps(h264_codec_parameters);

    auto h264_ed = make_h264_extradata(h264_sps_b, h264_pps_b);
    RTF_ASSERT(!h264_ed.empty());

    medias = fetch_sdp_media(r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h265_aac.mkv", port));

    string h265_codec_parameters;
    tie(video_codec_name, h265_codec_parameters, video_timebase) = sdp_media_map_to_s(VIDEO_MEDIA, medias);

    auto h265_vps_b = get_h265_vps(h265_codec_parameters);
    auto h265_sps_b = get_h265_sps(h265_codec_parameters);
    auto h265_pps_b = get_h265_pps(h265_codec_parameters);

    auto h265_ed = make_h265_extradata(h265_vps_b, h265_sps_b, h265_pps_b);
    RTF_ASSERT(!h265_ed.empty());

    fc->quit();
}

void test_r_pipeline::test_stream_info_parse_h264_sps()
{
    int port = RTF_NEXT_PORT();

    auto fc = _create_fc(port);
    if(!fc)
        return;

    auto fct = thread([&](){
        fc->start();
    });
    fct.detach();

    auto medias = fetch_sdp_media(r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h264_aac.mkv", port));

    string video_codec_name, h264_codec_parameters;
    int video_timebase;
    tie(video_codec_name, h264_codec_parameters, video_timebase) = sdp_media_map_to_s(VIDEO_MEDIA, medias);

    auto h264_sps_b = get_h264_sps(h264_codec_parameters);

    auto sps_info = parse_h264_sps(h264_sps_b.value());

    RTF_ASSERT(sps_info.width == 96);
    RTF_ASSERT(sps_info.height = 64);
    RTF_ASSERT(sps_info.profile_idc == 100);
    RTF_ASSERT(sps_info.level_idc == 10);

    fc->quit();
}

void test_r_pipeline::test_stream_info_parse_h265_sps()
{
    int port = RTF_NEXT_PORT();

    auto fc = _create_fc(port);
    if(!fc)
        return;

    auto fct = thread([&](){
        fc->start();
    });
    fct.detach();

    auto medias = fetch_sdp_media(r_string_utils::format("rtsp://127.0.0.1:%d/true_north_h265_aac.mkv", port));

    string video_codec_name, h265_codec_parameters;
    int video_timebase;
    tie(video_codec_name, h265_codec_parameters, video_timebase) = sdp_media_map_to_s(VIDEO_MEDIA, medias);

    auto h265_sps_b = get_h265_sps(h265_codec_parameters);

    auto sps_info = parse_h265_sps(h265_sps_b.value());

    RTF_ASSERT(sps_info.width == 96);
    RTF_ASSERT(sps_info.height = 56);
    RTF_ASSERT(sps_info.profile_idc == 1);
    RTF_ASSERT(sps_info.level_idc == 30);

    fc->quit();
}
#endif

namespace
{
vector<uint8_t> g711_packet(const vector<uint8_t>& header, size_t samples, uint8_t fill = 0xD5)
{
    vector<uint8_t> p(header);
    p.insert(p.end(), samples, fill);
    return p;
}
const vector<uint8_t> VENDOR = {0x00, 0x10, 0x0A, 0x00};   // as the cameras send it, ahead of 320 a-law bytes
const vector<uint8_t> HISILICON = {0x00, 0x01, 0xA0, 0x00}; // 00 01, 160 words little-endian
}

void test_r_pipeline::test_g711_vendor_header_candidate()
{
    auto p = g711_packet(VENDOR, 320);
    RTF_ASSERT(g711_vendor_header_candidate(p.data(), p.size()));
    p = g711_packet(VENDOR, 160);
    RTF_ASSERT(g711_vendor_header_candidate(p.data(), p.size()));
    p = g711_packet(HISILICON, 320);
    RTF_ASSERT(g711_vendor_header_candidate(p.data(), p.size()));
    // HiSilicon's form over 255 words: the length's high byte.
    p = g711_packet({0x00, 0x01, 0x40, 0x01}, 640);
    RTF_ASSERT(g711_vendor_header_candidate(p.data(), p.size()));
    // HiSilicon's form takes the length exactly, where the other form doesn't apply (byte 3 isn't 00, or what follows
    // isn't whole 20 ms frames): one word more or less is no header.
    p = g711_packet({0x00, 0x01, 0x41, 0x01}, 640);
    RTF_ASSERT(!g711_vendor_header_candidate(p.data(), p.size()));
    p = g711_packet({0x00, 0x01, 0x3F, 0x01}, 640);
    RTF_ASSERT(!g711_vendor_header_candidate(p.data(), p.size()));
    p = g711_packet({0x00, 0x01, 0x64, 0x00}, 200); // 100 words, 25 ms: only the exact length makes it one
    RTF_ASSERT(g711_vendor_header_candidate(p.data(), p.size()));
    p = g711_packet({0x00, 0x01, 0x65, 0x00}, 200);
    RTF_ASSERT(!g711_vendor_header_candidate(p.data(), p.size()));
    p = g711_packet({0x00, 0x01, 0x63, 0x00}, 200);
    RTF_ASSERT(!g711_vendor_header_candidate(p.data(), p.size()));

    // Plain G.711, and lengths that aren't whole 20 ms frames after 4 bytes.
    p = g711_packet({}, 320);
    RTF_ASSERT(!g711_vendor_header_candidate(p.data(), p.size()));
    p = g711_packet({0x00, 0x10, 0x0A, 0x00}, 316);
    RTF_ASSERT(!g711_vendor_header_candidate(p.data(), p.size()));
    p = g711_packet({0x00, 0x10, 0x0A, 0x00}, 328); // whole samples, but not whole 20 ms frames
    RTF_ASSERT(!g711_vendor_header_candidate(p.data(), p.size()));
    p = g711_packet({0x00, 0x10, 0x0A, 0x01}, 320);
    RTF_ASSERT(!g711_vendor_header_candidate(p.data(), p.size()));
    p = g711_packet({0x01, 0x10, 0x0A, 0x00}, 320);
    RTF_ASSERT(!g711_vendor_header_candidate(p.data(), p.size()));
    uint8_t only[4] = {0x00, 0x10, 0x0A, 0x00};
    RTF_ASSERT(!g711_vendor_header_candidate(only, 4));
    RTF_ASSERT(!g711_vendor_header_candidate(nullptr, 0));
}

void test_r_pipeline::test_g711_header_filter_header_stream()
{
    // Every packet carries it: each loses its 4 bytes from the first, and the verdict comes on the 8th.
    r_g711_header_filter f;
    auto p = g711_packet(VENDOR, 320);
    for(int i = 1; i <= 20; ++i)
    {
        RTF_ASSERT(f.header_to_strip(p.data(), p.size()) == 4);
        RTF_ASSERT(f.just_confirmed() == (i == r_g711_header_filter::DETECT_PACKETS));
        RTF_ASSERT(f.current() == (i < r_g711_header_filter::DETECT_PACKETS ? r_g711_header_filter::state::judging
                                                                            : r_g711_header_filter::state::stripping));
    }
}

void test_r_pipeline::test_g711_header_filter_normal_stream()
{
    // Plain a-law, as from Cats: decided on the first packet, never touched.
    r_g711_header_filter f;
    auto p = g711_packet({}, 320);
    for(int i = 0; i < 20; ++i)
        RTF_ASSERT(f.header_to_strip(p.data(), p.size()) == 0);
    RTF_ASSERT(f.current() == r_g711_header_filter::state::plain);
    // Even a packet that looks like a header later on.
    auto h = g711_packet(VENDOR, 320);
    RTF_ASSERT(f.header_to_strip(h.data(), h.size()) == 0);
}

void test_r_pipeline::test_g711_header_filter_normal_stream_starting_with_00()
{
    // Normal G.711 whose samples happen to begin 00 .. .. 00 at a whole-frame length: the next packet's first bytes
    // differ, so it's plain from then on (only that first packet lost 4 bytes).
    r_g711_header_filter f;
    auto a = g711_packet({0x00, 0x7F, 0x3C, 0x00}, 320);
    auto b = g711_packet({0x00, 0x55, 0xD5, 0x00}, 320);
    auto c = g711_packet({0x2A, 0x00, 0x00, 0x00}, 320);
    RTF_ASSERT(f.header_to_strip(a.data(), a.size()) == 4);
    RTF_ASSERT(f.header_to_strip(b.data(), b.size()) == 0);
    RTF_ASSERT(f.current() == r_g711_header_filter::state::plain);
    RTF_ASSERT(f.header_to_strip(a.data(), a.size()) == 0);
    RTF_ASSERT(f.header_to_strip(c.data(), c.size()) == 0);

    // One starting with 00 but not a whole-frame length after 4 bytes: plain at once.
    r_g711_header_filter g;
    auto d = g711_packet({0x00, 0x10, 0x0A, 0x00}, 326);
    RTF_ASSERT(g.header_to_strip(d.data(), d.size()) == 0);
    RTF_ASSERT(g.current() == r_g711_header_filter::state::plain);
}

void test_r_pipeline::test_g711_header_filter_mixed_stream()
{
    // Confirmed, then one packet without the header: that packet is left as it is, and the stream is judged again.
    // Matching packets keep losing the header meanwhile, and DETECT_PACKETS in a row resume stripping.
    r_g711_header_filter f;
    auto h = g711_packet(VENDOR, 320);
    auto plain = g711_packet({}, 320);
    for(int i = 0; i < r_g711_header_filter::DETECT_PACKETS; ++i)
        f.header_to_strip(h.data(), h.size());
    RTF_ASSERT(f.current() == r_g711_header_filter::state::stripping);
    RTF_ASSERT(f.header_to_strip(plain.data(), plain.size()) == 0);
    RTF_ASSERT(f.just_paused() && !f.just_stopped());
    RTF_ASSERT(f.current() == r_g711_header_filter::state::rejudging);
    for(int i = 1; i <= r_g711_header_filter::DETECT_PACKETS; ++i)
    {
        RTF_ASSERT(f.header_to_strip(h.data(), h.size()) == 4);
        RTF_ASSERT(f.just_confirmed() == (i == r_g711_header_filter::DETECT_PACKETS));
    }
    RTF_ASSERT(f.current() == r_g711_header_filter::state::stripping);
    RTF_ASSERT(f.resumes() == 1);

    // Paused again, and another odd packet while judging again: not a header stream after all, for good.
    RTF_ASSERT(f.header_to_strip(plain.data(), plain.size()) == 0);
    RTF_ASSERT(f.just_paused());
    RTF_ASSERT(f.header_to_strip(h.data(), h.size()) == 4);
    RTF_ASSERT(f.header_to_strip(plain.data(), plain.size()) == 0);
    RTF_ASSERT(f.just_stopped() && !f.just_paused());
    RTF_ASSERT(f.current() == r_g711_header_filter::state::plain);
    RTF_ASSERT(f.header_to_strip(h.data(), h.size()) == 0);
    RTF_ASSERT(!f.just_stopped());

    // A different 4 bytes while judging ends it too: the header is the same on every packet.
    r_g711_header_filter g;
    auto other = g711_packet({0x00, 0x10, 0x0B, 0x00}, 320);
    RTF_ASSERT(g.header_to_strip(h.data(), h.size()) == 4);
    RTF_ASSERT(g.header_to_strip(other.data(), other.size()) == 0);
    RTF_ASSERT(g.current() == r_g711_header_filter::state::plain);

    // And a header stream that goes plain while judging.
    r_g711_header_filter k;
    RTF_ASSERT(k.header_to_strip(h.data(), h.size()) == 4);
    RTF_ASSERT(k.header_to_strip(plain.data(), plain.size()) == 0);
    RTF_ASSERT(k.current() == r_g711_header_filter::state::plain);
    RTF_ASSERT(!k.just_stopped());
}

namespace
{
// A camera that answers RTSP over TCP with one PCMA track, then sends 40 ms packets interleaved on channel 0, each
// payload the vendor's frame header (00 10 0A 00, as captured from one) and 320 a-law bytes.
struct fake_hisilicon_audio_camera
{
    int port;
    std::atomic<bool> listening{false};
    std::atomic<bool> done{false};
    std::thread th;

    explicit fake_hisilicon_audio_camera(int p) : port(p)
    {
        th = std::thread([this](){ try { _serve(); } catch(...) {} });
        while(!listening)
            std::this_thread::yield();
    }
    ~fake_hisilicon_audio_camera() { done = true; if(th.joinable()) th.join(); }

    void _serve()
    {
        r_socket listener;
        listener.bind(port, "127.0.0.1");
        listener.listen();
        listening = true;
        uint64_t wait = 10000;
        if(!listener.wait_till_recv_wont_block(wait))
            return;
        auto conn = listener.accept();
        const string sdp = "v=0\r\no=- 0 0 IN IP4 127.0.0.1\r\ns=cam\r\nc=IN IP4 0.0.0.0\r\nt=0 0\r\n"
                           "m=audio 0 RTP/AVP 8\r\na=rtpmap:8 PCMA/8000/1\r\na=control:track1\r\n";
        string buf;
        bool playing = false;
        uint16_t seq = 1;
        uint32_t rtp_ts = 0;
        auto next_send = steady_clock::now();
        while(!done)
        {
            uint64_t millis = 5;
            if(conn.wait_till_recv_wont_block(millis))
            {
                char chunk[4096];
                int n = conn.recv(chunk, sizeof(chunk));
                if(n <= 0)
                    return;
                buf.append(chunk, n);
            }
            size_t end;
            while((end = buf.find("\r\n\r\n")) != string::npos)
            {
                string head = buf.substr(0, end);
                buf.erase(0, end + 4);
                string method = head.substr(0, head.find(' '));
                auto at = head.find("\r\nCSeq:");
                string cseq = at == string::npos ? "0" : r_string_utils::strip(head.substr(at + 7, head.find("\r\n", at + 7) - (at + 7)));
                string extra, body;
                if(method == "OPTIONS")
                    extra = "Public: OPTIONS, DESCRIBE, SETUP, PLAY, TEARDOWN, GET_PARAMETER\r\n";
                else if(method == "DESCRIBE")
                {
                    body = sdp;
                    extra = r_string_utils::format("Content-Type: application/sdp\r\nContent-Base: rtsp://127.0.0.1:%d/x/\r\n", port);
                }
                else if(method == "SETUP")
                    extra = "Transport: RTP/AVP/TCP;unicast;interleaved=0-1\r\nSession: S1;timeout=60\r\n";
                else
                    extra = "Session: S1\r\n";
                if(method == "PLAY")
                    extra += "RTP-Info: url=rtsp://127.0.0.1/x/track1;seq=1;rtptime=0\r\n";
                auto reply = r_string_utils::format("RTSP/1.0 200 OK\r\nCSeq: %s\r\n%sContent-Length: %d\r\n\r\n",
                                                    cseq.c_str(), extra.c_str(), (int)body.size()) + body;
                conn.send(reply.data(), reply.size());
                if(method == "PLAY")
                {
                    playing = true;
                    next_send = steady_clock::now();
                }
            }
            if(playing && steady_clock::now() >= next_send)
            {
                // $, channel 0, length; RTP v2, PT 8; the vendor header; 320 a-law bytes (0xD5, silence).
                vector<uint8_t> rtp = {0x80, 0x08, (uint8_t)(seq >> 8), (uint8_t)seq,
                                       (uint8_t)(rtp_ts >> 24), (uint8_t)(rtp_ts >> 16), (uint8_t)(rtp_ts >> 8), (uint8_t)rtp_ts,
                                       0x12, 0x34, 0x56, 0x78,
                                       0x00, 0x10, 0x0A, 0x00};
                rtp.insert(rtp.end(), 320, 0xD5);
                vector<uint8_t> frame = {'$', 0x00, (uint8_t)(rtp.size() >> 8), (uint8_t)rtp.size()};
                frame.insert(frame.end(), rtp.begin(), rtp.end());
                conn.send(frame.data(), frame.size());
                ++seq;
                rtp_ts += 320;
                next_send += milliseconds(40);
            }
        }
    }
};
}

void test_r_pipeline::test_gst_source_strips_g711_vendor_header()
{
    // What the source hands on (to recording, the restream, and the cloud) is the 320 samples alone, each 40 ms
    // after the last: no header bytes played as a click, and no frame 4 samples too long.
    int port = RTF_NEXT_PORT();
    fake_hisilicon_audio_camera cam(port);

    vector<r_arg> arguments;
    add_argument(arguments, "url", r_string_utils::format("rtsp://127.0.0.1:%d/x", port));
    r_gst_source src;
    src.set_args(arguments);

    std::mutex lock;
    vector<pair<size_t, int64_t>> got;
    vector<GstClockTime> durations;
    vector<uint8_t> first_bytes;
    src.set_audio_sample_cb([&](const sample_context&, const r_gst_buffer& buffer, bool, int64_t pts){
        auto info = buffer.map(r_gst_buffer::MT_READ);
        std::lock_guard<std::mutex> g(lock);
        if(first_bytes.empty())
            first_bytes.assign(info.data(), info.data() + std::min<size_t>(4, info.size()));
        got.push_back({info.size(), pts});
        durations.push_back(GST_BUFFER_DURATION(buffer.get()));
    });
    src.play();

    auto deadline = steady_clock::now() + seconds(10);
    while(steady_clock::now() < deadline)
    {
        {
            std::lock_guard<std::mutex> g(lock);
            if(got.size() >= 10)
                break;
        }
        std::this_thread::sleep_for(milliseconds(20));
    }
    src.stop();

    std::lock_guard<std::mutex> g(lock);
    RTF_ASSERT(got.size() >= 10);
    for(auto& f : got)
        RTF_ASSERT(f.first == 320);
    RTF_ASSERT(first_bytes == vector<uint8_t>({0xD5, 0xD5, 0xD5, 0xD5}));
    for(size_t i = 1; i < got.size(); ++i)
        RTF_ASSERT(got[i].second - got[i - 1].second == 40);
    // The depayloader timed 324 bytes as 40.5 ms; the 320 samples left last 40 ms.
    for(auto d : durations)
        RTF_ASSERT(d == 40 * GST_MSECOND);
}
