#include "test_r_camera_reboots.h"
#include "r_vss/r_camera_reboots.h"
#include "r_vss/r_reboot_keeper.h"
#include "r_utils/r_file.h"
#include <chrono>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

using namespace r_vss;
using namespace r_utils;
using namespace std;
namespace fs = std::filesystem;
using json = nlohmann::json;

REGISTER_TEST_FIXTURE(test_r_camera_reboots);

static fs::path _root;
static const int64_t MIN_MS = 60 * 1000;
static const int64_t T0 = 1800000000000LL;

static string _path()
{
    return (_root / "camera_reboots.json").string();
}

void test_r_camera_reboots::setup()
{
    _root = fs::current_path() / ("r_camera_reboots_ut_" + to_string(chrono::steady_clock::now().time_since_epoch().count()));
    fs::remove_all(_root);
    fs::create_directories(_root);
}

void test_r_camera_reboots::teardown()
{
    std::error_code ec;
    fs::remove_all(_root, ec);
}

static camera_reboot_record _rec(int64_t at_ms, const string& trigger = "manual")
{
    camera_reboot_record r;
    r.at_ms = at_ms;
    r.trigger = trigger;
    r.result = "rebooted";
    r.message = "Rebooting in 30 seconds";
    return r;
}

void test_r_camera_reboots::test_auto_reboot_is_off_unless_turned_on_and_is_kept()
{
    {
        r_camera_reboots kept(_path());
        // Nothing set: off, the default window, nothing to wait for, never asked.
        RTF_ASSERT(!kept.auto_on("cam"));
        RTF_ASSERT(kept.auto_setting("cam").is_null());
        RTF_ASSERT(kept.after_min("cam") == AUTO_REBOOT_AFTER_MIN);
        auto s = kept.state("cam", T0);
        RTF_ASSERT(s["support"] == "unknown");
        RTF_ASSERT(s["reason"] == "not_checked");
        RTF_ASSERT(s["auto"]["setting"].is_null());
        RTF_ASSERT(s["auto"]["on"] == false);
        RTF_ASSERT(s["auto"]["after_min"] == AUTO_REBOOT_AFTER_MIN);
        RTF_ASSERT(s["auto"]["paused"] == false);
        RTF_ASSERT(s["last"].is_null());
        RTF_ASSERT(s["wait_s"] == 0);

        kept.set_auto("cam", r_nullable<bool>(true));
        RTF_ASSERT(kept.auto_on("cam"));
        // The window: 5 to 60 minutes, or null for the default.
        RTF_ASSERT(!kept.set_after_min("cam", r_nullable<int>(4)));
        RTF_ASSERT(!kept.set_after_min("cam", r_nullable<int>(61)));
        RTF_ASSERT(kept.after_min("cam") == AUTO_REBOOT_AFTER_MIN);
        RTF_ASSERT(kept.set_after_min("cam", r_nullable<int>(7)));
        kept.set_auto("other", r_nullable<bool>(false));
    }
    {
        // Across a restart.
        r_camera_reboots kept(_path());
        RTF_ASSERT(kept.auto_on("cam"));
        RTF_ASSERT(kept.after_min("cam") == 7);
        RTF_ASSERT(kept.state("cam", T0)["auto"]["setting"] == true);
        RTF_ASSERT(!kept.auto_on("other"));
        RTF_ASSERT(kept.state("other", T0)["auto"]["setting"] == false);
        // Back to the default: off.
        kept.set_auto("cam", r_nullable<bool>());
        RTF_ASSERT(!kept.auto_on("cam"));
        RTF_ASSERT(kept.set_after_min("cam", r_nullable<int>()));
    }
    r_camera_reboots kept(_path());
    RTF_ASSERT(kept.auto_setting("cam").is_null());
    RTF_ASSERT(kept.after_min("cam") == AUTO_REBOOT_AFTER_MIN);
}

