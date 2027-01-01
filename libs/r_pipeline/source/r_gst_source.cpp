
#include "r_pipeline/r_gst_source.h"
#include <atomic>
#include "r_utils/r_exception.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_std_utils.h"
#include "r_utils/r_work_q.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_file.h"
#include <gst/rtsp/gstrtsptransport.h>
#include <memory>
#include <chrono>
#include <thread>
#include <cstdlib>

using namespace r_pipeline;
using namespace r_utils;
using namespace r_utils::r_std_utils;
using namespace std;
using namespace std::chrono;

static const int MSECS_IN_TEN_MINUTES = 600000;

void r_pipeline::gstreamer_init()
{
    gst_init(NULL, NULL);

    GstRegistry *registry = gst_registry_get();
    auto wd_plugins = r_fs::path_join(r_fs::working_directory(), "gstreamer_plugins");
    if(r_fs::is_dir(wd_plugins))
    {
        R_LOG_INFO("Loading plugins from: %s", wd_plugins.c_str());
        gst_registry_scan_path(registry, wd_plugins.c_str());
    }
    else
    {
        // Fallback to GST_PLUGIN_PATH for sandboxed environments (Flatpak/Snap)
        const char* gst_plugin_path = getenv("GST_PLUGIN_PATH");
        if(gst_plugin_path)
        {
            R_LOG_INFO("Loading plugins from GST_PLUGIN_PATH: %s", gst_plugin_path);
            // GST_PLUGIN_PATH can hold several folders, separated as GLib separates them: ';' on Windows (where a
            // ':' follows the drive), ':' elsewhere.
            for(const auto& path : gst_search_path_dirs(gst_plugin_path, G_SEARCHPATH_SEPARATOR))
            {
                if(r_fs::is_dir(path))
                    gst_registry_scan_path(registry, path.c_str());
            }
        }
        else
        {
            R_LOG_INFO("No plugins found in: %s (and GST_PLUGIN_PATH not set)", wd_plugins.c_str());
        }
    }
}

vector<string> r_pipeline::gst_search_path_dirs(const string& path, char separator)
{
    vector<string> dirs;
    size_t start = 0;
    while(start < path.size())
    {
        auto end = path.find(separator, start);
        if(end == string::npos)
            end = path.size();
        if(end > start)
            dirs.push_back(path.substr(start, end - start));
        start = end + 1;
    }
    return dirs;
}

void r_pipeline::gstreamer_deinit()
{
    gst_deinit();
}

map<string, r_sdp_media> r_pipeline::fetch_sdp_media(
    const string& rtsp_url,
    const r_nullable<string>& username,
    const r_nullable<string>& password,
    const std::function<bool()>& should_continue
)
{
    vector<r_arg> arguments;
    add_argument(arguments, "url", rtsp_url);

    if(!username.is_null())
        add_argument(arguments, "username", username.value());

    if(!password.is_null())
        add_argument(arguments, "password", password.value());

    r_gst_source src;
    src.set_args(arguments);

    r_work_q<int, void> q;
    map<string, r_sdp_media> medias;
    std::atomic<bool> got_sdp {false};
    src.set_sdp_media_cb([&](const map<string, r_sdp_media>& sdp_medias){
        medias = sdp_medias;
        got_sdp = true;
    });
    src.set_video_sample_cb([&](const sample_context& sc, const r_gst_buffer&, bool key, int64_t){
        q.post(42);
    });

    src.play();

    if(!should_continue)
        q.poll(seconds(10));
    else
    {
        const auto until = steady_clock::now() + seconds(10);
        while(should_continue() && steady_clock::now() < until && q.poll(milliseconds(200)).is_null())
            ;
    }

    src.stop();

    return medias;
}

bool r_pipeline::rtsp_probe_retry_over_udp(bool answered, bool received_video)
{
    // The camera answered DESCRIBE but no media came over TCP: the transport
    // is the likely problem. If it didn't answer at all, UDP won't help.
    return answered && !received_video;
}

static int64_t _fetch_bytes_per_second(
    const std::string& rtsp_url,
    int measured_duration_seconds,
    const r_utils::r_nullable<std::string>& username,
    const r_utils::r_nullable<std::string>& password,
    const string& protocols,
    bool& answered,
    bool& received_video
)
{
    vector<r_arg> arguments;
    add_argument(arguments, "url", rtsp_url);
    add_argument(arguments, "protocols", protocols);

    if(!username.is_null())
        add_argument(arguments, "username", username.value());

    if(!password.is_null())
        add_argument(arguments, "password", password.value());

    r_gst_source src;
    src.set_args(arguments);

    bool done = false;

    std::atomic<bool> got_sdp {false};
    src.set_sdp_media_cb([&](const map<string, r_sdp_media>&){
        got_sdp = true;
    });

    int64_t audio_byte_total = 0;
    src.set_audio_sample_cb([&](const sample_context& sc, const r_gst_buffer& buffer, bool key, int64_t pts){
        auto mi = buffer.map(r_gst_buffer::MT_READ);
        if(!done)
            audio_byte_total += mi.size();
    });

    bool stream_start_time_set = false;
    system_clock::time_point stream_start_time;    

    int64_t video_byte_total = 0;
    src.set_video_sample_cb([&](const sample_context& sc, const r_gst_buffer& buffer, bool key, int64_t pts){
        auto mi = buffer.map(r_gst_buffer::MT_READ);
        if(!stream_start_time_set)
        {
            stream_start_time_set = true;
            stream_start_time = system_clock::now();
        }
        if(!done)
            video_byte_total += mi.size();
    });

    src.play();

    std::this_thread::sleep_for(std::chrono::seconds(measured_duration_seconds));

    done = true;

    auto delta = system_clock::now() - stream_start_time;

    src.stop();

    answered = got_sdp;
    received_video = stream_start_time_set;

    return (int64_t)(((double)(audio_byte_total + video_byte_total)) / (double)duration_cast<seconds>(delta).count());
}

int64_t r_pipeline::fetch_bytes_per_second(
    const std::string& rtsp_url,
    int measured_duration_seconds,
    const r_utils::r_nullable<std::string>& username,
    const r_utils::r_nullable<std::string>& password
)
{
    bool answered = false, received_video = false;
    auto bps = _fetch_bytes_per_second(rtsp_url, measured_duration_seconds, username, password, "TCP", answered, received_video);
    if(rtsp_probe_retry_over_udp(answered, received_video))
    {
        R_LOG_WARNING("Camera answered but sent no video over RTSP/TCP; measuring over UDP");
        bps = _fetch_bytes_per_second(rtsp_url, measured_duration_seconds, username, password, "UDP", answered, received_video);
    }
    return bps;
}

static r_camera_params _fetch_camera_params(
    const std::string& rtsp_url,
    const r_utils::r_nullable<std::string>& username,
    const r_utils::r_nullable<std::string>& password,
    const string& protocols,
    bool& answered,
    bool& received_video
)
{
    vector<r_arg> arguments;
    add_argument(arguments, "url", rtsp_url);
    add_argument(arguments, "protocols", protocols);

    if(!username.is_null())
        add_argument(arguments, "username", username.value());

    if(!password.is_null())
        add_argument(arguments, "password", password.value());

    r_gst_source src;
    src.set_args(arguments);

    bool done = false;

    map<string, r_sdp_media> medias;
    std::atomic<bool> got_sdp {false};
    src.set_sdp_media_cb([&](const map<string, r_sdp_media>& sdp_medias){
        medias = sdp_medias;
        got_sdp = true;
    });

    int64_t audio_byte_total = 0;
    src.set_audio_sample_cb([&](const sample_context& sc, const r_gst_buffer& buffer, bool key, int64_t pts){
        auto mi = buffer.map(r_gst_buffer::MT_READ);
        if(!done)
            audio_byte_total += mi.size();
    });

    bool stream_start_time_set = false;
    system_clock::time_point stream_start_time;

    vector<uint8_t> video_key_frame;
    sample_context captured_sample_ctx;
    int key_frame_count = 0;

    int64_t video_byte_total = 0;
    src.set_video_sample_cb([&](const sample_context& sc, const r_gst_buffer& buffer, bool key, int64_t pts){
        auto mi = buffer.map(r_gst_buffer::MT_READ);
        if(!stream_start_time_set)
        {
            stream_start_time_set = true;
            stream_start_time = system_clock::now();
        }

        // Capture the second keyframe - the first one from some cameras has unusual
        // NAL structure (duplicate SPS/PPS, etc.) that can confuse decoders
        if(key)
        {
            ++key_frame_count;
            if(key_frame_count == 2)
            {
                video_key_frame.resize(mi.size());
                memcpy(&video_key_frame[0], mi.data(), mi.size());
                captured_sample_ctx = sc;
            }
        }

        if(!done)
            video_byte_total += mi.size();
    });

    src.play();

    std::this_thread::sleep_for(std::chrono::seconds(15));

    done = true;

    auto delta = system_clock::now() - stream_start_time;

    src.stop();

    r_camera_params cp;
    cp.bytes_per_second = (int64_t)(((double)(audio_byte_total + video_byte_total)) / (double)duration_cast<seconds>(delta).count());
    cp.sdp_medias = medias;
    cp.video_key_frame = video_key_frame;
    cp.sample_ctx = captured_sample_ctx;
    cp.protocols = protocols;

    answered = got_sdp;
    received_video = stream_start_time_set;
    return cp;
}

