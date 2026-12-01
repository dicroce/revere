// tapo_probe: what a Tapo camera says on its own protocol (port 8800), for settling how it talks before revere uses it.
// Log only: it prints the camera's answers, never the login or the hashes, and sends nothing but silence.
//
//   tapo_probe [--secret-dir <dir>] <revere's data dir> <camera id> [seconds sending silence, default 5]
//              [seconds idle, default 15]
//
// --secret-dir: where revere's credential key (encryption.key) is, as revere's own --secret-dir; without it, the
// platform's default (~/.config/revere, %LOCALAPPDATA%\Revere), as revere without it.
// The camera's address and its Tapo password hashes are read from revere's cameras.db (entered in the camera's
// properties). It asks for the camera's challenge, logs in, opens a talk, sends silence for a while (20 ms of A-law at
// a time), then sends nothing for a while: whether the camera closes the connection, and when, says whether it wants
// a heartbeat. Everything the camera sends is listed as it comes.

#include "r_tapo/r_tapo_talk.h"
#include "r_disco/r_devices.h"
#include "r_utils/r_file.h"
#include "r_utils/r_secure_store.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

using namespace std;
using namespace r_tapo;

namespace
{

double since(chrono::steady_clock::time_point t0)
{
    return chrono::duration<double>(chrono::steady_clock::now() - t0).count();
}

void print_new_parts(const r_tapo_talk& t, size_t& printed, chrono::steady_clock::time_point t0)
{
    for(; printed < t.parts_seen().size(); ++printed)
        printf("  %7.3f s  camera sent: %s\n", since(t0), t.parts_seen()[printed].c_str());
}

}

int main(int argc, char** argv)
{
    vector<string> args;
    string secret_dir;
    for(int i = 1; i < argc; ++i)
    {
        string a = argv[i];
        if(a == "--secret-dir" && i + 1 < argc)
            secret_dir = argv[++i];
        else args.push_back(a);
    }
    if(args.size() < 2)
    {
        fprintf(stderr, "usage: %s [--secret-dir <dir>] <revere data dir> <camera id> [seconds sending silence] [seconds idle]\n", argv[0]);
        return 2;
    }
    if(!secret_dir.empty())
        r_utils::r_secure_store::set_key_dir(r_utils::r_fs::platform_path(secret_dir));   // as revere does
    string top_dir = args[0], camera_id = args[1];
    // revere's cameras.db must be there: r_devices on a missing one makes a new one, or waits on one it can't open.
    auto db = top_dir + PATH_SLASH + "db" + PATH_SLASH + "cameras.db";
    if(!r_utils::r_fs::file_exists(top_dir) || !r_utils::r_fs::file_exists(db))
    {
        fprintf(stderr, "no revere data in %s (no %s): give revere's data dir, as its --data-dir\n", top_dir.c_str(), db.c_str());
        return 2;
    }
    int send_s = args.size() > 2 ? atoi(args[2].c_str()) : 5;
    int idle_s = args.size() > 3 ? atoi(args[3].c_str()) : 15;

    string host, manufacturer, model, firmware;
    r_tapo_hashes hashes;
    {
        r_disco::r_devices devices(top_dir);
        devices.start();
        auto c = devices.get_camera_by_id(camera_id);
        devices.stop();
        if(c.is_null())
        {
            fprintf(stderr, "no camera %s in %s\n", camera_id.c_str(), top_dir.c_str());
            return 1;
        }
        auto& cam = c.value();
        host = cam.ipv4.is_null() ? string() : cam.ipv4.value();
        manufacturer = cam.manufacturer.is_null() ? string() : cam.manufacturer.value();
        model = cam.model.is_null() ? string() : cam.model.value();
        firmware = cam.firmware_version.is_null() ? string() : cam.firmware_version.value();
        if(!cam.tapo_hash_sha256.is_null())
            hashes.sha256 = cam.tapo_hash_sha256.value();
        if(!cam.tapo_hash_md5.is_null())
            hashes.md5 = cam.tapo_hash_md5.value();
    }
    printf("camera %s: %s %s, firmware %s, at %s:%d; Tapo password %s\n", camera_id.c_str(), manufacturer.c_str(), model.c_str(),
           firmware.c_str(), host.c_str(), r_tapo_talk::PORT, hashes.empty() ? "not set" : "set");
    if(host.empty())
        return 1;

    try
    {
        r_tapo_talk asking(host, r_tapo_talk::PORT, r_tapo_hashes());
        auto c = asking.challenge();
        printf("challenge: HTTP %d, %s\n", c.status, c.is_tapo() ? "a Tapo camera" : "NOT a Tapo challenge");
        for(auto& h : c.headers)
            printf("  %s: %s\n", h.first.c_str(), h.second.c_str());
    }
    catch(const std::exception& e)
    {
        printf("challenge: failed: %s\n", e.what());
        return 1;
    }
    if(hashes.empty())
    {
        printf("no Tapo password set for the camera: enter it in its properties, then run this again\n");
        return 0;
    }

    r_tapo_talk t(host, r_tapo_talk::PORT, hashes);
    auto t0 = chrono::steady_clock::now();
    size_t printed = 0;
    try
    {
        t.start();
    }
    catch(const r_tapo_refused& e)
    {
        printf("login: refused (%s)\n", e.what());
        return 1;
    }
    catch(const std::exception& e)
    {
        printf("talk: failed: %s\n", e.what());
        if(!t.talk_answer().empty())
            printf("  the camera's answer: %s\n", t.talk_answer().c_str());
        print_new_parts(t, printed, t0);
        return 1;
    }
    printf("logged in, %.3f s; the stream's headers:\n", since(t0));
    for(auto& h : t.stream_headers())
        printf("  %s: %s\n", h.first.c_str(), h.second.c_str());
    printf("talk: session %s; the camera's answer: %s\n", t.session_id().c_str(), t.talk_answer().c_str());
    print_new_parts(t, printed, t0);

    // Silence (A-law 0xD5), 20 ms at a time, at the pace it plays.
    const string silence(160, (char)0xD5);
    auto next = chrono::steady_clock::now();
    int sent = 0;
    try
    {
        while(since(t0) < send_s)
        {
            t.send((const uint8_t*)silence.data(), silence.size(), 160);
            ++sent;
            print_new_parts(t, printed, t0);
            next += chrono::milliseconds(20);
            this_thread::sleep_until(next);
        }
        printf("  %7.3f s  sent %d packets of silence; now idle for %d s\n", since(t0), sent, idle_s);
        auto idle_from = chrono::steady_clock::now();
        while(chrono::duration<double>(chrono::steady_clock::now() - idle_from).count() < idle_s)
        {
            t.keep_alive();
            print_new_parts(t, printed, t0);
            this_thread::sleep_for(chrono::milliseconds(100));
        }
        printf("  %7.3f s  still connected after the idle time\n", since(t0));
    }
    catch(const std::exception& e)
    {
        print_new_parts(t, printed, t0);
        printf("  %7.3f s  the connection ended (%d packets sent): %s\n", since(t0), sent, e.what());
    }
    t.stop();
    return 0;
}