void test_r_camera_reboots::test_the_wait_doubles_while_video_doesnt_come_back()
{
    r_camera_reboots kept(_path());
    RTF_ASSERT(kept.wait_ms("cam", T0) == 0);

    // One reboot: 30 minutes, whether video has come back yet or not.
    kept.record("cam", _rec(T0));
    RTF_ASSERT(kept.wait_ms("cam", T0) == 30 * MIN_MS);
    RTF_ASSERT(kept.wait_ms("cam", T0 + 29 * MIN_MS) == MIN_MS);
    RTF_ASSERT(kept.wait_ms("cam", T0 + 30 * MIN_MS) == 0);
    // Shown in whole seconds, rounded up.
    RTF_ASSERT(kept.state("cam", T0 + 1)["wait_s"] == 1800);
    RTF_ASSERT(kept.state("cam", T0 + 30 * MIN_MS - 1)["wait_s"] == 1);
    RTF_ASSERT(kept.state("cam", T0 + 30 * MIN_MS)["wait_s"] == 0);
    // Other cameras have their own.
    RTF_ASSERT(kept.wait_ms("other", T0) == 0);

    // Video didn't come back after it: the next one waits an hour, then two, then four, then six at most.
    int64_t t = T0;
    int64_t expected[] = {60, 120, 240, 360, 360};
    for(auto minutes : expected)
    {
        t += 7 * 60 * MIN_MS;
        kept.record("cam", _rec(t, "auto"));
        RTF_ASSERT(kept.wait_ms("cam", t) == minutes * MIN_MS);
    }
    RTF_ASSERT(kept.without_video_in_a_row("cam") == 6);

    // Video back: 30 minutes again, and how long it took is kept.
    RTF_ASSERT(kept.video_back("cam", t + 45000));
    RTF_ASSERT(!kept.video_back("cam", t + 90000));
    RTF_ASSERT(kept.wait_ms("cam", t + 45000) == 30 * MIN_MS - 45000);
    RTF_ASSERT(kept.without_video_in_a_row("cam") == 0);
    auto s = kept.state("cam", t + 45000);
    RTF_ASSERT(s["last"]["at_ms"] == t);
    RTF_ASSERT(s["last"]["trigger"] == "auto");
    RTF_ASSERT(s["last"]["result"] == "rebooted");
    RTF_ASSERT(s["last"]["video_back_ms"] == 45000);

    // Kept across a restart, and only the latest REBOOT_HISTORY.
    for(int i = 0; i < (int)REBOOT_HISTORY + 5; ++i)
    {
        t += 7 * 60 * MIN_MS;
        kept.record("cam", _rec(t));
        kept.video_back("cam", t + 1000);
    }
    r_camera_reboots again(_path());
    RTF_ASSERT(again.last("cam").value().at_ms == t);
    RTF_ASSERT(again.last("cam").value().video_back_ms.value() == 1000);
    RTF_ASSERT(again.last("cam").value().message == "Rebooting in 30 seconds");
    RTF_ASSERT(again.wait_ms("cam", t) == 30 * MIN_MS);
    auto text = r_fs::read_file(_path());
    auto j = json::parse(string(text.begin(), text.end()));
    RTF_ASSERT(j["cameras"]["cam"]["history"].size() == REBOOT_HISTORY);
}

void test_r_camera_reboots::test_a_pause_ends_with_video_or_turning_auto_off()
{
    r_camera_reboots kept(_path());
    kept.set_auto("cam", r_nullable<bool>(true));
    kept.pause("cam");
    RTF_ASSERT(kept.paused("cam"));
    RTF_ASSERT(kept.state("cam", T0)["auto"]["paused"] == true);
    // Still on: turning it on again doesn't end it, and it survives a restart.
    kept.set_auto("cam", r_nullable<bool>(true));
    RTF_ASSERT(r_camera_reboots(_path()).paused("cam"));
    // Off ends it.
    kept.set_auto("cam", r_nullable<bool>(false));
    RTF_ASSERT(!kept.paused("cam"));
    kept.set_auto("cam", r_nullable<bool>(true));
    kept.pause("cam");
    kept.set_auto("cam", r_nullable<bool>());
    RTF_ASSERT(!kept.paused("cam"));

    // So does video coming back after a reboot.
    kept.set_auto("cam", r_nullable<bool>(true));
    kept.record("cam", _rec(T0));
    kept.pause("cam");
    RTF_ASSERT(kept.video_back("cam", T0 + 40000));
    RTF_ASSERT(!kept.paused("cam"));
    RTF_ASSERT(kept.auto_on("cam"));
}