r_camera_params r_pipeline::fetch_camera_params(
    const std::string& rtsp_url,
    const r_utils::r_nullable<std::string>& username,
    const r_utils::r_nullable<std::string>& password,
    const std::string& protocols
)
{
    // As the recorder: TCP unless the camera is set to UDP. Over UDP, loss and
    // reordering under load corrupt the stream. A camera set to TCP that
    // answers but won't send media over it is measured over UDP instead, so it
    // can still be added (the recorder falls back the same way).
    bool answered = false, received_video = false;
    const bool udp = (protocols == "UDP");
    auto cp = _fetch_camera_params(rtsp_url, username, password, udp ? "UDP" : "TCP", answered, received_video);
    if(!udp && rtsp_probe_retry_over_udp(answered, received_video))
    {
        R_LOG_WARNING("Camera answered but sent no video over RTSP/TCP; probing over UDP");
        cp = _fetch_camera_params(rtsp_url, username, password, "UDP", answered, received_video);
    }
    return cp;
}

r_gst_source::r_gst_source(const string& name_prefix) :
    _name_prefix(name_prefix),
    _sample_cb_lock(),
    _video_sample_cb(),
    _audio_sample_cb(),
    _ready_cb(),
    _sdp_media_cb(),
    _pad_added_cb(),
    _args(),
    _url(),
    _username(),
    _password(),
    _protocols(),
    _buffer_mode(),
    _pipeline(nullptr),
    _bus_watch_id(0),
    _bus(nullptr),
    _v_appsink(nullptr),
    _a_appsink(nullptr),
    _state_lok(),
    _running(false),
    _retry_attempted(false),
    _use_short_header(false),
    _h264_nal_parser(nullptr),
    _h265_nal_parser(nullptr),
    _sample_context(),
    _sample_sent(false),
    _video_sample_sent(false),
    _audio_sample_sent(false),
    _buffered_ts(false),
    _buffered_ts_value(0),
    _last_valid_v_sample_pts_set(false),
    _last_valid_v_sample_pts(0),
    _v_pts_interval_est(33000000), // 33ms until measured
    _last_valid_a_sample_pts_set(false),
    _last_valid_a_sample_pts(0),
    _sim_mttf_seconds(0),
    _sim_fail_at((std::chrono::steady_clock::time_point::max)())
{
}

r_gst_source::~r_gst_source() noexcept
{
    if(_pipeline)
        stop();
}

void r_gst_source::set_args(const vector<r_arg>& args)
{
    _args.clear();
    for(auto arg: args)
        _args[arg.get_name()] = arg.get_value();

    _url = _args["url"];
    if(_url.is_null())
        R_STHROW(r_invalid_argument_exception, ("required argument not found: url"));

    if(_args.count("protocols") > 0)
        _protocols = _args["protocols"];

    if(_args.count("buffer-mode") > 0)
        _buffer_mode = _args["buffer-mode"];

    _username = _args["username"];
    _password = _args["password"];
}

static std::chrono::milliseconds g_stop_wait {0};
static std::function<void()> g_stop_before_null;

void r_pipeline::set_stop_for_tests(std::chrono::milliseconds wait, std::function<void()> before_null)
{
    g_stop_wait = wait;
    g_stop_before_null = std::move(before_null);
}

void r_pipeline::rtsp_set_teardown_timeout(GstElement* rtspsrc)
{
    // Room to send TEARDOWN when the pipeline stops (rtspsrc's default is 100 ms). A camera
    // never told to end a session may hold it, and some refuse new ones until power cycled.
    g_object_set(G_OBJECT(rtspsrc), "teardown-timeout", (guint64)RTSP_TEARDOWN_TIMEOUT_NS, NULL);
}

void r_pipeline::rtsp_set_jitterbuffer_latency(GstElement* rtspsrc)
{
    g_object_set(G_OBJECT(rtspsrc), "latency", (guint)RTSP_JITTERBUFFER_LATENCY_MS, NULL);
}

uint32_t r_pipeline::rtsp_protocol_flags(const string& protocols_str)
{
    uint32_t flags = 0;
    for(auto& token : r_string_utils::split(protocols_str, ','))
    {
        auto lower = r_string_utils::to_lower(token);
        if(lower == "tcp")      flags |= 0x00000004;
        else if(lower == "udp") flags |= 0x00000001;
        else if(lower == "tls") flags |= 0x00000020;
    }
    return flags;
}

uint32_t r_gst_source::protocol_flags() const
{
    lock_guard<mutex> g(_state_lok);
    return _protocol_flags;
}

uint64_t r_gst_source::teardown_timeout_ns() const
{
    lock_guard<mutex> g(_state_lok);
    return _teardown_timeout_ns;
}

void r_gst_source::play()
{
    lock_guard<mutex> g(_state_lok);

    GstElement* rtspsrc = gst_element_factory_make("rtspsrc", "src");

    {
        // Protocol flags from GstRTSPLowerTrans:
        // 0x00000001 = GST_RTSP_LOWER_TRANS_UDP
        // 0x00000004 = GST_RTSP_LOWER_TRANS_TCP
        // 0x00000020 = GST_RTSP_LOWER_TRANS_TLS
        // GStreamer tries UDP before TCP regardless of string order, so the
        // default is TCP alone. Over UDP a high-resolution keyframe is
        // hundreds of packets in one burst; under load the socket buffer
        // overflows, and lost or reordered packets end up as corrupt or
        // out-of-order frames in recordings. Callers pass protocols="UDP" for
        // a camera that won't stream over TCP.
        auto protocols_str = _protocols.is_null() ? string(RTSP_DEFAULT_PROTOCOLS) : _protocols.value();
        uint32_t protocol_flags = rtsp_protocol_flags(protocols_str);
        _protocol_flags = protocol_flags;
        g_object_set(G_OBJECT(rtspsrc), "protocols", protocol_flags, NULL);
        if(!_protocols.is_null())
            g_object_set(G_OBJECT(rtspsrc), "buffer-mode", 1, NULL);
        // Explicit buffer-mode overrides the protocols-implied default. The
        // rtspsrc default ("auto") picks a jitterbuffer mode per connection;
        // "slave" RESTAMPS buffer pts from smoothed arrival times, which
        // imprints delivery jitter onto the timestamps. Callers that pace by
        // pts themselves (vision live view) pass 0 (none) so the camera's own
        // RTP timestamps pass through unmodified and deterministically.
        if(!_buffer_mode.is_null())
            g_object_set(G_OBJECT(rtspsrc), "buffer-mode", r_string_utils::s_to_int(_buffer_mode.value()), NULL);
        rtsp_set_jitterbuffer_latency(rtspsrc);
        R_LOG_INFO("RTSP protocols set to %s (0x%08x), buffer-mode %s, latency %d ms", protocols_str.c_str(), protocol_flags,
                   _buffer_mode.is_null() ? "default" : _buffer_mode.value().c_str(), RTSP_JITTERBUFFER_LATENCY_MS);
    }

    g_object_set(G_OBJECT(rtspsrc), "do-rtsp-keep-alive", true, NULL);
    rtsp_set_teardown_timeout(rtspsrc);
    {
        guint64 t = 0;
        g_object_get(G_OBJECT(rtspsrc), "teardown-timeout", &t, NULL);
        _teardown_timeout_ns = t;
    }
    g_object_set(G_OBJECT(rtspsrc), "location", _url.value().c_str(), NULL);

    // Set short-header for compatibility with older cameras
    if(_use_short_header)
    {
        R_LOG_INFO("Using short-header=true for RTSP compatibility");
        g_object_set(G_OBJECT(rtspsrc), "short-header", true, NULL);
    }

    if(!_username.is_null())
        g_object_set(G_OBJECT(rtspsrc), "user-id", _username.value().c_str(), NULL);
    if(!_password.is_null())
        g_object_set(G_OBJECT(rtspsrc), "user-pw", _password.value().c_str(), NULL);

    g_signal_connect(G_OBJECT(rtspsrc), "select-stream", G_CALLBACK(_select_stream_callbackS), this);

    g_signal_connect(G_OBJECT(rtspsrc), "pad-added", G_CALLBACK(_pad_added_callbackS), this);

    g_signal_connect(G_OBJECT(rtspsrc), "on-sdp", G_CALLBACK(_on_sdp_callbackS), this);

    _pipeline = gst_pipeline_new((_name_prefix + "pipeline").c_str());

    gst_bin_add(GST_BIN(_pipeline), rtspsrc);

    _bus = gst_pipeline_get_bus(GST_PIPELINE(_pipeline));

    _bus_watch_id = gst_bus_add_watch(_bus, _bus_callbackS, this);

    // The watch above runs only where something iterates GLib's default main context, which revere's recorder doesn't.
    // The sync handler runs on the thread that posts the message, so an end of stream or a failure is noticed at once
    // (r_ended_cb) and the stream can be started again, instead of waiting out the silence timer.
    _switch_off_ended();
    _ended = std::make_shared<_ended_state>();
    _ended->cb = _ended_cb;
    _ended->on = static_cast<bool>(_ended_cb);
    gst_bus_set_sync_handler(_bus, _bus_sync_handlerS, new std::shared_ptr<_ended_state>(_ended),
                             [](gpointer p){ delete static_cast<std::shared_ptr<_ended_state>*>(p); });

    gst_element_set_state(_pipeline, GST_STATE_PLAYING);

    if(_sim_mttf_seconds > 0)
    {
        std::mt19937 rng{std::random_device{}()};
        // Uniform between 50% and 150% of the requested mean
        std::uniform_int_distribution<uint32_t> dist(
            _sim_mttf_seconds / 2,
            _sim_mttf_seconds + _sim_mttf_seconds / 2
        );
        auto delay = dist(rng);
        _sim_fail_at = std::chrono::steady_clock::now() + std::chrono::seconds(delay);
        R_LOG_INFO("[sim] stream failure scheduled in %u seconds", delay);
    }
    else
    {
        _sim_fail_at = (std::chrono::steady_clock::time_point::max)();
    }

    _running = true;
}

