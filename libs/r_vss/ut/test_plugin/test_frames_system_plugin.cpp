// A system plugin for test_r_system_plugin_frames: it reads frame feeds through the
// host's functions (system_plugin_set_host_api) when its actions say so, and
// appends what it got to <top_dir>/frames.txt.
//   sub:<camera>:<stream>:<media>[:<max bytes>]   subscribe (stream "-" for null)
//   subs:<camera>:<n>               n more video feeds, and how many it got
//   read:<n>:<full|small>           up to n frames; "small" passes an r_frame without its stream field
//   next                            one next_frame without waiting, and its result
//   unsub                           unsubscribe
//   wake                            a thread waits in next_frame; unsubscribe from here; its result
//   stale                           unsubscribe, then next_frame on the old handle
//   race:<camera>:<threads>:<each>  threads subscribe at once, each <each> times; how many got feeds
//   enabledcalls:reset|count        how many times the host asked system_plugin_enabled
//   state:<json>                    set_plugin_state with the rest of the line; its result
//   states:<capacity>               get_plugin_states into a buffer of that many bytes (0: no buffer); its result and text
//   act:<guid>:<json>               plugin_action on that plugin, into a 200 byte buffer; its result and text
//   pressure:<capacity>             get_pressure into a buffer of that many bytes (0: no buffer); its result and text
//   churn:<camera>:<rounds>         each round a thread reads frames, touching every byte, until
//                                   this one unsubscribes it mid-stream; frames read and rounds ended
//   talkcap:<camera>                talk_capable's answer
//   talkopen:<camera>               talk_open: "talkopen ok" or its error
//   talkpush:<n>                    n 20 ms packets of 8 kHz s16le; talk_push's last result
//   talkclose                       talk_close
//   results                         (not an action) system_plugin_set_api_result_cb is exported
// A detection for the camera "stuck" reads a frame from the feed it has, takes half a second, and then uses that frame,
// calls every host function and posts an API result: for a host that gave up on it and went.
#include "r_vss/r_system_plugin.h"
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

namespace
{
struct test_plugin
{
    std::string top_dir;
    bool enabled {true};
    const r_system_plugin_host_api* api {nullptr};
    r_frame_subscription_handle sub {nullptr};
    r_talk_handle talk {nullptr};
    system_plugin_api_result_cb result_cb {nullptr};
    void* result_user_data {nullptr};
};

void note(test_plugin* p, const std::string& line)
{
#ifdef TEST_NOTE_FILE
    auto path = p->top_dir + "/" + TEST_NOTE_FILE;
#else
    auto path = p->top_dir + "/frames.txt";
#endif
    if(auto f = fopen(path.c_str(), "a"))
    {
        fprintf(f, "%s\n", line.c_str());
        fclose(f);
    }
}

std::string field(const std::string& s, int n)
{
    size_t start = 0;
    for(int i = 0; i < n; ++i)
    {
        start = s.find(':', start);
        if(start == std::string::npos)
            return std::string();
        ++start;
    }
    auto end = s.find(':', start);
    return s.substr(start, end == std::string::npos ? std::string::npos : end - start);
}
}