void test_r_camera_reboots::test_support_holds_for_the_login_it_was_found_with()
{
    r_camera_reboots kept(_path());
    auto a = r_camera_reboots::login_key(r_nullable<string>("admin"), r_nullable<string>("pw"));
    auto b = r_camera_reboots::login_key(r_nullable<string>("admin"), r_nullable<string>("pw2"));
    // Logins that only differ in where one part ends are different logins; a missing password isn't an empty one.
    RTF_ASSERT(a != b);
    RTF_ASSERT(r_camera_reboots::login_key(r_nullable<string>("ab"), r_nullable<string>("c")) !=
               r_camera_reboots::login_key(r_nullable<string>("a"), r_nullable<string>("bc")));
    RTF_ASSERT(r_camera_reboots::login_key(r_nullable<string>("a"), r_nullable<string>()) !=
               r_camera_reboots::login_key(r_nullable<string>("a"), r_nullable<string>("")));
    // Nothing of the login itself in it.
    RTF_ASSERT(a.find("admin") == string::npos);

    RTF_ASSERT(kept.support("cam", a, T0).is_null());
    kept.set_support("cam", {"supported", "admin"}, a, T0);
    RTF_ASSERT(kept.support("cam", a, T0 + 100 * 24 * 60 * MIN_MS).value().support == "supported");
    RTF_ASSERT(kept.support("cam", b, T0).is_null());
    RTF_ASSERT(kept.known_support("cam").reason == "admin");
    RTF_ASSERT(kept.state("cam", T0)["support"] == "supported");

    // Unknown is asked again after a while.
    kept.set_support("cam", {"unknown", "no_answer"}, a, T0);
    RTF_ASSERT(!kept.support("cam", a, T0 + REBOOT_UNKNOWN_RECHECK_MS - 1).is_null());
    RTF_ASSERT(kept.support("cam", a, T0 + REBOOT_UNKNOWN_RECHECK_MS).is_null());
    RTF_ASSERT(kept.known_support("cam").support == "unknown");

    // In memory only: found again after a restart.
    kept.set_support("cam", {"not_supported", "not_admin"}, a, T0);
    r_camera_reboots again(_path());
    RTF_ASSERT(again.support("cam", a, T0).is_null());
    RTF_ASSERT(again.known_support("cam").reason == "not_checked");
}

void test_r_camera_reboots::test_removed_cameras_are_forgotten_and_a_bad_file_is_a_fresh_start()
{
    {
        r_camera_reboots kept(_path());
        kept.set_auto("gone", r_nullable<bool>(true));
        kept.record("gone", _rec(T0));
        kept.set_auto("here", r_nullable<bool>(true));
        kept.set_support("gone", {"supported", "admin"}, "k", T0);
        kept.keep_only({"here"});
        RTF_ASSERT(!kept.auto_on("gone"));
        RTF_ASSERT(kept.wait_ms("gone", T0) == 0);
        RTF_ASSERT(kept.known_support("gone").reason == "not_checked");
        RTF_ASSERT(kept.auto_on("here"));
    }
    RTF_ASSERT(!r_camera_reboots(_path()).auto_on("gone"));
    RTF_ASSERT(r_camera_reboots(_path()).auto_on("here"));

    // A damaged file, or fields of the wrong type: nothing kept, nothing thrown.
    for(string bad : {string("not json"), string("[]"), string(R"({"cameras": 3})"),
                      string(R"({"cameras": {"c": {"auto": "yes", "after_min": 500, "history": [{"at_ms": "x"}, 4]}}})")})
    {
        r_fs::write_file((const uint8_t*)bad.data(), bad.size(), _path());
        r_camera_reboots kept(_path());
        RTF_ASSERT(kept.auto_setting("c").is_null());
        RTF_ASSERT(kept.after_min("c") == AUTO_REBOOT_AFTER_MIN);
        RTF_ASSERT(kept.last("c").is_null());
    }
}

// A keeper over fake cameras and a fake clock.
namespace
{
struct fakes
{
    int64_t now {T0};
    map<string, r_disco::r_camera> cameras;
    set<string> held;
    map<string, bool> receiving;
    set<string> failed;
    r_onvif::reboot_check check_answer {r_onvif::reboot_support::supported, "admin"};
    r_onvif::reboot_result reboot_answer;
    int checks {0};
    int reboots {0};
    int status_reads {0};

    fakes()
    {
        reboot_answer.sent = true;
        reboot_answer.check = {r_onvif::reboot_support::supported, "rebooted"};
        reboot_answer.message = "Rebooting in 30 seconds";
    }