void r_gst_source::stop()
{
    lock_guard<mutex> g(_state_lok);

    if(_pipeline && _running)
    {
        // Disconnect before state change so no callbacks fire during RTSP teardown.
        // The bus watch removal is safe to call from within the bus callback itself (GLib allows it).
        _switch_off_ended();
        if(_bus_watch_id)
        {
            g_source_remove(_bus_watch_id);
            _bus_watch_id = 0;
        }

        if(_v_appsink && G_IS_OBJECT(_v_appsink))
        {
            g_object_set(G_OBJECT(_v_appsink), "emit-signals", FALSE, NULL);
            g_signal_handlers_disconnect_by_data(_v_appsink, this);
        }

        if(_a_appsink && G_IS_OBJECT(_a_appsink))
        {
            g_object_set(G_OBJECT(_a_appsink), "emit-signals", FALSE, NULL);
            g_signal_handlers_disconnect_by_data(_a_appsink, this);
        }

        // Taking rtspsrc to NULL sends the TEARDOWN and closes its sockets, and it can block on a connection that has died
        // under it (a network that changed, a camera that vanished): the state change doesn't return until the TEARDOWN
        // is answered or its own write gives up. So it runs on its own thread, and this waits for it no longer than
        // STOP_WAIT. A change that outlives the wait finishes on its thread, which holds its own reference to the
        // pipeline until then; nothing here waits for it again.
        //
        // rtspsrc's handlers hold `this`, and a reply that lands during the change (a DESCRIBE or SETUP still in flight)
        // would fire them into a source that stop() has let go. They are disconnected first, with the appsinks'.
        if(GstElement* rtspsrc = gst_bin_get_by_name(GST_BIN(_pipeline), "src"))
        {
            g_signal_handlers_disconnect_by_data(rtspsrc, this);
            gst_object_unref(rtspsrc);
        }

        auto change = std::make_shared<_null_change>();
        auto before_null = g_stop_before_null;
        GstElement* pipeline = GST_ELEMENT(gst_object_ref(_pipeline));
        std::thread([change, pipeline, before_null](){
            if(before_null)
                before_null();
            auto rc = gst_element_set_state(pipeline, GST_STATE_NULL);
            if(rc == GST_STATE_CHANGE_ASYNC)
                rc = gst_element_get_state(pipeline, NULL, NULL, 5 * GST_SECOND);
            {
                std::lock_guard<std::mutex> g(change->m);
                change->result = rc;
                change->done = true;
            }
            change->cv.notify_all();
            gst_object_unref(pipeline);
        }).detach();

        std::unique_lock<std::mutex> wait_lock(change->m);
        const auto stop_wait = g_stop_wait.count() > 0 ? g_stop_wait : std::chrono::milliseconds(STOP_WAIT);
        if(!change->cv.wait_for(wait_lock, stop_wait, [&](){ return change->done; }))
            R_LOG_WARNING("Pipeline shutdown timed out after %d ms, forcing cleanup", (int)stop_wait.count());
        else if(change->result == GST_STATE_CHANGE_FAILURE)
            R_LOG_WARNING("Pipeline state change failed during stop, forcing cleanup");
        wait_lock.unlock();

        _running = false;
    }

    // Reset retry flags for next connection attempt
    _retry_attempted = false;
    _use_short_header = false;

    _clear();
}

bool r_gst_source::running() const
{
    lock_guard<mutex> g(_state_lok);

    return _running;
}

r_nullable<r_gst_caps> r_gst_source::get_video_caps() const
{
    r_nullable<r_gst_caps> maybe_caps;
    raii_ptr<GstPad> sink_pad(
        gst_element_get_static_pad(_v_appsink, "sink"),
        [](GstPad* pad){if(pad) gst_object_unref(pad);}
    );
    if(sink_pad)
    {
        auto caps = gst_pad_get_current_caps(sink_pad.get());
        if(caps)
            maybe_caps.assign(r_gst_caps(caps));
    }
    return maybe_caps;
}

r_nullable<r_gst_caps> r_gst_source::get_audio_caps() const
{
    r_nullable<r_gst_caps> maybe_caps;
    raii_ptr<GstPad> sink_pad(
        gst_element_get_static_pad(_a_appsink, "sink"),
        [](GstPad* pad){if(pad) gst_object_unref(pad);}
    );
    if(sink_pad)
    {
        auto caps = gst_pad_get_current_caps(sink_pad.get());
        if(caps)
            maybe_caps.assign(r_gst_caps(caps));
    }
    return maybe_caps;
}

#if 0
// Here are some functions that I sometimes use for debugging. I'm leaving them here so I can easily
// use them in the future.
static gboolean print_field (GQuark field, const GValue * value, gpointer pfx) {
  gchar *str = gst_value_serialize (value);

  g_print ("%s  %15s: %s\n", (gchar *) pfx, g_quark_to_string (field), str);
  g_free (str);
  return TRUE;
}

static void print_caps (const GstCaps * caps, const gchar * pfx) {
  guint i;

  g_return_if_fail (caps != NULL);

  if (gst_caps_is_any (caps)) {
    g_print ("%sANY\n", pfx);
    return;
  }
  if (gst_caps_is_empty (caps)) {
    g_print ("%sEMPTY\n", pfx);
    return;
  }

  for (i = 0; i < gst_caps_get_size (caps); i++) {
    GstStructure *structure = gst_caps_get_structure (caps, i);

    g_print ("%s%s\n", pfx, gst_structure_get_name (structure));
    gst_structure_foreach (structure, print_field, (gpointer) pfx);
  }
}

static string nal_type(int type)
{
  if(type == GST_H264_NAL_UNKNOWN)
    return "GST_H264_NAL_UNKNOWN";
  else if(type == GST_H264_NAL_SLICE)
    return "GST_H264_NAL_SLICE";
  else if(type == GST_H264_NAL_SLICE_DPA)
      return "GST_H264_NAL_SLICE_DPA";
  else if(type == GST_H264_NAL_SLICE_DPB)
      return "GST_H264_NAL_SLICE_DPB";
  else if(type == GST_H264_NAL_SLICE_DPC)
      return "GST_H264_NAL_SLICE_DPC";
  else if(type == GST_H264_NAL_SLICE_IDR)
      return "GST_H264_NAL_SLICE_IDR";
  else if(type == GST_H264_NAL_SEI)
      return "GST_H264_NAL_SEI";
  else if(type == GST_H264_NAL_SPS)
      return "GST_H264_NAL_SPS";
  else if(type == GST_H264_NAL_PPS)
      return "GST_H264_NAL_PPS";
  else if(type == GST_H264_NAL_AU_DELIMITER)
      return "GST_H264_NAL_AU_DELIMITER";
  else if(type == GST_H264_NAL_SEQ_END)
      return "GST_H264_NAL_SEQ_END";
  else if(type == GST_H264_NAL_STREAM_END)
      return "GST_H264_NAL_STREAM_END";
  else if(type == GST_H264_NAL_FILLER_DATA)
      return "GST_H264_NAL_FILLER_DATA";
  else if(type == GST_H264_NAL_SPS_EXT)
      return "GST_H264_NAL_SPS_EXT";
  else if(type == GST_H264_NAL_PREFIX_UNIT)
      return "GST_H264_NAL_PREFIX_UNIT";
  else if(type == GST_H264_NAL_SUBSET_SPS)
      return "GST_H264_NAL_SUBSET_SPS";
  else if(type == GST_H264_NAL_DEPTH_SPS)
      return "GST_H264_NAL_DEPTH_SPS";
  else if(type == GST_H264_NAL_SLICE_AUX)
      return "GST_H264_NAL_SLICE_AUX";
  else if(type == GST_H264_NAL_SLICE_EXT)
      return "";
  else if(type == GST_H264_NAL_SLICE_DEPTH)
      return "GST_H264_NAL_SLICE_DEPTH";
    R_THROW(("UNKNOWN NAL"));
}
#endif

gboolean r_gst_source::_select_stream_callbackS(GstElement* src, guint num, GstCaps* caps, r_gst_source* context)
{
    try
    {
        return context->_select_stream_callback(src, num, caps);
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
        g_set_error(NULL, GST_STREAM_ERROR, GST_STREAM_ERROR_FAILED, "pad added callback error");
    }
    return FALSE;
}

gboolean r_gst_source::_select_stream_callback(GstElement* src, guint num, GstCaps* caps)
{
    GstStructure* new_pad_struct = gst_caps_get_structure(caps, 0);
    if(!new_pad_struct)
    {
        R_LOG_WARNING("select_stream_callback: Unable to get structure from caps");
        return FALSE;
    }

    auto temp_s = gst_structure_get_string(new_pad_struct, "media");
    if(!temp_s)
    {
        R_LOG_WARNING("select_stream_callback: No 'media' field in caps structure");
        return FALSE;
    }

    auto media_str = string(temp_s);

    if(media_str == "video")
        return TRUE;
    else if(media_str == "audio")
        return TRUE;

    return FALSE;
}

void r_gst_source::_pad_added_callbackS(GstElement* src, GstPad* new_pad, r_gst_source* context)
{
    try
    {
        context->_pad_added_callback(src, new_pad);
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
        g_set_error(NULL, GST_STREAM_ERROR, GST_STREAM_ERROR_FAILED, "pad added callback error");
    }
}