extern "C"
{

R_API const char* get_system_plugin_guid()
{
#ifdef TEST_PLUGIN_GUID
    return TEST_PLUGIN_GUID;
#else
    return "com.revere.test.frames";
#endif
}

R_API r_system_plugin_handle load_system_plugin(const char* top_dir, void*)
{
    return new test_plugin {top_dir ? top_dir : "."};
}

R_API void start_system_plugin(r_system_plugin_handle) {}
R_API void stop_system_plugin(r_system_plugin_handle) {}

R_API void destroy_system_plugin(r_system_plugin_handle h)
{
    delete static_cast<test_plugin*>(h);
}

// How many times the host asked whether it's enabled (enabledcalls:count), so a test can tell it never does so from inside a
// call of the plugin's own (set_plugin_state).
static std::atomic<int> g_enabled_calls{0};

R_API bool system_plugin_enabled(r_system_plugin_handle h)
{
    ++g_enabled_calls;
    return static_cast<test_plugin*>(h)->enabled;
}

R_API void system_plugin_set_enabled(r_system_plugin_handle h, bool enabled)
{
    static_cast<test_plugin*>(h)->enabled = enabled;
}

R_API void system_plugin_set_host_api(r_system_plugin_handle h, const r_system_plugin_host_api* api)
{
    auto p = static_cast<test_plugin*>(h);
    p->api = api;
    note(p, "api version=" + std::to_string(api ? api->version : 0) + " size_ok=" +
            std::to_string(api && api->struct_size >= sizeof(r_system_plugin_host_api) ? 1 : 0));
}

R_API void system_plugin_set_api_result_cb(r_system_plugin_handle h, system_plugin_api_result_cb cb, void* user_data)
{
    auto p = static_cast<test_plugin*>(h);
    p->result_cb = cb;
    p->result_user_data = user_data;
}

R_API void system_plugin_post_detection(r_system_plugin_handle h, const char* camera_id, int64_t, const char*,
                                        float, float, float, float, float)
{
    auto p = static_cast<test_plugin*>(h);
    if(std::string(camera_id) != "stuck" || !p->api)
        return;
    auto api = p->api;
    r_frame fr;
    memset(&fr, 0, sizeof(fr));
    fr.struct_size = sizeof(fr);
    const int got = api->next_frame(api->host, p->sub, 0, &fr);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    note(p, "late held=" + std::to_string(got == 1 ? (int)fr.data[0] : -1));
    note(p, "late next=" + std::to_string(api->next_frame(api->host, p->sub, 0, &fr)));
    note(p, api->subscribe_frames(api->host, "cam1", nullptr, R_FRAME_VIDEO, 0) ? "late sub ok" : "late sub null");
    note(p, "late talkcap " + std::to_string(api->talk_capable(api->host, "door")));
    int error = 0;
    note(p, api->talk_open(api->host, "door", &error) ? "late talkopen ok" : "late talkopen err=" + std::to_string(error));
    uint8_t pcm[320] = {};
    note(p, "late talkpush " + std::to_string(api->talk_push(api->host, p->talk, "s16le", 8000, pcm, sizeof(pcm))));
    note(p, "late state " + std::to_string(api->set_plugin_state(api->host, "{}")));
    note(p, "late states " + std::to_string(api->get_plugin_states(api->host, nullptr, 0)));
    note(p, "late act " + std::to_string(api->plugin_action(api->host, "com.revere.test.frames", "{}", nullptr, 0)));
    api->unsubscribe(api->host, p->sub);
    api->talk_close(api->host, p->talk);
    if(p->result_cb)
        p->result_cb("late", "{}", p->result_user_data);
    note(p, "late done");
}

R_API void system_plugin_action(r_system_plugin_handle h, const char* action)
{
    auto p = static_cast<test_plugin*>(h);
    std::string a = action ? action : "";
    if(!p->api)
    {
        note(p, "no api");
        return;
    }
    // An action that is a JSON object came through plugin_action (from another plugin or itself).
    if(!a.empty() && a[0] == '{')
    {
        note(p, "json action " + a);
        return;
    }
    auto cmd = field(a, 0);
    if(cmd == "sub")
    {
        auto camera = field(a, 1), stream = field(a, 2);
        auto media = (uint32_t)strtoul(field(a, 3).c_str(), nullptr, 10);
        auto max = (size_t)strtoull(field(a, 4).c_str(), nullptr, 10);
        p->sub = p->api->subscribe_frames(p->api->host, camera.c_str(), stream == "-" ? nullptr : stream.c_str(), media, max);
        note(p, p->sub ? "sub ok" : "sub null");
    }
    else if(cmd == "subfrom")
    {
        // As sub, through subscribe_frames_from with flags (field 5), when the host has it.
        auto camera = field(a, 1), stream = field(a, 2);
        auto media = (uint32_t)strtoul(field(a, 3).c_str(), nullptr, 10);
        auto max = (size_t)strtoull(field(a, 4).c_str(), nullptr, 10);
        auto flags = (uint32_t)strtoul(field(a, 5).c_str(), nullptr, 10);
        if(p->api->version < 2)
        {
            note(p, "subfrom unsupported");
            return;
        }
        p->sub = p->api->subscribe_frames_from(p->api->host, camera.c_str(), stream == "-" ? nullptr : stream.c_str(), media, max, flags);
        note(p, p->sub ? "sub ok" : "sub null");
    }
    else if(cmd == "subs")
    {
        auto camera = field(a, 1);
        int n = atoi(field(a, 2).c_str()), got = 0;
        for(int i = 0; i < n; ++i)
            got += p->api->subscribe_frames(p->api->host, camera.c_str(), nullptr, R_FRAME_VIDEO, 0) ? 1 : 0;
        note(p, "subs got=" + std::to_string(got));
    }
    else if(cmd == "read")
    {
        int n = atoi(field(a, 1).c_str());
        bool short_frame = field(a, 2) == "small";
        for(int i = 0; i < n; ++i)
        {
            // A buffer bigger than r_frame, filled with a marker: a "small" r_frame
            // ends before its stream field, and nothing past it may be written.
            unsigned char buf[sizeof(r_frame) + 16];
            memset(buf, 0xA5, sizeof(buf));
            auto fr = reinterpret_cast<r_frame*>(buf);
            fr->struct_size = short_frame ? (uint32_t)offsetof(r_frame, stream) : (uint32_t)sizeof(r_frame);
            int r = p->api->next_frame(p->api->host, p->sub, 200, fr);
            if(r != 1)
            {
                note(p, "next=" + std::to_string(r));
                break;
            }
            bool untouched = true;
            for(size_t b = short_frame ? offsetof(r_frame, stream) : sizeof(r_frame); b < sizeof(buf); ++b)
                untouched = untouched && buf[b] == 0xA5;
            std::string line = "frame flags=" + std::to_string(fr->flags) + " ts=" + std::to_string(fr->ts) + " size=" + std::to_string(fr->size) +
                               " codec=" + std::string(fr->codec_name) + " params=" + std::string(fr->codec_params) +
                               " data0=" + std::to_string(fr->size ? fr->data[0] : 0);
            line += short_frame ? std::string(" stream=") + (untouched ? "unwritten" : "WRITTEN") : std::string(" stream=") + fr->stream + (untouched ? "" : " OVERRUN");
            note(p, line);
        }
    }
    else if(cmd == "next")
    {
        r_frame fr;
        memset(&fr, 0, sizeof(fr));
        fr.struct_size = sizeof(fr);
        note(p, "next=" + std::to_string(p->api->next_frame(p->api->host, p->sub, 0, &fr)));
    }
    else if(cmd == "wake")
    {
        std::atomic<int> result {99};
        std::thread reader([p, &result]() {
            r_frame fr;
            memset(&fr, 0, sizeof(fr));
            fr.struct_size = sizeof(fr);
            result = p->api->next_frame(p->api->host, p->sub, 5000, &fr);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        auto start = std::chrono::steady_clock::now();
        p->api->unsubscribe(p->api->host, p->sub);
        reader.join();
        auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
        p->sub = nullptr;
        note(p, "wake=" + std::to_string(result.load()) + (ms < 2000 ? " prompt" : " late"));
    }
    else if(cmd == "stale")
    {
        auto old = p->sub;
        p->api->unsubscribe(p->api->host, old);
        p->sub = nullptr;
        r_frame fr;
        memset(&fr, 0, sizeof(fr));
        fr.struct_size = sizeof(fr);
        note(p, "stale=" + std::to_string(p->api->next_frame(p->api->host, old, 0, &fr)));
    }
    else if(cmd == "race")
    {
        auto camera = field(a, 1);
        int threads = atoi(field(a, 2).c_str()), each = atoi(field(a, 3).c_str());
        std::atomic<int> got {0};
        std::atomic<bool> go {false};
        std::vector<std::thread> ts;
        for(int t = 0; t < threads; ++t)
            ts.emplace_back([&]() {
                while(!go) std::this_thread::yield();
                for(int i = 0; i < each; ++i)
                    if(p->api->subscribe_frames(p->api->host, camera.c_str(), nullptr, R_FRAME_VIDEO, 0))
                        ++got;
            });
        go = true;
        for(auto& t : ts)
            t.join();
        note(p, "race got=" + std::to_string(got.load()));
    }
    else if(cmd == "churn")
    {
        auto camera = field(a, 1);
        int rounds = atoi(field(a, 2).c_str());
        long frames = 0;
        int ended = 0;
        for(int r = 0; r < rounds; ++r)
        {
            auto sub = p->api->subscribe_frames(p->api->host, camera.c_str(), nullptr, R_FRAME_VIDEO | R_FRAME_AUDIO, 0);
            if(!sub)
                break;
            std::atomic<long> n {0};
            std::atomic<int> last {99};
            std::thread reader([p, sub, &n, &last]() {
                for(;;)
                {
                    r_frame fr;
                    memset(&fr, 0, sizeof(fr));
                    fr.struct_size = sizeof(fr);
                    int res = p->api->next_frame(p->api->host, sub, 20, &fr);
                    if(res < 0)
                    {
                        last = res;
                        return;
                    }
                    if(res == 1)
                    {
                        unsigned sum = 0;
                        for(size_t i = 0; i < fr.size; ++i)
                            sum += fr.data[i];
                        sum += (unsigned)strlen(fr.codec_name) + (unsigned)strlen(fr.codec_params) + (unsigned)strlen(fr.stream);
                        if(sum != 0xFFFFFFFF)
                            ++n;
                    }
                }
            });
            std::this_thread::sleep_for(std::chrono::microseconds(500 + (r % 7) * 300));
            p->api->unsubscribe(p->api->host, sub);
            reader.join();
            frames += n;
            ended += last == -1 ? 1 : 0;
        }
        note(p, "churn frames=" + std::string(frames > 0 ? "some" : "none") + " ended=" + std::to_string(ended));
    }
    else if(cmd == "talkcap")
        note(p, "talkcap " + std::to_string(p->api->talk_capable(p->api->host, field(a, 1).c_str())));
    else if(cmd == "enabledcalls")
    {
        if(field(a, 1) == "reset")
            g_enabled_calls = 0;
        else
            note(p, "enabledcalls " + std::to_string(g_enabled_calls.load()));
    }
    else if(cmd == "state")
    {
        if(p->api->version < 6 || p->api->struct_size < sizeof(r_system_plugin_host_api) || !p->api->set_plugin_state)
        {
            note(p, "state unsupported");
            return;
        }
        note(p, "state r=" + std::to_string(p->api->set_plugin_state(p->api->host, a.substr(6).c_str())));
    }
    else if(cmd == "states")
    {
        size_t capacity = (size_t)strtoull(field(a, 1).c_str(), nullptr, 10);
        std::vector<char> buf(capacity + 8, '#');
        int n = p->api->get_plugin_states(p->api->host, capacity ? buf.data() : nullptr, capacity);
        bool guard_ok = true;
        for(size_t i = capacity; i < buf.size(); ++i)
            guard_ok = guard_ok && buf[i] == '#';
        note(p, "states n=" + std::to_string(n) + " guard=" + (guard_ok ? "ok" : "overwritten") + " text=" +
                (capacity && n >= 0 ? std::string(buf.data()) : std::string()));
    }
    else if(cmd == "act")
    {
        auto guid = field(a, 1);
        auto json = a.substr(5 + guid.size());
        char result[200];
        memset(result, '#', sizeof(result));
        int n = p->api->plugin_action(p->api->host, guid.c_str(), json.c_str(), result, sizeof(result));
        result[sizeof(result) - 1] = '\0';
        note(p, "act n=" + std::to_string(n) + " text=" + std::string(result));
    }
    else if(cmd == "talkopen")
    {
        int error = -1;
        p->talk = p->api->talk_open(p->api->host, field(a, 1).c_str(), &error);
        note(p, p->talk ? "talkopen ok" : "talkopen err=" + std::to_string(error));
    }
    else if(cmd == "talkpush")
    {
        int n = atoi(field(a, 1).c_str()), r = 0;
        std::vector<uint8_t> pcm(320, 0);
        for(int i = 0; i < n; ++i)
            r = p->api->talk_push(p->api->host, p->talk, "s16le", 8000, pcm.data(), pcm.size());
        note(p, "talkpush " + std::to_string(r));
    }
    else if(cmd == "talkclose")
    {
        p->api->talk_close(p->api->host, p->talk);
        p->talk = nullptr;
        note(p, "talkclose");
    }
    else if(cmd == "pressure")
    {
        if(p->api->version < 7 || p->api->struct_size < sizeof(r_system_plugin_host_api) || !p->api->get_pressure)
        {
            note(p, "pressure unsupported");
            return;
        }
        // A buffer past the capacity filled with a marker: nothing past the capacity may be written.
        size_t capacity = (size_t)strtoull(field(a, 1).c_str(), nullptr, 10);
        std::vector<char> buf(capacity + 8, '#');
        int n = p->api->get_pressure(p->api->host, capacity ? buf.data() : nullptr, capacity);
        bool guard_ok = true;
        for(size_t i = capacity; i < buf.size(); ++i)
            guard_ok = guard_ok && buf[i] == '#';
        note(p, "pressure n=" + std::to_string(n) + " guard=" + (guard_ok ? "ok" : "overwritten") + " text=" +
                (capacity && n >= 0 ? std::string(buf.data()) : std::string()));
    }
    else if(cmd == "unsub")
    {
        p->api->unsubscribe(p->api->host, p->sub);
        p->sub = nullptr;
        note(p, "unsub");
    }
}

}