    void add(const string& id, bool onvif = true, bool login = true)
    {
        r_disco::r_camera c;
        c.id = id;
        c.friendly_name.set_value("Camera " + id);
        if(onvif)
        {
            c.ipv4.set_value("192.0.2.10");
            c.xaddrs.set_value("/onvif/device_service");
        }
        if(login)
        {
            c.rtsp_username.set_value("admin");
            c.rtsp_password.set_value("secret");
        }
        cameras[id] = c;
    }

    r_reboot_keeper_deps deps()
    {
        r_reboot_keeper_deps d;
        d.cameras = [this]() { vector<r_disco::r_camera> out; for(auto& [id, c] : cameras) out.push_back(c); return out; };
        d.camera_by_id = [this](const string& id) {
            r_nullable<r_disco::r_camera> out;
            auto found = cameras.find(id);
            if(found != cameras.end())
                out.set_value(found->second);
            return out;
        };
        d.address_held = [this](const string& id) { return held.count(id) > 0; };
        d.check = [this](const r_disco::r_camera&) { ++checks; return check_answer; };
        d.reboot = [this](const r_disco::r_camera&) { ++reboots; return reboot_answer; };
        d.receiving_video = [this]() { ++status_reads; return receiving; };
        d.failed_streams = [this]() { return failed; };
        d.now_ms = [this]() { return now; };
        return d;
    }
};
}

void test_r_camera_reboots::test_the_route_answers_as_the_cloud_plugin_expects()
{
    fakes f;
    f.add("cam");
    r_camera_reboots kept(_path());
    r_reboot_keeper keeper(kept, f.deps());

    // The cloud plugin finds the route with an empty object: 400, not 404.
    auto r = keeper.request("{}");
    RTF_ASSERT(r.status == 400);
    RTF_ASSERT(r.body["code"] == "bad_request");
    RTF_ASSERT(keeper.request("not json").status == 400);
    RTF_ASSERT(keeper.request(R"({"camera_id": 7})").status == 400);
    RTF_ASSERT(keeper.request(R"({"camera_id": "cam", "action": "wipe"})").status == 400);
    RTF_ASSERT(keeper.request(R"({"camera_id": "cam", "action": 3})").status == 400);
    r = keeper.request(R"({"camera_id": "nope"})");
    RTF_ASSERT(r.status == 404);
    RTF_ASSERT(r.body["code"] == "unknown_camera");
    f.held.insert("cam");
    r = keeper.request(R"({"camera_id": "cam", "action": "reboot"})");
    RTF_ASSERT(r.status == 409);
    RTF_ASSERT(r.body["code"] == "address_held");
    RTF_ASSERT(f.reboots == 0);
    RTF_ASSERT(f.checks == 0);
    f.held.clear();

    // get (the default): the state, asking the camera only the first time.
    r = keeper.request(R"({"camera_id": "cam"})");
    RTF_ASSERT(r.status == 200);
    RTF_ASSERT(r.body["support"] == "supported");
    RTF_ASSERT(r.body["reason"] == "admin");
    RTF_ASSERT(r.body["auto"]["on"] == false);
    RTF_ASSERT(r.body["wait_s"] == 0);
    RTF_ASSERT(!r.body.contains("sent"));
    keeper.request(R"({"camera_id": "cam", "action": "get"})");
    RTF_ASSERT(f.checks == 1);
    // What /cameras shows: the same, with no camera asked.
    RTF_ASSERT(keeper.state("cam") == r.body);
    RTF_ASSERT(keeper.state("unseen")["reason"] == "not_checked");

    // set_auto: true, false or null, and after_min with it if given.
    r = keeper.request(R"({"camera_id": "cam", "action": "set_auto", "auto": true, "after_min": 15})");
    RTF_ASSERT(r.status == 200);
    RTF_ASSERT(r.body["auto"]["setting"] == true);
    RTF_ASSERT(r.body["auto"]["on"] == true);
    RTF_ASSERT(r.body["auto"]["after_min"] == 15);
    r = keeper.request(R"({"camera_id": "cam", "action": "set_auto", "auto": null})");
    RTF_ASSERT(r.body["auto"]["setting"].is_null());
    RTF_ASSERT(r.body["auto"]["on"] == false);
    RTF_ASSERT(r.body["auto"]["after_min"] == 15);
    for(auto bad : {R"({"camera_id": "cam", "action": "set_auto"})", R"({"camera_id": "cam", "action": "set_auto", "auto": "on"})",
                    R"({"camera_id": "cam", "action": "set_auto", "auto": true, "after_min": 2})",
                    R"({"camera_id": "cam", "action": "set_auto", "auto": true, "after_min": "10"})"})
    {
        r = keeper.request(bad);
        RTF_ASSERT(r.status == 400);
        RTF_ASSERT(r.body["code"] == "bad_request");
    }
    // A refused set changed nothing.
    RTF_ASSERT(!kept.auto_on("cam"));
    RTF_ASSERT(kept.after_min("cam") == 15);
}