void r_gst_source::_pad_added_callback(GstElement* src, GstPad* new_pad)
{
    raii_ptr<GstCaps> new_pad_caps(
        gst_pad_get_current_caps(new_pad),
        [](GstCaps* caps){gst_caps_unref(caps);}
    );

    GstStructure* new_pad_struct = gst_caps_get_structure(new_pad_caps.get(), 0);

    const gchar* new_pad_type = gst_structure_get_name(new_pad_struct);

    auto temp_s = gst_structure_get_string(new_pad_struct, "media");

    auto media_str = (temp_s)?r_string_utils::to_lower(string(temp_s)):string();

    if(g_str_has_prefix(new_pad_type, "application/x-rtp") && (media_str == "video" || media_str == "audio"))
    {
        r_pad_info si;

        si.media = (media_str == "video")?VIDEO_MEDIA:AUDIO_MEDIA;

        si.payload = 0;
        gst_structure_get_int(new_pad_struct, "payload", &si.payload);
        si.clock_rate = 0;
        gst_structure_get_int(new_pad_struct, "clock-rate", &si.clock_rate);

        if(gst_structure_has_field(new_pad_struct, "a-framerate") == TRUE)
        {
            temp_s = gst_structure_get_string(new_pad_struct, "a-framerate");
            si.framerate.set_value((temp_s)?r_string_utils::s_to_double(temp_s):0.0);
        }

        bool has_encoding = gst_structure_has_field(new_pad_struct, "encoding-name") == TRUE;

        r_encoding encoding = H264_ENCODING;

        if(has_encoding)
        {
            temp_s = gst_structure_get_string(new_pad_struct, "encoding-name");

            string encoding_name(temp_s?temp_s:string());

            try
            {
                encoding = str_to_encoding(encoding_name);
            }
            catch(const std::exception& e)
            {
                R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
            }
        }

        if(si.media == VIDEO_MEDIA)
        {
            if(has_encoding && encoding == H264_ENCODING)
            {
                r_h264_info h264_info;

                auto str = gst_structure_get_string(new_pad_struct, "profile-level-id");
                h264_info.profile_level_id = (str)?string(str):string();

                str = gst_structure_get_string(new_pad_struct, "sprop-parameter-sets");
                auto sprop_parameter_sets = (str)?string(str):string();

                // Only parse sprop-parameter-sets if it exists and is non-empty
                if(!sprop_parameter_sets.empty())
                {
                    auto parts = r_string_utils::split(sprop_parameter_sets, ',');
                    if(parts.size() >= 2)
                    {
                        h264_info.sprop_sps = parts[0];
                        h264_info.sprop_pps = parts[1];
                    }
                    else
                    {
                        R_LOG_WARNING("H264 sprop-parameter-sets field is malformed or incomplete");
                        h264_info.sprop_sps = string();
                        h264_info.sprop_pps = string();
                    }
                }
                else
                {
                    h264_info.sprop_sps = string();
                    h264_info.sprop_pps = string();
                }

                h264_info.packetization_mode = 0;
                gst_structure_get_int(new_pad_struct, "packetization-mode", &h264_info.packetization_mode);

                si.encoding = H264_ENCODING;
                si.h264.set_value(h264_info);

                _attach_h264_video_pipeline(new_pad);

                _h264_nal_parser = gst_h264_nal_parser_new();
            }
            else if(has_encoding && encoding == H265_ENCODING)
            {
                r_h265_info h265_info;
                auto str = gst_structure_get_string(new_pad_struct, "sprop-vps");
                h265_info.sprop_vps = (str)?string(str):string();
                str = gst_structure_get_string(new_pad_struct, "sprop-sps");
                h265_info.sprop_sps = (str)?string(str):string();
                str = gst_structure_get_string(new_pad_struct, "sprop-pps");
                h265_info.sprop_pps = (str)?string(str):string();

                si.encoding = H265_ENCODING;
                si.h265.set_value(h265_info);

                _attach_h265_video_pipeline(new_pad);

                _h265_nal_parser = gst_h265_parser_new();
            }
        }
        else if(si.media == AUDIO_MEDIA)
        {
            r_nullable<int> clock_rate;

            int value;
            if(gst_structure_get_int(new_pad_struct, "clock-rate", &value) == TRUE)
                clock_rate.set_value(value);

            if(has_encoding && encoding == AAC_LATM_ENCODING)
            {
                r_aac_info aac_info;
                aac_info.clock_rate = clock_rate;

                si.encoding = AAC_LATM_ENCODING;
                si.aac.set_value(aac_info);

                _attach_aac_audio_pipeline(new_pad, encoding);
            }
            else if(has_encoding && encoding == AAC_GENERIC_ENCODING)
            {
                r_aac_info aac_info;
                aac_info.clock_rate = clock_rate;

                si.encoding = AAC_GENERIC_ENCODING;
                si.aac.set_value(aac_info);

                _attach_aac_audio_pipeline(new_pad, encoding);
            }
            else if(has_encoding && encoding == PCMU_ENCODING)
            {
                r_pcmu_info pcmu_info;
                pcmu_info.clock_rate = clock_rate;

                si.encoding = PCMU_ENCODING;
                si.pcmu.set_value(pcmu_info);

                _attach_mulaw_audio_pipeline(new_pad);
            }
            else if(has_encoding && encoding == PCMA_ENCODING)
            {
                r_pcma_info pcma_info;
                pcma_info.clock_rate = clock_rate;

                si.encoding = PCMA_ENCODING;
                si.pcma.set_value(pcma_info);

                _attach_alaw_audio_pipeline(new_pad);
            }

            if(!has_encoding)
            {
                if(si.payload == 0)
                {
                    r_pcmu_info pcmu_info;
                    pcmu_info.clock_rate = clock_rate;

                    si.encoding = PCMU_ENCODING;
                    si.pcmu.set_value(pcmu_info);

                    _attach_mulaw_audio_pipeline(new_pad);
                }
                else if(si.payload == 8)
                {
                    r_pcma_info pcma_info;
                    pcma_info.clock_rate = clock_rate;

                    si.encoding = PCMA_ENCODING;
                    si.pcma.set_value(pcma_info);

                    _attach_alaw_audio_pipeline(new_pad);
                }
            }
        }

        _sample_context._src_pad_info[si.media] = si;

        if(!_pad_added_cb.is_null())
            _pad_added_cb.value()(si.media, si);
    }
}

void r_gst_source::_attach_h264_video_pipeline(GstPad* new_pad)
{
    GstElement* v_depay = gst_element_factory_make("rtph264depay", (_name_prefix + "rtph264depay").c_str());

    GstElement* v_parser = gst_element_factory_make("h264parse", (_name_prefix + "h264parse").c_str());
    g_object_set(G_OBJECT(v_parser), "config-interval", -1, NULL);

    _v_appsink = gst_element_factory_make("appsink", (_name_prefix + "v_appsink").c_str());

    g_object_set(G_OBJECT(_v_appsink), "emit-signals", TRUE, "sync", FALSE, NULL);

    gst_bin_add_many(GST_BIN(_pipeline), v_depay, v_parser, _v_appsink, NULL);

    gst_element_sync_state_with_parent(v_depay);
    gst_element_sync_state_with_parent(v_parser);
    gst_element_sync_state_with_parent(_v_appsink);

    // Don't force a specific stream-format between depay and parser
    // Let the depayloader output whatever format it naturally produces (avc or byte-stream)
    // The parser will normalize it to byte-stream for us
    gst_element_link(v_depay, v_parser);

    raii_ptr<GstCaps> parser_filter_caps(
        gst_caps_new_simple(
            "video/x-h264",
            "stream-format", G_TYPE_STRING, "byte-stream",
            "alignment", G_TYPE_STRING, "au",
            NULL
        ),
        [](GstCaps* caps){gst_caps_unref(caps);}
    );

    gst_element_link_filtered(v_parser, _v_appsink, parser_filter_caps.get());

    raii_ptr<GstPad> v_depay_sink_pad(
        gst_element_get_static_pad(v_depay, "sink"),
        [](GstPad* pad){gst_object_unref(pad);}
    );

    GstPadLinkReturn ret = gst_pad_link(new_pad, v_depay_sink_pad.get());

    if(GST_PAD_LINK_FAILED(ret))
        R_LOG_ERROR("VIDEO PAD LINK FAILED");

    g_signal_connect(_v_appsink, "new-sample", G_CALLBACK(_new_video_sample), this);
}

void r_gst_source::_attach_h265_video_pipeline(GstPad* new_pad)
{
    GstElement* v_depay = gst_element_factory_make("rtph265depay", (_name_prefix + "rtph265depay").c_str());

    GstElement* v_parser = gst_element_factory_make("h265parse", (_name_prefix + "h265parse").c_str());
    g_object_set(G_OBJECT(v_parser), "config-interval", -1, NULL);

    _v_appsink = gst_element_factory_make("appsink", (_name_prefix + "v_appsink").c_str());

    g_object_set(G_OBJECT(_v_appsink), "emit-signals", TRUE, "sync", FALSE, NULL);

    gst_bin_add_many(GST_BIN(_pipeline), v_depay, v_parser, _v_appsink, NULL);

    gst_element_sync_state_with_parent(v_depay);
    gst_element_sync_state_with_parent(v_parser);
    gst_element_sync_state_with_parent(_v_appsink);

    // Don't force a specific stream-format between depay and parser
    // Let the depayloader output whatever format it naturally produces (hvc1, hev1, or byte-stream)
    // The parser will normalize it to byte-stream for us
    gst_element_link(v_depay, v_parser);

    raii_ptr<GstCaps> parser_filter_caps(
        gst_caps_new_simple(
            "video/x-h265",
            "stream-format", G_TYPE_STRING, "byte-stream",
            "alignment", G_TYPE_STRING, "au",
            NULL
        ),
        [](GstCaps* caps){gst_caps_unref(caps);}
    );

    gst_element_link_filtered(v_parser, _v_appsink, parser_filter_caps.get());

    raii_ptr<GstPad> v_depay_sink_pad(
        gst_element_get_static_pad(v_depay, "sink"),
        [](GstPad* pad){gst_object_unref(pad);}
    );

    GstPadLinkReturn ret = gst_pad_link(new_pad, v_depay_sink_pad.get());

    if(GST_PAD_LINK_FAILED(ret))
        R_LOG_ERROR("VIDEO PAD LINK FAILED");

    g_signal_connect(_v_appsink, "new-sample", G_CALLBACK(_new_video_sample), this);
}