void test_r_camera_reboots::test_a_reboot_needs_the_right_and_counts_toward_the_wait()
{
    fakes f;
    f.add("cam");
    f.add("no-onvif", false, true);
    f.add("no-login", true, false);
    r_camera_reboots kept(_path());
    r_reboot_keeper keeper(kept, f.deps());

    // Never without ONVIF or a stored login, and the camera isn't asked.
    auto r = keeper.request(R"({"camera_id": "no-onvif", "action": "reboot"})");
    RTF_ASSERT(r.status == 409);
    RTF_ASSERT(r.body["code"] == "not_supported");
    RTF_ASSERT(r.body["reason"] == "no_onvif");
    r = keeper.request(R"({"camera_id": "no-login", "action": "reboot"})");
    RTF_ASSERT(r.body["reason"] == "no_credentials");
    RTF_ASSERT(f.reboots == 0 && f.checks == 0);

    // A camera whose login lacks the right isn't sent one.
    f.check_answer = {r_onvif::reboot_support::not_supported, "not_admin"};
    r = keeper.request(R"({"camera_id": "cam", "action": "reboot"})");
    RTF_ASSERT(r.status == 409);
    RTF_ASSERT(r.body["reason"] == "not_admin");
    RTF_ASSERT(f.reboots == 0);

    // Unknown may be tried by hand, and a camera that turns it down is not_supported from then on, and isn't counted.
    kept.set_support("cam", {"unknown", "no_user_list"}, r_camera_reboots::login_key(r_nullable<string>("admin"), r_nullable<string>("secret")), f.now);
    f.reboot_answer.check = {r_onvif::reboot_support::not_supported, "refused"};
    r = keeper.request(R"({"camera_id": "cam", "action": "reboot"})");
    RTF_ASSERT(r.status == 409);
    RTF_ASSERT(r.body["reason"] == "refused");
    RTF_ASSERT(f.reboots == 1);
    RTF_ASSERT(kept.known_support("cam").support == "not_supported");
    RTF_ASSERT(kept.last("cam").is_null());

    // An auto reboot needs support known.
    kept.set_support("cam", {"unknown", "no_user_list"}, r_camera_reboots::login_key(r_nullable<string>("admin"), r_nullable<string>("secret")), f.now);
    f.reboot_answer.check = {r_onvif::reboot_support::supported, "rebooted"};
    r = keeper.reboot(f.cameras["cam"], "auto");
    RTF_ASSERT(r.status == 409);
    RTF_ASSERT(f.reboots == 1);

    // The camera answering with a failure: 502, nothing counted. Nothing sent at all: the same.
    f.reboot_answer.check = {r_onvif::reboot_support::unknown, "error"};
    r = keeper.request(R"({"camera_id": "cam", "action": "reboot"})");
    RTF_ASSERT(r.status == 502);
    RTF_ASSERT(r.body["code"] == "camera_error");
    f.reboot_answer.sent = false;
    f.reboot_answer.check = {r_onvif::reboot_support::unknown, "no_answer"};
    RTF_ASSERT(keeper.request(R"({"camera_id": "cam", "action": "reboot"})").status == 502);
    RTF_ASSERT(kept.last("cam").is_null());

    // Taken: the state, with what was sent and the camera's words; support now known; counted.
    f.reboot_answer.sent = true;
    f.reboot_answer.check = {r_onvif::reboot_support::supported, "rebooted"};
    r = keeper.request(R"({"camera_id": "cam", "action": "reboot"})");
    RTF_ASSERT(r.status == 200);
    RTF_ASSERT(r.body["sent"] == true);
    RTF_ASSERT(r.body["result"] == "rebooted");
    RTF_ASSERT(r.body["message"] == "Rebooting in 30 seconds");
    RTF_ASSERT(r.body["support"] == "supported");
    RTF_ASSERT(r.body["reason"] == "rebooted");
    RTF_ASSERT(r.body["last"]["trigger"] == "manual");
    RTF_ASSERT(r.body["last"]["video_back_ms"].is_null());
    RTF_ASSERT(r.body["wait_s"] == 1800);
    int sent = f.reboots;

    // Then the wait, for a press and an auto reboot alike, with how long it is.
    f.now += 10 * MIN_MS;
    r = keeper.request(R"({"camera_id": "cam", "action": "reboot"})");
    RTF_ASSERT(r.status == 429);
    RTF_ASSERT(r.body["code"] == "rate_limited");
    RTF_ASSERT(r.body["wait_s"] == 20 * 60);
    RTF_ASSERT(keeper.reboot(f.cameras["cam"], "auto").status == 429);
    RTF_ASSERT(f.reboots == sent);

    // No answer to it counts too: the camera may be restarting.
    f.now += 20 * MIN_MS;
    f.reboot_answer.check = {r_onvif::reboot_support::unknown, "no_answer"};
    r = keeper.reboot(f.cameras["cam"], "auto");
    RTF_ASSERT(r.status == 200);
    RTF_ASSERT(r.body["result"] == "no_answer");
    RTF_ASSERT(r.body["last"]["trigger"] == "auto");
    // Video didn't come back after the first: an hour now.
    RTF_ASSERT(r.body["wait_s"] == 3600);
}

void test_r_camera_reboots::test_video_back_after_a_reboot_is_noticed()
{
    fakes f;
    f.add("stuck");
    f.add("fine");
    r_camera_reboots kept(_path());
    r_reboot_keeper keeper(kept, f.deps());

    // Nothing waiting on video: the streams' state isn't asked for.
    keeper.pass();
    RTF_ASSERT(f.status_reads == 0);

    // A stuck camera: no video, rebooted, still none, then video.
    f.receiving["stuck"] = false;
    RTF_ASSERT(keeper.reboot(f.cameras["stuck"], "manual").status == 200);
    f.now += 5000;
    keeper.pass();
    RTF_ASSERT(kept.last("stuck").value().video_back_ms.is_null());
    f.now += 30000;
    f.receiving["stuck"] = true;
    keeper.pass();
    RTF_ASSERT(kept.last("stuck").value().video_back_ms.value() == 35000);
    RTF_ASSERT(keeper.state("stuck")["last"]["video_back_ms"] == 35000);

    // A camera whose stream was never seen to drop: not before REBOOT_VIDEO_UP_AFTER_MS, then yes.
    f.receiving["fine"] = true;
    RTF_ASSERT(keeper.reboot(f.cameras["fine"], "manual").status == 200);
    const int64_t at = f.now;
    f.now = at + 10000;
    keeper.pass();
    RTF_ASSERT(kept.last("fine").value().video_back_ms.is_null());
    f.now = at + REBOOT_VIDEO_UP_AFTER_MS;
    keeper.pass();
    RTF_ASSERT(kept.last("fine").value().video_back_ms.value() == REBOOT_VIDEO_UP_AFTER_MS);

    // Video that never comes back stops being watched, and counts as a reboot without it.
    f.now += 31 * MIN_MS;
    f.receiving["fine"] = false;
    RTF_ASSERT(keeper.reboot(f.cameras["fine"], "manual").status == 200);
    f.now += REBOOT_VIDEO_WATCH_MS + 1;
    f.receiving["fine"] = true;
    int reads = f.status_reads;
    keeper.pass();
    RTF_ASSERT(f.status_reads == reads);
    RTF_ASSERT(kept.last("fine").value().video_back_ms.is_null());
    RTF_ASSERT(kept.without_video_in_a_row("fine") == 1);
}