void r_gst_source::_attach_aac_audio_pipeline(GstPad* new_pad, r_encoding encoding)
{
    GstElement* a_depay = (encoding==AAC_LATM_ENCODING)?gst_element_factory_make("rtpmp4adepay", (_name_prefix + "rtpmp4adepay").c_str()):gst_element_factory_make("rtpmp4gdepay", (_name_prefix + "rtpmp4gdepay").c_str());

    GstElement* a_parser = gst_element_factory_make("aacparse", (_name_prefix + "aacparse").c_str());

    _a_appsink = gst_element_factory_make("appsink", (_name_prefix + "a_appsink").c_str());
    g_object_set(G_OBJECT(_a_appsink), "emit-signals", TRUE, "sync", FALSE, NULL);

    gst_bin_add_many(GST_BIN(_pipeline), a_depay, a_parser, _a_appsink, NULL);

    gst_element_sync_state_with_parent(a_depay);
    gst_element_sync_state_with_parent(a_parser);
    gst_element_sync_state_with_parent(_a_appsink);

    gst_element_link_many(a_depay, a_parser, _a_appsink, NULL);

    raii_ptr<GstPad> a_depay_sink_pad(
        gst_element_get_static_pad(a_depay, "sink"),
        [](GstPad* pad){gst_object_unref(pad);}
    );

    GstPadLinkReturn ret = gst_pad_link(new_pad, a_depay_sink_pad.get());

    if(GST_PAD_LINK_FAILED(ret))
        R_LOG_ERROR("AUDIO PAD LINK FAILED aac");

    g_signal_connect(_a_appsink, "new-sample", G_CALLBACK(_new_audio_sample), this);
}

void r_gst_source::_attach_mulaw_audio_pipeline(GstPad* new_pad)
{
    GstElement* a_depay = gst_element_factory_make("rtppcmudepay", (_name_prefix + "rtppcmudepay").c_str());

    // Check if element creation succeeded
    if(!a_depay)
    {
        R_LOG_ERROR("Failed to create rtppcmudepay element");
        return;
    }

    _a_appsink = gst_element_factory_make("appsink", (_name_prefix + "a_appsink").c_str());
    g_object_set(G_OBJECT(_a_appsink), "emit-signals", TRUE, "sync", FALSE, NULL);

    gst_bin_add_many(GST_BIN(_pipeline), a_depay, _a_appsink, NULL);

    gst_element_sync_state_with_parent(a_depay);
    gst_element_sync_state_with_parent(_a_appsink);

    gst_element_link_many(a_depay, _a_appsink, NULL);

    raii_ptr<GstPad> a_depay_sink_pad(
        gst_element_get_static_pad(a_depay, "sink"),
        [](GstPad* pad){gst_object_unref(pad);}
    );

    GstPadLinkReturn ret = gst_pad_link(new_pad, a_depay_sink_pad.get());

    if(GST_PAD_LINK_FAILED(ret))
        R_LOG_ERROR("MULAW AUDIO PAD LINK FAILED: %d", ret);

    g_signal_connect(_a_appsink, "new-sample", G_CALLBACK(_new_audio_sample), this);
}

void r_gst_source::_attach_alaw_audio_pipeline(GstPad* new_pad)
{
    GstElement* a_depay = gst_element_factory_make("rtppcmadepay", (_name_prefix + "rtppcmadepay").c_str());

    // Check if element creation succeeded
    if(!a_depay)
    {
        R_LOG_ERROR("Failed to create rtppcmadepay element");
        return;
    }

    _a_appsink = gst_element_factory_make("appsink", (_name_prefix + "a_appsink").c_str());
    g_object_set(G_OBJECT(_a_appsink), "emit-signals", TRUE, "sync", FALSE, NULL);

    gst_bin_add_many(GST_BIN(_pipeline), a_depay, _a_appsink, NULL);

    gst_element_sync_state_with_parent(a_depay);
    gst_element_sync_state_with_parent(_a_appsink);

    gst_element_link_many(a_depay, _a_appsink, NULL);

    raii_ptr<GstPad> a_depay_sink_pad(
        gst_element_get_static_pad(a_depay, "sink"),
        [](GstPad* pad){gst_object_unref(pad);}
    );

    GstPadLinkReturn ret = gst_pad_link(new_pad, a_depay_sink_pad.get());

    if(GST_PAD_LINK_FAILED(ret))
        R_LOG_ERROR("ALAW AUDIO PAD LINK FAILED: %d", ret);

    g_signal_connect(_a_appsink, "new-sample", G_CALLBACK(_new_audio_sample), this);
}

GstFlowReturn r_gst_source::_new_video_sample(GstElement* elt, r_gst_source* src)
{
    lock_guard<mutex> g(src->_sample_cb_lock);

    raii_ptr<GstSample> sample(
        gst_app_sink_pull_sample(GST_APP_SINK(elt)),
        [](GstSample* sample){gst_sample_unref(sample);}
    );

    // Simulated failure: silently drop samples after the deadline.
    // The recording context will stop seeing updates and dead() will trigger after 20s.
    if(std::chrono::steady_clock::now() >= src->_sim_fail_at)
        return GST_FLOW_OK;

    GstSegment* seg = gst_sample_get_segment(sample.get());

    auto result = GST_FLOW_OK;

    try
    {
        r_gst_buffer buffer(gst_sample_get_buffer(sample.get()));

        auto info = buffer.map(r_gst_buffer::MT_READ);

        uint32_t ft = (src->_h264_nal_parser)?src->_parse_h264(src->_h264_nal_parser, info.data(), info.size()):src->_parse_h265(src->_h265_nal_parser, info.data(), info.size());

        bool is_picture = (src->_h264_nal_parser)?src->_is_h264_picture(ft):src->_is_h265_picture(ft);

        bool key = is_picture && !GST_BUFFER_FLAG_IS_SET(buffer.get(), GST_BUFFER_FLAG_DELTA_UNIT);

        auto sample_pts = GST_BUFFER_PTS(buffer.get());
        bool has_pts = (sample_pts != GST_CLOCK_TIME_NONE);
        auto sample_dts = GST_BUFFER_DTS(buffer.get());

        // OK, this is kind of a workaround for a specific axis camera. Basically, we see an
        // access unit containing an SEI but with a valid timestamp and then immediately after
        // we see an access unit with an IDR but with an invalid timestamp. So, we're detecting
        // that here and buffering the SEI timestamp... which we will re-use for the IDR. Its clear
        // to me that the intention of the camera was to have the SEI be in the same access unit as
        // the IDR, but gstreamer is not doing that.
        src->_sei_ts_hack(buffer.get(), has_pts, is_picture, sample_pts);

        // NOTE: every buffer is forwarded, picture or not. An earlier attempt
        // to drop non-picture AUs here caused macroblocking: is_picture comes
        // from a NAL walk that can misdetect (notably on large multi-slice
        // frames), and a misdetection became silent loss of reference frames
        // in storage AND restream. is_picture is safe for the cosmetic `key`
        // flag, but never as a drop gate.

        if(!has_pts && src->_last_valid_v_sample_pts_set)
        {
            // A buffer with no pts: interpolate one frame interval past the
            // last valid pts. (This was previously +1 ns, which collapses to
            // the same millisecond downstream and reads as a doubled frame.)
            sample_pts = src->_last_valid_v_sample_pts + src->_v_pts_interval_est;
            has_pts = true;
        }

        if(has_pts)
        {
            GstClockTime base_time = gst_element_get_base_time(src->_pipeline);
            GstClockTime absolute_ns = sample_pts + base_time;

            // first, save gstreamers time info into the sample context...
            gst_time_info ti;
            ti.pts = sample_pts;
            ti.pts_running_time = GST_TIME_AS_MSECONDS(gst_segment_to_running_time(seg, GST_FORMAT_TIME, ti.pts));
            ti.dts = sample_dts;
            ti.dts_running_time = GST_TIME_AS_MSECONDS(gst_segment_to_running_time(seg, GST_FORMAT_TIME, ti.dts));
            ti.abs_pts = GST_TIME_AS_MSECONDS(absolute_ns);

            src->_sample_context._gst_time_info = ti;

            if(!src->_sample_sent)
            {
                // Compute stream_start_time by anchoring the first frame's PTS to current wall-clock time.
                // This ensures that (stream_start_time + pts) yields correct wall-clock timestamps for all
                // subsequent frames, regardless of whether the camera's PTS starts at 0 or uses large offsets.
                auto now_ms = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
                auto first_pts_ms = (int64_t)GST_TIME_AS_MSECONDS(sample_pts);
                src->_sample_context._stream_start_time = now_ms - first_pts_ms;
            }

            if(!src->_video_sample_cb.is_null())
            {
                src->_video_sample_cb.value()(src->_sample_context, buffer, key, (int64_t)GST_TIME_AS_MSECONDS(sample_pts));
                src->_sample_sent = true;
                src->_video_sample_sent = true;
            }
        }

        if(has_pts)
        {
            // Track the observed frame interval so pts-less buffers can be
            // interpolated at the stream's real cadence. EMA over plausible
            // deltas only (8-200 ms ≈ 5-125 fps): the raw delta stream also
            // contains pathological 0/1 ms pairs and the post-pair holes, and
            // learning from those makes interpolated stamps overshoot real
            // frames (observed as ~40 ms backwards pts).
            if(src->_last_valid_v_sample_pts_set && sample_pts > src->_last_valid_v_sample_pts)
            {
                uint64_t d = sample_pts - src->_last_valid_v_sample_pts;
                if(d >= 8 * GST_MSECOND && d <= 200 * GST_MSECOND)
                    src->_v_pts_interval_est = ((src->_v_pts_interval_est * 7) + d) / 8;
            }
            src->_last_valid_v_sample_pts = sample_pts;
            src->_last_valid_v_sample_pts_set = true;
        }
    }
    catch(const r_exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
        result = GST_FLOW_ERROR;
    }

    return result;
}

GstFlowReturn r_gst_source::_new_audio_sample(GstElement* elt, r_gst_source* src)
{
    lock_guard<mutex> g(src->_sample_cb_lock);

    raii_ptr<GstSample> sample(
        gst_app_sink_pull_sample(GST_APP_SINK(elt)),
        [](GstSample* sample){gst_sample_unref(sample);}
    );

    // Simulated failure: silently drop samples after the deadline.
    if(std::chrono::steady_clock::now() >= src->_sim_fail_at)
        return GST_FLOW_OK;

    GstSegment* seg = gst_sample_get_segment(sample.get());

    auto result = GST_FLOW_OK;

    try
    {
        r_gst_buffer buffer(gst_sample_get_buffer(sample.get()));

        // G.711 with a camera's own frame header in front (r_g711_header_filter): the header goes here, before
        // anything records, restreams or sends it.
        auto audio_pad = src->_sample_context._src_pad_info.find(AUDIO_MEDIA);
        if(audio_pad != src->_sample_context._src_pad_info.end() &&
           (audio_pad->second.encoding == PCMA_ENCODING || audio_pad->second.encoding == PCMU_ENCODING))
        {
            size_t header = 0, total = 0;
            {
                auto peek = buffer.map(r_gst_buffer::MT_READ);
                total = peek.size();
                header = src->_g711_filter.header_to_strip(peek.data(), total);
            }
            if(src->_g711_filter.just_confirmed())
            {
                if(src->_g711_filter.resumes() == 0)
                    R_LOG_INFO("%sG.711 audio with a %d-byte vendor header before its samples: removing it", src->_name_prefix.c_str(), (int)header);
                else if(src->_g711_filter.resumes() <= 3)
                    R_LOG_INFO("%sG.711 audio: the vendor header is back on every packet; removing it again", src->_name_prefix.c_str());
            }
            // A camera that keeps sending odd packets is said three times, not every few seconds.
            if(src->_g711_filter.just_paused() && src->_g711_filter.resumes() < 3)
                R_LOG_WARNING("%sG.711 audio: a packet without the vendor header; judging the stream again", src->_name_prefix.c_str());
            if(src->_g711_filter.just_stopped())
                R_LOG_WARNING("%sG.711 audio: packets without the vendor header again; no longer removing it", src->_name_prefix.c_str());
            if(header > 0)
            {
                GstBuffer* stripped = gst_buffer_copy_region(buffer.get(), GST_BUFFER_COPY_ALL, header, total - header);
                if(stripped)
                {
                    // A region that doesn't start at 0 gets no timestamps from the copy: the original's still hold
                    // (the header takes no time), and the duration is the samples' alone.
                    GstBuffer* orig = buffer.get();
                    GST_BUFFER_PTS(stripped) = GST_BUFFER_PTS(orig);
                    GST_BUFFER_DTS(stripped) = GST_BUFFER_DTS(orig);
                    GST_BUFFER_DURATION(stripped) = GST_BUFFER_DURATION_IS_VALID(orig) ?
                        gst_util_uint64_scale(GST_BUFFER_DURATION(orig), total - header, total) : GST_CLOCK_TIME_NONE;
                    buffer = r_gst_buffer(stripped);
                    gst_buffer_unref(stripped);
                }
            }
        }

        auto info = buffer.map(r_gst_buffer::MT_READ);

        auto sample_pts = GST_BUFFER_PTS(buffer.get());
        bool has_pts = (sample_pts != GST_CLOCK_TIME_NONE);
        bool sample_dts = GST_BUFFER_DTS(buffer.get());

        if(!has_pts && src->_last_valid_a_sample_pts_set)
        {
            sample_pts = src->_last_valid_a_sample_pts + 1;
            has_pts = true;
        }

        if(has_pts)
        {
            GstClockTime base_time = gst_element_get_base_time(src->_pipeline);
            GstClockTime absolute_ns = sample_pts + base_time;

            // first, save gstreamers time info into the sample context...
            gst_time_info ti;
            ti.pts = sample_pts;
            ti.pts_running_time = GST_TIME_AS_MSECONDS(gst_segment_to_running_time(seg, GST_FORMAT_TIME, ti.pts));
            ti.dts = sample_dts;
            ti.dts_running_time = GST_TIME_AS_MSECONDS(gst_segment_to_running_time(seg, GST_FORMAT_TIME, ti.dts));
            ti.abs_pts = GST_TIME_AS_MSECONDS(absolute_ns);

            src->_sample_context._gst_time_info = ti;

            if(!src->_sample_sent)
            {
                // Compute stream_start_time by anchoring the first frame's PTS to current wall-clock time.
                // This ensures that (stream_start_time + pts) yields correct wall-clock timestamps for all
                // subsequent frames, regardless of whether the camera's PTS starts at 0 or uses large offsets.
                auto now_ms = duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count();
                auto first_pts_ms = (int64_t)GST_TIME_AS_MSECONDS(sample_pts);
                src->_sample_context._stream_start_time = now_ms - first_pts_ms;
            }

            if(!src->_audio_sample_sent)
                src->_parse_audio_sink_caps();

            if(!src->_audio_sample_cb.is_null())
            {
                src->_audio_sample_cb.value()(src->_sample_context, buffer, true, (int64_t)GST_TIME_AS_MSECONDS(sample_pts));
                src->_sample_sent = true;
                src->_audio_sample_sent = true;
            }
        }

        if(has_pts)
        {
            src->_last_valid_a_sample_pts = sample_pts;
            src->_last_valid_a_sample_pts_set = true;
        }
    }
    catch(const r_exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
        result = GST_FLOW_ERROR;
    }

    return result;
}

void r_gst_source::_switch_off_ended()
{
    if(!_ended)
        return;
    // Once this returns no ended callback is running or will run: the handler calls it holding this lock.
    std::lock_guard<std::mutex> g(_ended->m);
    _ended->on = false;
    _ended->cb = nullptr;
}

GstBusSyncReply r_gst_source::_bus_sync_handlerS(GstBus*, GstMessage* message, gpointer data)
{
    try
    {
        auto type = GST_MESSAGE_TYPE(message);
        if(type != GST_MESSAGE_EOS && type != GST_MESSAGE_ERROR && type != GST_MESSAGE_WARNING)
            return GST_BUS_PASS;
        std::string why = "the camera ended the stream";
        if(type == GST_MESSAGE_ERROR)
        {
            GError* err = nullptr;
            gst_message_parse_error(message, &err, nullptr);
            why = std::string("the stream failed: ") + (err && err->message ? err->message : "unknown error");
            if(err)
                g_error_free(err);
        }
        else if(type == GST_MESSAGE_WARNING)
        {
            // rtspsrc says the connection is gone ("The server closed the connection.", or a read that failed) with a
            // resource-read warning, and sends EOS downstream; the pipeline's own EOS comes only once every sink has
            // it, and never when none is linked yet. Any other warning is only logged, as before.
            auto from = GST_MESSAGE_SRC(message);
            if(!from || !GST_IS_ELEMENT(from) || std::string(GST_OBJECT_NAME(from)) != "src")
                return GST_BUS_PASS;
            GError* err = nullptr;
            gchar* debug = nullptr;
            gst_message_parse_warning(message, &err, &debug);
            bool read_failed = err && g_error_matches(err, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_READ);
            std::string detail = debug ? debug : "";
            if(err)
                g_error_free(err);
            g_free(debug);
            if(!read_failed)
                return GST_BUS_PASS;
            auto nl = detail.rfind('\n');
            why = "the camera's connection ended: " + (nl == std::string::npos ? detail : detail.substr(nl + 1));
        }
        auto& state = *static_cast<std::shared_ptr<_ended_state>*>(data);
        std::lock_guard<std::mutex> g(state->m);
        // Once per connection: an error usually follows another.
        if(state->on && !state->reported && state->cb)
        {
            state->reported = true;
            state->cb(why);
        }
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
    }
    // The watch (where a main loop runs) still sees it.
    return GST_BUS_PASS;
}

gboolean r_gst_source::_bus_callbackS(GstBus* bus, GstMessage* message, gpointer data)
{
    try
    {
        return ((r_gst_source*)data)->_bus_callback(bus, message);
    }
    catch(const std::exception& e)
    {
        R_LOG_EXCEPTION_AT(e, __FILE__, __LINE__);
        g_set_error(NULL, GST_STREAM_ERROR, GST_STREAM_ERROR_FAILED, "bus callback error");
    }

    return FALSE;
}

static bool _is_pipeline_msg(GstElement* pipeline, GstMessage* msg)
{
    return GST_MESSAGE_SRC(msg) == GST_OBJECT(pipeline);
}

static bool _is_state_change_msg(GstMessage* msg)
{
    return msg->type == GST_MESSAGE_STATE_CHANGED;
}

gboolean r_gst_source::_bus_callback(GstBus* bus, GstMessage* message)
{
    if(_is_pipeline_msg(_pipeline, message) && _is_state_change_msg(message))
    {
        GstState from, to, pending;
        gst_message_parse_state_changed(message, &from, &to, &pending);

        if(to == GST_STATE_READY)
        {
            if(!_ready_cb.is_null())
                _ready_cb.value()();
        }
    }

    // Handle errors and retry with short-header if needed
    // Only retry on errors that occur before streaming starts (before first sample)
    if(message->type == GST_MESSAGE_ERROR)
    {
        GError* err = nullptr;
        gchar* debug_info = nullptr;
        gst_message_parse_error(message, &err, &debug_info);

        R_LOG_ERROR("GStreamer error: %s (debug: %s)", err->message, debug_info ? debug_info : "none");

        // Only retry if this is the first attempt AND we haven't received any samples yet
        if(!_retry_attempted && !_sample_sent)
        {
            R_LOG_INFO("Retrying RTSP connection with short-header=true for legacy camera compatibility");

            // Clean up error info
            g_error_free(err);
            g_free(debug_info);

            // Stop current pipeline and retry. stop() resets the retry flags
            // for the next connection, so set them after it: set before, the
            // retry's own failure retried again, and a camera that refuses
            // the connection (a transport it won't do, a 403) was reconnected
            // in a tight loop, thousands of times a second.
            stop();
            _retry_attempted = true;
            _use_short_header = true;
            play();
        }
        else
        {
            // Already retried or streaming has started, just log the error
            if(_sample_sent)
                R_LOG_ERROR("RTSP error after streaming started - not retrying");
            else
                R_LOG_ERROR("RTSP connection failed even with short-header=true");
            g_error_free(err);
            g_free(debug_info);
        }
    }

    return TRUE;
}