void test_r_camera_reboots::test_the_background_asks_one_camera_at_a_time()
{
    fakes f;
    f.add("a");
    f.add("b");
    f.add("c");
    f.add("plain", false, false);
    r_camera_reboots kept(_path());
    r_reboot_keeper keeper(kept, f.deps());

    // One camera asked per pass; one that can't be rebooted anyway is settled without asking.
    keeper.pass();
    RTF_ASSERT(f.checks == 1);
    keeper.pass();
    keeper.pass();
    RTF_ASSERT(f.checks == 3);
    RTF_ASSERT(kept.known_support("plain").reason == "no_onvif");
    for(auto id : {"a", "b", "c"})
        RTF_ASSERT(kept.known_support(id).support == "supported");
    // Nothing more is due.
    keeper.pass();
    RTF_ASSERT(f.checks == 3);
    // A camera whose address a different device answers at isn't asked: its login isn't sent there.
    f.add("held");
    f.held.insert("held");
    keeper.pass();
    keeper.pass();
    RTF_ASSERT(f.checks == 3);
    RTF_ASSERT(kept.known_support("held").reason == "not_checked");
    f.held.clear();
    keeper.pass();
    RTF_ASSERT(f.checks == 4);
    f.cameras.erase("held");

    // An unknown answer is asked again after a while; a changed login at once.
    f.check_answer = {r_onvif::reboot_support::unknown, "no_answer"};
    f.cameras["b"].rtsp_password.set_value("changed");
    keeper.pass();
    RTF_ASSERT(f.checks == 5);
    RTF_ASSERT(kept.known_support("b").support == "unknown");
    keeper.pass();
    RTF_ASSERT(f.checks == 5);
    f.now += REBOOT_UNKNOWN_RECHECK_MS;
    keeper.pass();
    RTF_ASSERT(f.checks == 6);

    // A removed camera is forgotten; an empty list forgets nothing.
    kept.set_auto("a", r_nullable<bool>(true));
    f.cameras.erase("a");
    keeper.pass();
    RTF_ASSERT(!kept.auto_on("a"));
    kept.set_auto("b", r_nullable<bool>(true));
    f.cameras.clear();
    keeper.pass();
    RTF_ASSERT(kept.auto_on("b"));
}

namespace
{
// Passes every 5 s for `ms`, as the keeper's thread would.
void _passes(fakes& f, r_reboot_keeper& keeper, int64_t ms)
{
    for(int64_t done = 0; done < ms; done += REBOOT_KEEPER_PASS_MS)
    {
        f.now += REBOOT_KEEPER_PASS_MS;
        keeper.pass();
    }
}
const int64_t MINUTE = 60 * 1000;
}

void test_r_camera_reboots::test_a_stuck_camera_is_rebooted_only_with_auto_on()
{
    fakes f;
    f.add("cam");
    f.receiving["cam"] = false;
    r_camera_reboots kept(_path());
    r_reboot_keeper keeper(kept, f.deps());

    // Off, as it starts: a camera without video for an hour is left alone.
    _passes(f, keeper, 60 * MINUTE);
    RTF_ASSERT(f.reboots == 0);

    // On: rebooted once it has had no video for its 10 minutes, counted from when the keeper saw it so.
    kept.set_auto("cam", r_nullable<bool>(true));
    _passes(f, keeper, 9 * MINUTE);
    RTF_ASSERT(f.reboots == 0);
    _passes(f, keeper, 2 * MINUTE);
    RTF_ASSERT(f.reboots == 1);
    RTF_ASSERT(kept.last("cam").value().trigger == "auto");

    // Video back: nothing more, however long.
    f.receiving["cam"] = true;
    _passes(f, keeper, 2 * 60 * MINUTE);
    RTF_ASSERT(f.reboots == 1);
    RTF_ASSERT(!kept.last("cam").value().video_back_ms.is_null());

    // Not in the stream keeper's list (between its tries) is no video too. The wait (30 minutes) is long over.
    f.receiving.erase("cam");
    _passes(f, keeper, 11 * MINUTE);
    RTF_ASSERT(f.reboots == 2);
}