void r_gst_source::_on_sdp_callbackS(GstElement* src, GstSDPMessage* sdp, gpointer data)
{
    try
    {
        ((r_gst_source*)data)->_on_sdp_callback(src, sdp);
    }
    catch(const std::exception& e)
    {
        R_LOG_ERROR("%s", e.what());
        g_set_error(NULL, GST_STREAM_ERROR, GST_STREAM_ERROR_FAILED, "sdp callback error");
    }
}

void r_gst_source::_on_sdp_callback(GstElement* src, GstSDPMessage* sdp)
{
    // For details on each field in GstSDPMessage see:
    // https://gstreamer.freedesktop.org/documentation/sdp/gstsdpmessage.html?gi-language=c

    auto sdp_txt = gst_sdp_message_as_text(sdp);

    _sample_context._sdp_text = string(sdp_txt);

    g_free(sdp_txt);

    // Only this stream's: a source can play one stream after another (View plays live and recordings with the same one),
    // and the next may have another codec.
    map<string, r_sdp_media> medias;

    for(unsigned int i = 0; i < sdp->medias->len; ++i)
    {
        auto m = &g_array_index(sdp->medias, GstSDPMedia, i);

        r_sdp_media media;

        auto media_str = r_string_utils::to_lower(string(m->media));

        if(media_str == "video")
            media.type = VIDEO_MEDIA;
        else if(media_str == "audio")
            media.type = AUDIO_MEDIA;
        else continue;

        // Note: If its a GArray of object pointers you use & in front of g_array_index

        for(unsigned int ii = 0; ii < m->fmts->len; ++ii)
        {
            // Note: for a string (gchar*) dont put prefix & on g_array_index
            try
            {
                media.formats.push_back(stoi(string(g_array_index(m->fmts, gchar*, ii))));
            }
            catch(const std::exception& e)
            {
                R_LOG_WARNING("SDP parsing: Invalid format number, skipping: %s", e.what());
            }
        }

        for(unsigned int ii = 0; ii < m->attributes->len; ++ii)
        {
            auto attr = &g_array_index(m->attributes, GstSDPAttribute, ii);

            string attr_key(attr->key);
            string attr_val(attr->value);

            // Note: we might want to parse fmtp lines here as well. fmtp attributes occur for each
            // available video stream and are slightly different for h.264
            // fmtp==96 packetization-mode=1;profile-level-id=64000a;sprop-parameter-sets=Z2QACqzZRifmwFqAgICgAAB9IAAXcAHiRLLA,aOvjyyLA
            // and h.265
            // fmtp==96 sprop-vps=QAEMAf//AWAAAAMAkAAAAwAAAwAelZgJ;sprop-sps=QgEBAWAAAAMAkAAAAwAAAwAeoDCDn1llZrkyvAWoCAgIIAAAfSAAC7gB;sprop-pps=RAHBc9GJ

            if(attr_key == "rtpmap")
            {
                // a=rtpmap:96 H264/90000
                try
                {
                    auto outer_parts = r_string_utils::split(attr_val, " ");
                    if(outer_parts.size() < 2)
                    {
                        R_LOG_WARNING("SDP parsing: rtpmap malformed, expected 'PT encoding/clock', got: %s", attr_val.c_str());
                        continue;
                    }

                    auto inner_parts = r_string_utils::split(outer_parts[1], "/");
                    if(inner_parts.size() < 2)
                    {
                        R_LOG_WARNING("SDP parsing: rtpmap encoding malformed, expected 'encoding/clock', got: %s", outer_parts[1].c_str());
                        continue;
                    }

                    r_rtp_map rtpmap;
                    rtpmap.encoding = str_to_encoding(inner_parts[0]);
                    rtpmap.time_base = stoi(inner_parts[1]);
                    int payload_type = stoi(outer_parts[0]);
                    media.rtpmaps.insert(make_pair(payload_type, rtpmap));
                }
                catch(const std::exception& e)
                {
                    R_LOG_WARNING("SDP parsing: Failed to parse rtpmap '%s': %s", attr_val.c_str(), e.what());
                }
            }
            else if(attr_key == "fmtp")
            {
                auto outer_parts = r_string_utils::split(attr_val, " ");
                if(outer_parts.size() < 2)
                {
                    R_LOG_WARNING("SDP parsing: fmtp malformed, expected 'PT params', got: %s", attr_val.c_str());
                    continue;
                }

                auto inner_parts = r_string_utils::split(outer_parts[1], ";");
                for(auto nvp : inner_parts)
                {
                    auto parts = r_string_utils::split(nvp, "=");
                    if(parts.size() == 2)
                    {
                        auto key = r_string_utils::strip(parts[0]);
                        auto val = r_string_utils::strip(parts[1]);
                        // Normalize H.264 sprop-parameter-sets into sprop-sps and sprop-pps
                        // to match H.265 attribute naming convention
                        if(key == "sprop-parameter-sets")
                        {
                            auto sprop_parts = r_string_utils::split(val, ",");
                            if(sprop_parts.size() >= 2)
                            {
                                media.attributes.insert(make_pair("sprop-sps", sprop_parts[0]));
                                media.attributes.insert(make_pair("sprop-pps", sprop_parts[1]));
                            }
                        }
                        else
                            media.attributes.insert(make_pair(key, val));
                    }
                }
            }
            else media.attributes.insert(make_pair(r_string_utils::strip(attr_key), r_string_utils::strip(attr_val)));
        }

        medias.insert(make_pair(string(m->media), media));
    }

    {
        // A stop() that gave up waiting can leave a sample callback of the last stream still reading the old ones.
        lock_guard<mutex> g(_sample_cb_lock);
        _sample_context._sdp_medias = medias;
    }

    if(!_sdp_media_cb.is_null())
        _sdp_media_cb.value()(medias);
}

uint32_t r_gst_source::_parse_h264(GstH264NalParser* parser, const uint8_t* p, size_t size)
{
    uint32_t elements = 0;

    size_t pos = 0;

    GstH264NalUnit nal_unit;
    while(pos < size)
    {
        gst_h264_parser_identify_nalu(parser, p, (guint)pos, (guint)size, &nal_unit);

        if(nal_unit.type == GST_H264_NAL_UNKNOWN)
            elements |= (uint32_t)H264_NT::UNKNOWN;
        else if(nal_unit.type == GST_H264_NAL_SLICE)
            elements |= (uint32_t)H264_NT::SLICE;
        else if(nal_unit.type == GST_H264_NAL_SLICE_DPA)
            elements |= (uint32_t)H264_NT::SLICE_DPA;
        else if(nal_unit.type == GST_H264_NAL_SLICE_DPB)
            elements |= (uint32_t)H264_NT::SLICE_DPB;
        else if(nal_unit.type == GST_H264_NAL_SLICE_DPC)
            elements |= (uint32_t)H264_NT::SLICE_DPC;
        else if(nal_unit.type == GST_H264_NAL_SLICE_IDR)
            elements |= (uint32_t)H264_NT::SLICE_IDR;
        else if(nal_unit.type == GST_H264_NAL_SEI)
            elements |= (uint32_t)H264_NT::SEI;
        else if(nal_unit.type == GST_H264_NAL_SPS)
            elements |= (uint32_t)H264_NT::SPS;
        else if(nal_unit.type == GST_H264_NAL_PPS)
            elements |= (uint32_t)H264_NT::PPS;
        else if(nal_unit.type == GST_H264_NAL_AU_DELIMITER)
            elements |= (uint32_t)H264_NT::AU_DELIMITER;
        else if(nal_unit.type == GST_H264_NAL_SEQ_END)
            elements |= (uint32_t)H264_NT::SEQ_END;
        else if(nal_unit.type == GST_H264_NAL_STREAM_END)
            elements |= (uint32_t)H264_NT::STREAM_END;
        else if(nal_unit.type == GST_H264_NAL_FILLER_DATA)
            elements |= (uint32_t)H264_NT::FILLER_DATA;
        else if(nal_unit.type == GST_H264_NAL_SPS_EXT)
            elements |= (uint32_t)H264_NT::SPS_EXT;
        else if(nal_unit.type == GST_H264_NAL_PREFIX_UNIT)
            elements |= (uint32_t)H264_NT::PREFIX_UNIT;
        else if(nal_unit.type == GST_H264_NAL_SUBSET_SPS)
            elements |= (uint32_t)H264_NT::SUBSET_SPS;
        else if(nal_unit.type == GST_H264_NAL_DEPTH_SPS)
            elements |= (uint32_t)H264_NT::DEPTH_SPS;
        else if(nal_unit.type == GST_H264_NAL_SLICE_AUX)
            elements |= (uint32_t)H264_NT::SLICE_AUX;
        else if(nal_unit.type == GST_H264_NAL_SLICE_EXT)
            elements |= (uint32_t)H264_NT::SLICE_EXT;
        else if(nal_unit.type == GST_H264_NAL_SLICE_DEPTH)
            elements |= (uint32_t)H264_NT::SLICE_DEPTH;

        gst_h264_parser_parse_nal(parser, &nal_unit);

        pos = nal_unit.offset + nal_unit.size;
    }

    return elements;
}

uint32_t r_gst_source::_parse_h265(GstH265Parser* parser, const uint8_t* p, size_t size)
{
    uint32_t elements = 0;
    size_t pos = 0;

    GstH265NalUnit nal_unit;
    while(pos < size)
    {
        gst_h265_parser_identify_nalu(parser, p, (guint)pos, (guint)size, &nal_unit);

        if(nal_unit.type == GST_H265_NAL_SLICE_TRAIL_N)
            elements |= (uint32_t)H265_NT::SLICE_TRAIL_N;
        else if(nal_unit.type == GST_H265_NAL_SLICE_TRAIL_R)
            elements |= (uint32_t)H265_NT::SLICE_TRAIL_R;
        else if(nal_unit.type == GST_H265_NAL_SLICE_TSA_N)
            elements |= (uint32_t)H265_NT::SLICE_TSA_N;
        else if(nal_unit.type == GST_H265_NAL_SLICE_TSA_R)
            elements |= (uint32_t)H265_NT::SLICE_TSA_R;
        else if(nal_unit.type == GST_H265_NAL_SLICE_STSA_N)
            elements |= (uint32_t)H265_NT::SLICE_STSA_N;
        else if(nal_unit.type == GST_H265_NAL_SLICE_STSA_R)
            elements |= (uint32_t)H265_NT::SLICE_STSA_R;
        else if(nal_unit.type == GST_H265_NAL_SLICE_RADL_N)
            elements |= (uint32_t)H265_NT::SLICE_RADL_N;
        else if(nal_unit.type == GST_H265_NAL_SLICE_RADL_R)
            elements |= (uint32_t)H265_NT::SLICE_RADL_R;
        else if(nal_unit.type == GST_H265_NAL_SLICE_RASL_N)
            elements |= (uint32_t)H265_NT::SLICE_RASL_N;
        else if(nal_unit.type == GST_H265_NAL_SLICE_RASL_R)
            elements |= (uint32_t)H265_NT::SLICE_RASL_R;
        else if(nal_unit.type == GST_H265_NAL_SLICE_BLA_W_LP)
            elements |= (uint32_t)H265_NT::SLICE_BLA_W_LP;
        else if(nal_unit.type == GST_H265_NAL_SLICE_BLA_W_RADL)
            elements |= (uint32_t)H265_NT::SLICE_BLA_W_RADL;
        else if(nal_unit.type == GST_H265_NAL_SLICE_BLA_N_LP)
            elements |= (uint32_t)H265_NT::SLICE_BLA_N_LP;
        else if(nal_unit.type == GST_H265_NAL_SLICE_IDR_W_RADL)
            elements |= (uint32_t)H265_NT::SLICE_IDR_W_RADL;
        else if(nal_unit.type == GST_H265_NAL_SLICE_IDR_N_LP)
            elements |= (uint32_t)H265_NT::SLICE_IDR_N_LP;
        else if(nal_unit.type == GST_H265_NAL_SLICE_CRA_NUT)
            elements |= (uint32_t)H265_NT::SLICE_CRA_NUT;
        else if(nal_unit.type == GST_H265_NAL_VPS)
            elements |= (uint32_t)H265_NT::VPS;
        else if(nal_unit.type == GST_H265_NAL_SPS)
            elements |= (uint32_t)H265_NT::SPS;
        else if(nal_unit.type == GST_H265_NAL_PPS)
            elements |= (uint32_t)H265_NT::PPS;
        else if(nal_unit.type == GST_H265_NAL_AUD)
            elements |= (uint32_t)H265_NT::AUD;
        else if(nal_unit.type == GST_H265_NAL_EOS)
            elements |= (uint32_t)H265_NT::EOS;
        else if(nal_unit.type == GST_H265_NAL_EOB)
            elements |= (uint32_t)H265_NT::EOB;
        else if(nal_unit.type == GST_H265_NAL_FD)
            elements |= (uint32_t)H265_NT::FD;
        else if(nal_unit.type == GST_H265_NAL_PREFIX_SEI)
            elements |= (uint32_t)H265_NT::PREFIX_SEI;
        else if(nal_unit.type == GST_H265_NAL_SUFFIX_SEI)
            elements |= (uint32_t)H265_NT::SUFFIX_SEI;

        gst_h265_parser_parse_nal(parser, &nal_unit);

        pos = nal_unit.offset + nal_unit.size;
    }

    return elements;
}

bool r_gst_source::_is_h264_picture(uint32_t ft)
{
    return (ft & (uint32_t)H264_NT::SLICE) ||
           (ft & (uint32_t)H264_NT::SLICE_DPA) ||
           (ft & (uint32_t)H264_NT::SLICE_DPB) ||
           (ft & (uint32_t)H264_NT::SLICE_DPC) ||
           (ft & (uint32_t)H264_NT::SLICE_IDR);
}

bool r_gst_source::_is_h265_picture(uint32_t ft)
{
    return (ft & (uint32_t)H265_NT::SLICE_TRAIL_N) ||
           (ft & (uint32_t)H265_NT::SLICE_TRAIL_R) ||
           (ft & (uint32_t)H265_NT::SLICE_TSA_N) ||
           (ft & (uint32_t)H265_NT::SLICE_TSA_R) ||
           (ft & (uint32_t)H265_NT::SLICE_STSA_N) ||
           (ft & (uint32_t)H265_NT::SLICE_STSA_R) ||
           (ft & (uint32_t)H265_NT::SLICE_RADL_N) ||
           (ft & (uint32_t)H265_NT::SLICE_RADL_R) ||
           (ft & (uint32_t)H265_NT::SLICE_RASL_N) ||
           (ft & (uint32_t)H265_NT::SLICE_RASL_R) ||
           (ft & (uint32_t)H265_NT::SLICE_BLA_W_LP) ||
           (ft & (uint32_t)H265_NT::SLICE_BLA_W_RADL) ||
           (ft & (uint32_t)H265_NT::SLICE_BLA_N_LP) ||
           (ft & (uint32_t)H265_NT::SLICE_IDR_W_RADL) ||
           (ft & (uint32_t)H265_NT::SLICE_IDR_N_LP) ||
           (ft & (uint32_t)H265_NT::SLICE_CRA_NUT);
}

void r_gst_source::_parse_audio_sink_caps()
{
    raii_ptr<GstPad> sinkpad(
        gst_element_get_static_pad(_a_appsink, "sink"),
        [](GstPad* pad){gst_object_unref(pad);}
    );

    raii_ptr<GstCaps> caps(
        gst_pad_get_current_caps(sinkpad.get()),
        [](GstCaps* caps){gst_caps_unref(caps);}
    );

    GstStructure* structure = gst_caps_get_structure(caps.get(), 0);
    if(!structure)
        R_THROW(("Unable to query audio appsink sink pad caps."));

    int channels = 0;
    if(gst_structure_get_int(structure, "channels", &channels) == TRUE)
        _sample_context._audio_channels.set_value((uint8_t)channels);

    int rate = 0;
    if(gst_structure_get_int(structure, "rate", &rate) == TRUE)
        _sample_context._audio_sample_rate.set_value((uint32_t)rate);
}

void r_gst_source::_sei_ts_hack(GstBuffer* buffer, bool& has_pts, bool is_picture, uint64_t& sample_pts)
{
    // OK, this is kind of a workaround for a specific axis camera. Basically, we see an
    // access unit containing an SEI but with a valid timestamp and then immediately after
    // we see an access unit with an IDR but with an invalid timestamp. So, we're detecting
    // that here and buffering the SEI timestamp... which we will re-use for the IDR. Seems
    // clear to me that the intent of the camera was for the SEI to precede the IDR and be
    // included with it... but they are never the less putting it in a separate access unit!

    // Note: This is caused by using alignment="au" on our parsers. "au" seems to mostly be what
    // we want but if we had used alignment="nal" WE would be determining where the frame boundaries are.
    // We could have then just included the SEI NAL in subsequent IDR.

    // First, we only want to use the buffered timestamp on the frame immediately after so if
    // we have a PTS but we still have one buffered clear our flag so we never use it.
    if(has_pts && _buffered_ts)
        _buffered_ts = false;

    // If it's not a picture but it has a PTS then grab the PTS and set the flag.
    if(!is_picture && has_pts)
    {
        _buffered_ts = true;
        _buffered_ts_value = GST_BUFFER_PTS(buffer);
    }

    // If it is a picture and it doesn't have a pts AND we have one buffered use it and
    // then clear the flag.
    if(is_picture && !has_pts && _buffered_ts)
    {
        _buffered_ts = false;

        GST_BUFFER_PTS(buffer) = _buffered_ts_value;

        has_pts = true;
        sample_pts = GST_BUFFER_PTS(buffer);
    }
}

void r_gst_source::_clear() noexcept
{
    try { _switch_off_ended(); } catch(...) {}
    if(_pipeline)
        GST_DEBUG_BIN_TO_DOT_FILE(GST_BIN(_pipeline), GST_DEBUG_GRAPH_SHOW_ALL, "before-teardown");
    
    if (_bus_watch_id)
    {
        g_source_remove(_bus_watch_id);
        _bus_watch_id = 0;
    }

    if (_bus)
    {
        gst_object_unref(_bus);
        _bus = nullptr;
    }

    if(_h264_nal_parser)
    {
        gst_h264_nal_parser_free(_h264_nal_parser);
        _h264_nal_parser = nullptr;
    }

    if(_h265_nal_parser)
    {
        gst_h265_parser_free(_h265_nal_parser);
        _h265_nal_parser = nullptr;
    }

    // Disconnect signal handlers before pipeline cleanup
    if(_v_appsink && G_IS_OBJECT(_v_appsink))
    {
        g_signal_handlers_disconnect_by_data(_v_appsink, this);
        _v_appsink = nullptr;
    }
    
    if(_a_appsink && G_IS_OBJECT(_a_appsink))
    {
        g_signal_handlers_disconnect_by_data(_a_appsink, this);
        _a_appsink = nullptr;
    }

    if(_pipeline)
    {
        gst_object_unref(_pipeline);
        _pipeline = nullptr;
    }
}