void test_r_camera_reboots::test_a_camera_is_stuck_only_while_nothing_else_explains_it()
{
    fakes f;
    f.add("cam");
    f.receiving["cam"] = false;
    r_camera_reboots kept(_path());
    kept.set_auto("cam", r_nullable<bool>(true));
    kept.set_after_min("cam", r_nullable<int>(5));
    r_reboot_keeper keeper(kept, f.deps());

    // Its settings changed (a new stream URL, say): the 5 minutes start again.
    _passes(f, keeper, 4 * MINUTE);
    f.cameras["cam"].stream_config_hash = "new";
    _passes(f, keeper, 4 * MINUTE);
    RTF_ASSERT(f.reboots == 0);

    // A recording that couldn't be set up at all: a reboot wouldn't help.
    f.failed.insert("cam");
    _passes(f, keeper, 10 * MINUTE);
    RTF_ASSERT(f.reboots == 0);
    f.failed.clear();

    // A different device answers at its address: no login is sent there.
    f.held.insert("cam");
    _passes(f, keeper, 10 * MINUTE);
    RTF_ASSERT(f.reboots == 0);
    f.held.clear();

    // Its ONVIF service doesn't answer now: off or out of reach, not stuck. Asked again 10 minutes later.
    f.check_answer = {r_onvif::reboot_support::unknown, "no_answer"};
    int checks = f.checks;
    _passes(f, keeper, 9 * MINUTE);
    RTF_ASSERT(f.reboots == 0);
    RTF_ASSERT(f.checks == checks + 1);
    f.check_answer = {r_onvif::reboot_support::supported, "admin"};
    _passes(f, keeper, 2 * MINUTE);
    RTF_ASSERT(f.reboots == 1);

    // Stopped by someone: no video, but not stuck, however long it stays stopped (the 30-minute wait is long over).
    f.cameras["cam"].stopped = true;
    _passes(f, keeper, 60 * MINUTE);
    RTF_ASSERT(f.reboots == 1);
    // Started again: its 5 minutes start then.
    f.cameras["cam"].stopped = false;
    _passes(f, keeper, 4 * MINUTE);
    RTF_ASSERT(f.reboots == 1);
    _passes(f, keeper, 2 * MINUTE);
    RTF_ASSERT(f.reboots == 2);

    // A camera with no login can't be rebooted, and isn't asked.
    f.add("plain", true, false);
    f.receiving["plain"] = false;
    kept.set_auto("plain", r_nullable<bool>(true));
    _passes(f, keeper, 20 * MINUTE);
    RTF_ASSERT(kept.last("plain").is_null());
}

void test_r_camera_reboots::test_auto_reboot_pauses_after_three_without_video()
{
    fakes f;
    f.add("cam");
    f.receiving["cam"] = false;
    r_camera_reboots kept(_path());
    kept.set_auto("cam", r_nullable<bool>(true));
    r_reboot_keeper keeper(kept, f.deps());

    // 10 minutes, then the waits: 30 minutes, 1 hour, 2 hours, each with no video after.
    _passes(f, keeper, 11 * MINUTE);
    RTF_ASSERT(f.reboots == 1);
    _passes(f, keeper, 31 * MINUTE);
    RTF_ASSERT(f.reboots == 2);
    _passes(f, keeper, 61 * MINUTE);
    RTF_ASSERT(f.reboots == 3);
    RTF_ASSERT(!kept.paused("cam"));
    // The fourth isn't sent: paused, and /cameras says so.
    _passes(f, keeper, 3 * 60 * MINUTE);
    RTF_ASSERT(f.reboots == 3);
    RTF_ASSERT(kept.paused("cam"));
    RTF_ASSERT(keeper.state("cam")["auto"]["paused"] == true);
    RTF_ASSERT(keeper.state("cam")["auto"]["on"] == true);   // still on, so the app shows paused, not off
    RTF_ASSERT(keeper.state("cam")["auto"]["setting"] == true);
    _passes(f, keeper, 24 * 60 * MINUTE);
    RTF_ASSERT(f.reboots == 3);

    // Turned off and on: it tries again, the count started over (rather than pausing again at once).
    kept.set_auto("cam", r_nullable<bool>(false));
    kept.set_auto("cam", r_nullable<bool>(true));
    RTF_ASSERT(!kept.paused("cam"));
    RTF_ASSERT(kept.auto_without_video_in_a_row("cam") == 0);
    RTF_ASSERT(kept.without_video_in_a_row("cam") == 3);   // the wait still counts them all
    _passes(f, keeper, 11 * MINUTE);
    RTF_ASSERT(f.reboots == 4);
    RTF_ASSERT(!kept.paused("cam"));

    // Manual reboots don't count toward the pause; kept over a restart.
    camera_reboot_record manual;
    manual.at_ms = f.now;
    manual.trigger = "manual";
    manual.result = "rebooted";
    kept.record("cam", manual);
    RTF_ASSERT(kept.auto_without_video_in_a_row("cam") == 1);
    r_camera_reboots again(_path());
    RTF_ASSERT(again.auto_without_video_in_a_row("cam") == 1);
}
