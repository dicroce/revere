#include <filesystem>
#include <thread>
#include "test_r_disco.h"
#include "r_disco/r_agent.h"
#include "r_disco/r_devices.h"
#include "r_utils/r_secure_store.h"
#include "r_utils/r_test_key_dir.h"
#include "r_disco/r_camera_move.h"
#include <chrono>
#include <map>
#include "r_utils/r_file.h"
#include "r_db/r_sqlite_conn.h"
#include "r_utils/r_logger.h"
#include <set>
#include <mutex>

#include "r_utils/r_std_utils.h"

using namespace std;
using namespace r_utils;

REGISTER_TEST_FIXTURE(test_r_disco);

static const char* TEST_KEY_DIR = "top_dir_keys";

using namespace r_disco;

void test_r_disco::setup()
{
    r_fs::mkdir("top_dir");
}

void test_r_disco::teardown()
{
    // test_sql_in_a_camera_id's encryption key: back to the one every other test here uses.
    r_test_key_dir::again();
    auto key = string(TEST_KEY_DIR) + PATH_SLASH + "encryption.key";
    if(r_fs::file_exists(key))
        r_fs::remove_file(key);
    if(r_fs::file_exists(TEST_KEY_DIR))
        r_fs::rmdir(TEST_KEY_DIR);
    // The cameras.db tests leave a database behind.
    r_logger::clear_log_callback();
    // The r_devices tests leave a database behind.
    auto db_dir = string("top_dir") + PATH_SLASH + "db";
    for(auto f : {"cameras.db", "cameras.db-wal", "cameras.db-shm", "cameras.db-journal", "first-shm", "copy.db", "copy.db-wal", "copy.db-shm"})
    {
        auto path = db_dir + PATH_SLASH + f;
        if(r_fs::file_exists(path))
            r_fs::remove_file(path);
    }
    if(r_fs::file_exists(db_dir))
        r_fs::rmdir(db_dir);
    // The old smaller-streams switch the upgrade tests write.
    auto switch_file = string("top_dir") + PATH_SLASH + "config" + PATH_SLASH + "substreams.json";
    if(r_fs::file_exists(switch_file))
        r_fs::remove_file(switch_file);
    // test_camera_move_policy_file's setting, also when an assert stopped it part way.
    auto policy_dir = string("top_dir") + PATH_SLASH + "camera_moves_ut";
    auto policy_file = policy_dir + PATH_SLASH + "config" + PATH_SLASH + "camera_moves.json";
    if(r_fs::file_exists(policy_file))
        r_fs::remove_file(policy_file);
    // The unconfirmed-address lists the policy test and the agents (top_dir "top_dir") write.
    for(auto dir : {policy_dir, string("top_dir")})
    {
        auto unconfirmed = dir + PATH_SLASH + "config" + PATH_SLASH + "camera_moves_unconfirmed.json";
        if(r_fs::file_exists(unconfirmed))
            r_fs::remove_file(unconfirmed);
    }
    if(r_fs::file_exists(string("top_dir") + PATH_SLASH + "config"))
        r_fs::rmdir(string("top_dir") + PATH_SLASH + "config");
    if(r_fs::file_exists(policy_dir + PATH_SLASH + "config"))
        r_fs::rmdir(policy_dir + PATH_SLASH + "config");
    if(r_fs::file_exists(policy_dir))
        r_fs::rmdir(policy_dir);
    r_fs::rmdir("top_dir");
}

// A live test against real cameras: it needs REVERE_TEST_CAMERA_USERNAME and REVERE_TEST_CAMERA_PASSWORD
// (never put a camera's credentials in this file) and is skipped without them.
void test_r_disco::test_r_disco_r_agent_basics()
{
    auto user = r_std_utils::get_env("REVERE_TEST_CAMERA_USERNAME");
    auto pass = r_std_utils::get_env("REVERE_TEST_CAMERA_PASSWORD");
    if(user.empty() || pass.empty())
    {
        printf("skipped: set REVERE_TEST_CAMERA_USERNAME and REVERE_TEST_CAMERA_PASSWORD to run\n");
        return;
    }

    r_agent agent("top_dir");
    vector<pair<r_stream_config, string>> saved_stream_configs;

    agent.set_credential_cb([user, pass](const string& id){
        printf("credential_cb: %s\n", id.c_str());
        return make_pair(r_nullable<string>(user), r_nullable<string>(pass));
    });
    agent.set_stream_change_cb([&](const vector<pair<r_stream_config, string>>& stream_configs){
        saved_stream_configs = stream_configs;
    });
    agent.set_is_recording_cb([](const string& id){
        printf("is_recording_cb: %s\n", id.c_str());
        return false;
    });
    agent.start();
    this_thread::sleep_for(chrono::milliseconds(20000));
    agent.stop();

    for (const auto& stream_config : saved_stream_configs) {
        printf("stream_config: %s\n", stream_config.first.camera_name.value().c_str());
        printf("stream_config: %s\n", stream_config.first.ipv4.value().c_str());
        printf("stream_config: %s\n", stream_config.first.xaddrs.value().c_str());
        printf("stream_config: %s\n", stream_config.first.address.value().c_str());
        printf("stream_config: %s\n", stream_config.first.rtsp_url.value().c_str());
    }
}

// ---------------------------------------------------------------------------
// An assigned camera found at a new address (r_camera_move.h): followed at
// once when the new address has the camera's stored MAC, whatever its old
// address does; otherwise held, and nothing is written.

namespace
{
r_camera _assigned(const string& id, const string& ipv4, const r_nullable<string>& mac)
{
    r_camera c;
    c.id = id;
    c.state = "assigned";
    c.ipv4.set_value(ipv4);
    c.onvif_port.set_value(80);
    c.xaddrs.set_value("/onvif/device_service");
    c.rtsp_url.set_value("rtsp://" + ipv4 + ":554/stream1");
    if(!mac.is_null())
        c.mac = mac;
    return c;
}

r_stream_config _discovered(const string& id, const string& ipv4)
{
    r_stream_config sc;
    sc.id = id;
    sc.ipv4.set_value(ipv4);
    sc.port.set_value(80);
    sc.xaddrs.set_value("/onvif/device_service");
    return sc;
}

r_nullable<string> _s(const string& v) { r_nullable<string> n; n.set_value(v); return n; }

// An agent wired to fakes: one stored camera, writes recorded, moves recorded,
// the old address alive or not, a MAC for the new address, and a clock.
struct fake_host
{
    map<string, r_camera> cameras;
    vector<r_stream_config> written;
    map<string, r_nullable<r_camera_move>> moves;
    vector<r_camera> saved;
    // Saves that only moved the camera's stream addresses to its new address, apart from the others.
    vector<r_camera> urls_moved;
    r_nullable<string> new_mac;
    int lookups {0};
    // Every address-check change the host was told (null: released), in order.
    vector<pair<string, r_nullable<r_address_check>>> checks;
    int64_t now_ms {1'800'000'000'000LL};
    // Every move change the host was told, in order.
    vector<pair<string, r_nullable<r_camera_move>>> told;

    // A new agent holds every move it can't verify (camera_move_policy); pass true for the opt-in that follows the unverifiable ones.
    void wire(r_agent& agent, bool follow_unverified_moves = false)
    {
        agent.set_follow_unverified_moves(follow_unverified_moves);
        agent.set_camera_lookup_cb([this](const string& id){
            r_nullable<r_camera> c;
            auto it = cameras.find(id);
            if(it != cameras.end()) c.set_value(it->second);
            return c;
        });
        agent.set_stream_change_cb([this](const vector<pair<r_stream_config, string>>& scs){
            for(auto& p : scs) written.push_back(p.first);
        });
        agent.set_camera_move_cb([this](const string& id, const r_nullable<r_camera_move>& m){ moves[id] = m; told.push_back({id, m}); });
        agent.set_save_camera_cb([this](const r_camera& c){
            const auto& was = cameras[c.id];
            const bool same_mac = was.mac.is_null() == c.mac.is_null() && (c.mac.is_null() || was.mac.value() == c.mac.value());
            const bool same_url = was.rtsp_url.is_null() == c.rtsp_url.is_null() && (c.rtsp_url.is_null() || was.rtsp_url.value() == c.rtsp_url.value());
            (same_mac && !same_url ? urls_moved : saved).push_back(c);
            cameras[c.id] = c;
        });
        agent.set_mac_lookup([this](const string&, int){ ++lookups; return new_mac; });
        agent.set_address_check_cb([this](const string& id, const r_nullable<r_address_check>& c){ checks.push_back({id, c}); });
        agent.set_clock_ms([this](){ return now_ms; });
    }
    void minutes(int m) { now_ms += (int64_t)m * 60 * 1000; }
};
}

void test_r_disco::test_camera_move_from()
{
    auto stored = _assigned("cam1", "10.0.0.5", _s("00:1b:2c:3d:4e:5f"));
    RTF_ASSERT(camera_move_from(stored, _discovered("cam1", "10.0.0.5")).is_null());

    auto moved = camera_move_from(stored, _discovered("cam1", "10.0.0.9"));
    RTF_ASSERT(!moved.is_null());
    RTF_ASSERT(moved.value().old_ipv4 == "10.0.0.5" && moved.value().new_ipv4 == "10.0.0.9");
    RTF_ASSERT(moved.value().status == "held");

    auto port = _discovered("cam1", "10.0.0.5");
    port.port.set_value(8000);
    RTF_ASSERT(!camera_move_from(stored, port).is_null());

    auto path = _discovered("cam1", "10.0.0.5");
    path.xaddrs.set_value("/elsewhere");
    RTF_ASSERT(!camera_move_from(stored, path).is_null());

    // Only assigned cameras hold credentials worth guarding.
    auto discovered_only = stored;
    discovered_only.state = "discovered";
    RTF_ASSERT(camera_move_from(discovered_only, _discovered("cam1", "10.0.0.9")).is_null());

    // A field discovery didn't report counts as unchanged.
    r_stream_config no_ip;
    no_ip.id = "cam1";
    RTF_ASSERT(camera_move_from(stored, no_ip).is_null());
}

void test_r_disco::test_decide_camera_move()
{
    auto mac = _s("00:1b:2c:3d:4e:5f");

    // The new address has the camera's MAC (in any spelling): followed.
    RTF_ASSERT(decide_camera_move(mac, mac) == move_outcome::follow);
    RTF_ASSERT(decide_camera_move(mac, _s("00-1B-2C-3D-4E-5F")) == move_outcome::follow);
    // A different MAC, none read for the new address, or none stored: held.
    RTF_ASSERT(decide_camera_move(mac, _s("aa:aa:aa:aa:aa:aa")) == move_outcome::hold);
    RTF_ASSERT(decide_camera_move(mac, r_nullable<string>()) == move_outcome::hold);
    RTF_ASSERT(decide_camera_move(r_nullable<string>(), mac) == move_outcome::hold);
}

void test_r_disco::test_hold_reason_for()
{
    auto mac = _s("00:1b:2c:3d:4e:5f");
    auto none = r_nullable<string>();

    RTF_ASSERT(hold_reason_for(mac, _s("00-1B-2C-3D-4E-5F")) == "");
    RTF_ASSERT(hold_reason_for(none, mac) == "no_stored_mac");
    RTF_ASSERT(hold_reason_for(_s("not a mac"), mac) == "no_stored_mac");
    RTF_ASSERT(hold_reason_for(none, none) == "no_stored_mac");
    RTF_ASSERT(hold_reason_for(mac, none) == "mac_unknown");
    RTF_ASSERT(hold_reason_for(mac, _s("garbage")) == "mac_unknown");
    RTF_ASSERT(hold_reason_for(mac, _s("aa:aa:aa:aa:aa:aa")) == "mac_mismatch");
}

void test_r_disco::test_agent_reports_why_a_move_is_held()
{
    // A different MAC at the new address: held, with the reason, from the
    // poll that found it; told again only when the reason changes.
    {
        r_agent agent("top_dir");
        fake_host host;
        host.cameras["cam1"] = _assigned("cam1", "10.0.0.5", _s("00:1b:2c:3d:4e:5f"));
        host.wire(agent);
        host.new_mac = _s("66:77:88:99:aa:bb");
        agent.apply_discovered_changes({{_discovered("cam1", "10.0.0.9"), "h1"}});
        RTF_ASSERT(host.moves["cam1"].value().hold_reason.empty());
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["cam1"].value().hold_reason == "mac_mismatch");
        RTF_ASSERT(agent.camera_moves().at("cam1").hold_reason == "mac_mismatch");
        auto told = host.told.size();
        host.minutes(10);
        agent.recheck_held_moves();
        RTF_ASSERT(host.told.size() == told);
        host.new_mac = r_nullable<string>();
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["cam1"].value().hold_reason == "mac_unknown");
        RTF_ASSERT(host.told.size() == told + 1);
        RTF_ASSERT(host.written.empty());
        // The camera's MAC readable there after all: followed, its reason gone.
        host.new_mac = _s("00:1b:2c:3d:4e:5f");
        agent.recheck_held_moves();
        RTF_ASSERT(host.written.size() == 1);
        RTF_ASSERT(host.moves["cam1"].value().status == "followed");
        RTF_ASSERT(host.moves["cam1"].value().hold_reason.empty());
        RTF_ASSERT(agent.camera_moves().at("cam1").hold_reason.empty());
    }
    // No MAC stored for the camera.
    {
        r_agent agent("top_dir");
        fake_host host;
        host.cameras["cam1"] = _assigned("cam1", "10.0.0.5", r_nullable<string>());
        host.wire(agent);
        host.new_mac = _s("00:1b:2c:3d:4e:5f");
        agent.apply_discovered_changes({{_discovered("cam1", "10.0.0.9"), "h1"}});
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["cam1"].value().hold_reason == "no_stored_mac");
        RTF_ASSERT(host.written.empty());
    }
}

void test_r_disco::test_agent_answer_camera_move()
{
    r_agent agent("top_dir");
    fake_host host;
    host.cameras["cam1"] = _assigned("cam1", "10.0.0.5", r_nullable<string>());
    host.wire(agent);

    // Nothing to answer.
    RTF_ASSERT(agent.answer_camera_move("cam1", "10.0.0.9", true) == move_answer::no_move);
    RTF_ASSERT(agent.answer_camera_move("cam1", "10.0.0.9", false) == move_answer::no_move);

    // An answer to the address the person was shown, not another.
    agent.apply_discovered_changes({{_discovered("cam1", "10.0.0.9"), "h1"}});
    RTF_ASSERT(agent.answer_camera_move("cam1", "10.0.0.7", true) == move_answer::moved_again);
    RTF_ASSERT(agent.answer_camera_move("cam1", "10.0.0.7", false) == move_answer::moved_again);
    RTF_ASSERT(host.written.empty());
    RTF_ASSERT(host.moves["cam1"].value().status == "held");

    // Keep current: gone, and the same address isn't raised again.
    RTF_ASSERT(agent.answer_camera_move("cam1", "10.0.0.9", false) == move_answer::ok);
    RTF_ASSERT(host.moves["cam1"].is_null());
    agent.apply_discovered_changes({{_discovered("cam1", "10.0.0.9"), "h2"}});
    RTF_ASSERT(host.moves["cam1"].is_null());
    RTF_ASSERT(host.written.empty());

    // Use new address: written at once, followed.
    agent.apply_discovered_changes({{_discovered("cam1", "10.0.0.10"), "h3"}});
    RTF_ASSERT(agent.answer_camera_move("cam1", "10.0.0.10", true) == move_answer::ok);
    RTF_ASSERT(host.written.size() == 1 && host.written[0].ipv4.value() == "10.0.0.10");
    RTF_ASSERT(host.moves["cam1"].value().status == "followed");

    // A followed move: nothing to confirm; dismissing the address shown marks it seen.
    RTF_ASSERT(agent.answer_camera_move("cam1", "10.0.0.10", true) == move_answer::no_move);
    RTF_ASSERT(agent.answer_camera_move("cam1", "10.0.0.11", false) == move_answer::moved_again);
    RTF_ASSERT(agent.answer_camera_move("cam1", "10.0.0.10", false) == move_answer::ok);
    RTF_ASSERT(host.moves["cam1"].is_null());
    RTF_ASSERT(agent.camera_moves().count("cam1") == 0);
    RTF_ASSERT(host.written.size() == 1);
}

void test_r_disco::test_agent_confirm_stores_the_mac_seen()
{
    // A camera whose stored MAC is from another interface (wired and Wi-Fi differ) or an earlier device: its moves
    // hold as a mismatch. Confirming one stores the MAC seen at the new address, so the next move follows.
    {
        r_agent agent("top_dir");
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.104", _s("aa:bb:cc:00:00:01"));
        host.wire(agent);
        // The camera answers at its new addresses; another device has the one it left.
        agent.set_mac_lookup([](const string& ip, int){
            return ip == "10.0.0.104" ? _s("fa:da:0c:48:b4:f2") : _s("0C-CD-D0-03-7B-D9");
        });

        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.93"), "h1"}});
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["garage"].value().hold_reason == "mac_mismatch");
        RTF_ASSERT(host.saved.empty());

        RTF_ASSERT(agent.answer_camera_move("garage", "10.0.0.93", true) == move_answer::ok);
        RTF_ASSERT(host.saved.size() == 1);
        RTF_ASSERT(host.saved[0].mac.value() == "0c:cd:d0:03:7b:d9");
        // Saved over the row as it was, before the move wrote the new address.
        RTF_ASSERT(host.saved[0].ipv4.value() == "10.0.0.104");
        RTF_ASSERT(host.written.size() == 1 && host.written[0].ipv4.value() == "10.0.0.93");
        RTF_ASSERT(host.moves["garage"].value().status == "followed");

        // The next move, with the same hardware: followed by the poll that finds it.
        host.cameras["garage"].ipv4 = _s("10.0.0.93");
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h2"}});
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["garage"].value().status == "followed");
        RTF_ASSERT(host.moves["garage"].value().new_ipv4 == "10.0.0.78");
        RTF_ASSERT(host.written.size() == 2 && host.written[1].ipv4.value() == "10.0.0.78");
    }

    // The desktop's confirm does the same.
    {
        r_agent agent("top_dir");
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.104", _s("aa:bb:cc:00:00:01"));
        host.wire(agent);
        host.new_mac = _s("0c:cd:d0:03:7b:d9");
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.93"), "h1"}});
        RTF_ASSERT(agent.confirm_camera_move("garage"));
        RTF_ASSERT(host.saved.size() == 1 && host.saved[0].mac.value() == "0c:cd:d0:03:7b:d9");
    }

    // No MAC readable at the new address: the stored one is cleared, and noted again at the confirmed address.
    {
        r_agent agent("top_dir");
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.104", _s("aa:bb:cc:00:00:01"));
        host.wire(agent);
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.93"), "h1"}});
        RTF_ASSERT(agent.answer_camera_move("garage", "10.0.0.93", true) == move_answer::ok);
        RTF_ASSERT(host.saved.size() == 1 && host.saved[0].mac.is_null());
        host.cameras["garage"].ipv4 = _s("10.0.0.93");
        host.new_mac = _s("0c:cd:d0:03:7b:d9");
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.93"), "h2"}});
        RTF_ASSERT(host.saved.size() == 2 && host.saved[1].mac.value() == "0c:cd:d0:03:7b:d9");
    }

    // The same MAC in another spelling: nothing to save.
    {
        r_agent agent("top_dir");
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.104", _s("0c:cd:d0:03:7b:d9"));
        host.wire(agent);
        host.new_mac = r_nullable<string>();
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.93"), "h1"}});
        host.new_mac = _s("0C-CD-D0-03-7B-D9");
        RTF_ASSERT(agent.answer_camera_move("garage", "10.0.0.93", true) == move_answer::ok);
        RTF_ASSERT(host.saved.empty());
        RTF_ASSERT(host.written.size() == 1);
    }
}

void test_r_disco::test_agent_holds_unverified_moves_unless_set_to_follow()
{
    // A new agent holds what it can't verify: as on a computer the cloud never told.
    {
        r_agent agent("top_dir");
        RTF_ASSERT(!agent.follow_unverified_moves());
    }

    // A different MAC is held whatever the setting: no write, nothing saved, so the camera's login goes nowhere.
    for(bool follow : {false, true})
    {
        r_agent agent("top_dir");
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.93", _s("aa:bb:cc:00:00:01"));
        host.wire(agent, follow);
        host.new_mac = _s("0C-CD-D0-03-7B-D9");
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h1"}});
        agent.recheck_held_moves();
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["garage"].value().status == "held");
        RTF_ASSERT(host.moves["garage"].value().hold_reason == "mac_mismatch");
        RTF_ASSERT(host.written.empty() && host.saved.empty());
        // The notice says another device answers there, and that confirming sends the login to it.
        auto msg = camera_move_message(host.moves["garage"].value());
        RTF_ASSERT(msg.find("different device") != string::npos);
        RTF_ASSERT(msg.find("camera's login") != string::npos);
        // Still held when the old address has long been silent: only a person's confirm follows it.
        host.now_ms += 24LL * 3600 * 1000;
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["garage"].value().status == "held" && host.written.empty());
    }

    // Not verifiable (no MAC on file, none readable there): held by default, followed and said so when set to follow.
    struct one_case { r_nullable<string> stored; r_nullable<string> seen; string reason; string check; };
    for(const auto& c : vector<one_case>{
            {_s("aa:bb:cc:00:00:01"), r_nullable<string>(), "mac_unknown", "unknown"},
            {r_nullable<string>(), _s("0c:cd:d0:03:7b:d9"), "no_stored_mac", "none"}})
    {
        {
            r_agent agent("top_dir");
            fake_host host;
            host.cameras["garage"] = _assigned("garage", "10.0.0.93", c.stored);
            host.wire(agent, false);
            host.new_mac = c.seen;
            agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h1"}});
            agent.recheck_held_moves();
            RTF_ASSERT(host.moves["garage"].value().status == "held");
            RTF_ASSERT(host.moves["garage"].value().hold_reason == c.reason);
            RTF_ASSERT(host.written.empty() && host.saved.empty());
        }
        {
            r_agent agent("top_dir");
            fake_host host;
            host.cameras["garage"] = _assigned("garage", "10.0.0.93", c.stored);
            host.wire(agent, true);
            host.new_mac = c.seen;
            agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h1"}});
            agent.recheck_held_moves();
            RTF_ASSERT(host.moves["garage"].value().status == "followed");
            RTF_ASSERT(host.moves["garage"].value().mac_check == c.check);
            RTF_ASSERT(host.written.size() == 1 && host.written[0].ipv4.value() == "10.0.0.78");
            auto msg = camera_move_message(host.moves["garage"].value());
            RTF_ASSERT(msg.find("Recording continues at the new address.") != string::npos);
            RTF_ASSERT(msg.find("MAC") != string::npos);
            // The stored MAC stays as it was: only a person's confirm teaches a new one.
            RTF_ASSERT(host.saved.empty());
            RTF_ASSERT(host.urls_moved.size() == 1 && host.urls_moved[0].rtsp_url.value().find("10.0.0.78") != string::npos);
            agent.forget("garage");   // the unconfirmed address, so the next case starts clean
        }
    }

    // A matching MAC is followed either way, with no pause and nothing to confirm.
    for(bool follow : {false, true})
    {
        r_agent agent("top_dir");
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.93", _s("0c:cd:d0:03:7b:d9"));
        host.wire(agent, follow);
        host.new_mac = _s("0C-CD-D0-03-7B-D9");
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h1"}});
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["garage"].value().status == "followed");
        RTF_ASSERT(host.moves["garage"].value().mac_check == "match");
    }

    // Set to follow, something else answers at a new address with the camera's discovery id: held, its MAC isn't
    // learned, and a person's confirm is what follows it (and teaches the MAC).
    {
        r_agent agent("top_dir");
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.93", _s("0c:cd:d0:03:7b:d9"));
        host.wire(agent, true);
        host.new_mac = _s("aa:bb:cc:00:00:01");
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h1"}});
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["garage"].value().status == "held");
        RTF_ASSERT(host.written.empty() && host.saved.empty());
        RTF_ASSERT(host.cameras["garage"].mac.value() == "0c:cd:d0:03:7b:d9");

        // Dismissed: the same address isn't raised again.
        RTF_ASSERT(agent.answer_camera_move("garage", "10.0.0.78", false) == move_answer::ok);
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h2"}});
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["garage"].is_null());

        // Another address is raised, and a person's confirm follows it and stores the MAC seen there.
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.50"), "h3"}});
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["garage"].value().status == "held");
        RTF_ASSERT(host.written.empty());
        RTF_ASSERT(agent.answer_camera_move("garage", "10.0.0.50", true) == move_answer::ok);
        RTF_ASSERT(host.cameras["garage"].mac.value() == "aa:bb:cc:00:00:01");
    }

    // Set to follow, with no MAC on file: followed, and what answers at the new address isn't noted as the camera's
    // MAC, there or after a restart. A camera that never moved is noted as before. Once following is off, the next
    // move is held, and a person's confirm teaches the MAC seen there.
    {
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.93", r_nullable<string>());
        host.cameras["porch"] = _assigned("porch", "10.0.0.20", r_nullable<string>());
        {
            r_agent agent("top_dir");
            host.wire(agent, true);
            host.new_mac = _s("aa:bb:cc:00:00:01");
            agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h1"}});
            agent.recheck_held_moves();
            RTF_ASSERT(host.moves["garage"].value().status == "followed");
            RTF_ASSERT(host.moves["garage"].value().mac_check == "none");
            host.cameras["garage"].ipv4 = _s("10.0.0.78");
            // Seen at the address it was followed to: not noted.
            agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h2"}});
            RTF_ASSERT(host.saved.empty() && host.cameras["garage"].mac.is_null());
            // A camera that never moved, at its own address: noted.
            agent.apply_discovered_changes({{_discovered("porch", "10.0.0.20"), "p1"}});
            RTF_ASSERT(host.saved.size() == 1 && host.saved[0].id == "porch");
        }
        {
            // After a restart, still not noted there.
            r_agent agent("top_dir");
            host.wire(agent, true);
            agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h3"}});
            RTF_ASSERT(host.saved.size() == 1 && host.cameras["garage"].mac.is_null());

            // Pausing on: the next move is held, and the confirm teaches the MAC seen at the new address.
            agent.set_follow_unverified_moves(false);
            host.new_mac = _s("0c:cd:d0:03:7b:d9");
            agent.apply_discovered_changes({{_discovered("garage", "10.0.0.50"), "h4"}});
            agent.recheck_held_moves();
            RTF_ASSERT(host.moves["garage"].value().status == "held");
            RTF_ASSERT(host.moves["garage"].value().hold_reason == "no_stored_mac");
            RTF_ASSERT(agent.answer_camera_move("garage", "10.0.0.50", true) == move_answer::ok);
            RTF_ASSERT(host.cameras["garage"].mac.value() == "0c:cd:d0:03:7b:d9");
        }
        // The confirm ended the unconfirmed address.
        RTF_ASSERT(load_unconfirmed_addresses("top_dir").empty());
    }

    // Not set to follow: a different MAC is held (the default).
    {
        r_agent agent("top_dir");
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.93", _s("aa:bb:cc:00:00:01"));
        host.wire(agent, false);
        host.new_mac = _s("0c:cd:d0:03:7b:d9");
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h1"}});
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["garage"].value().status == "held");
        RTF_ASSERT(host.moves["garage"].value().hold_reason == "mac_mismatch");
        RTF_ASSERT(host.written.empty() && host.saved.empty());
    }
}

void test_r_disco::test_agent_notes_mac_of_an_unchanged_camera()
{
    auto assigned_of = [](fake_host& host){
        return [&host](){ vector<r_camera> out; for(auto& [id, c] : host.cameras) out.push_back(c); return out; };
    };
    const map<string, string> here{{"garage", "10.0.0.93"}};
    const map<string, string> nowhere;

    // Added and never changed, so discovery never reports it, but it saw it at its address this pass: its MAC is
    // noted there, and its first move with that MAC is followed rather than held for want of one.
    {
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.93", r_nullable<string>());
        r_agent agent("top_dir");
        host.wire(agent);
        agent.set_assigned_cameras_cb(assigned_of(host));
        host.new_mac = _s("0c:cd:d0:03:7b:d9");
        agent.note_missing_macs(here);
        RTF_ASSERT(host.saved.size() == 1 && host.saved[0].mac.value() == "0c:cd:d0:03:7b:d9");
        RTF_ASSERT(host.saved[0].ipv4.value() == "10.0.0.93");
        agent.note_missing_macs(here);
        RTF_ASSERT(host.saved.size() == 1);   // it has one now
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h1"}});
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["garage"].value().status == "followed");
        RTF_ASSERT(host.moves["garage"].value().mac_check == "match");
    }

    // Its address given to another device (the camera unplugged, its lease lapsed): discovery doesn't see the camera
    // there, so the other device's MAC isn't noted as its own; nor when discovery sees the camera somewhere else.
    // Seen at its address later, it's noted then.
    {
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.93", r_nullable<string>());
        r_agent agent("top_dir");
        host.wire(agent);
        agent.set_assigned_cameras_cb(assigned_of(host));
        host.new_mac = _s("aa:bb:cc:00:00:01");
        agent.note_missing_macs(nowhere);
        RTF_ASSERT(host.saved.empty());
        agent.note_missing_macs({{"garage", "10.0.0.78"}});
        RTF_ASSERT(host.saved.empty());
        host.new_mac = _s("0c:cd:d0:03:7b:d9");
        agent.note_missing_macs(here);
        RTF_ASSERT(host.saved.size() == 1 && host.saved[0].mac.value() == "0c:cd:d0:03:7b:d9");
    }

    // Added by its RTSP URL, so discovery never names it: noted while its recording receives video from that address,
    // and not otherwise, nor when the URL names another host.
    for(auto [receiving, url, noted] : vector<tuple<bool, string, bool>>{
            {true, "rtsp://user:pw@10.0.0.93:554/stream1", true},
            {false, "rtsp://user:pw@10.0.0.93:554/stream1", false},
            {true, "rtsp://10.0.0.50/stream1", false}})
    {
        fake_host host;
        auto cam = _assigned("porch", "10.0.0.93", r_nullable<string>());
        cam.rtsp_url = _s(url);
        host.cameras["porch"] = cam;
        r_agent agent("top_dir");
        host.wire(agent);
        agent.set_assigned_cameras_cb(assigned_of(host));
        agent.set_receiving_video_cb([receiving = receiving](const string&){ return receiving; });
        host.new_mac = _s("0c:cd:d0:03:7b:d9");
        agent.note_missing_macs(nowhere);
        RTF_ASSERT(host.saved.size() == (noted ? 1u : 0u));
    }

    // Not readable: tried again only after MAC_NOTE_RETRY_MS.
    {
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.93", r_nullable<string>());
        r_agent agent("top_dir");
        host.wire(agent);
        agent.set_assigned_cameras_cb(assigned_of(host));
        agent.note_missing_macs(here);
        RTF_ASSERT(host.saved.empty());
        host.new_mac = _s("0c:cd:d0:03:7b:d9");
        host.now_ms += r_agent::MAC_NOTE_RETRY_MS - 1;
        agent.note_missing_macs(here);
        RTF_ASSERT(host.saved.empty());
        host.now_ms += 1;
        agent.note_missing_macs(here);
        RTF_ASSERT(host.saved.size() == 1);
    }

    // A held move: what answers at the stored address may be another device now, so nothing is noted there.
    {
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.93", r_nullable<string>());
        r_agent agent("top_dir");
        host.wire(agent, false);
        agent.set_assigned_cameras_cb(assigned_of(host));
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h1"}});
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["garage"].value().status == "held");
        host.new_mac = _s("aa:bb:cc:00:00:01");
        agent.note_missing_macs(here);
        RTF_ASSERT(host.saved.empty());
    }

    // An address followed without a MAC on file: not noted there either, though discovery sees it there.
    {
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.93", r_nullable<string>());
        r_agent agent("top_dir");
        host.wire(agent, true);
        agent.set_assigned_cameras_cb(assigned_of(host));
        host.new_mac = _s("aa:bb:cc:00:00:01");
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h1"}});
        agent.recheck_held_moves();
        RTF_ASSERT(host.moves["garage"].value().status == "followed");
        host.cameras["garage"].ipv4 = _s("10.0.0.78");
        agent.note_missing_macs({{"garage", "10.0.0.78"}});
        RTF_ASSERT(host.saved.empty());
    }
}

void test_r_disco::test_agent_forget_drops_unconfirmed_address()
{
    // Followed without pausing with no MAC on file, then forgotten: the address goes, and the camera added again at
    // it has its MAC noted there.
    {
        fake_host host;
        host.cameras["garage"] = _assigned("garage", "10.0.0.93", r_nullable<string>());
        r_agent agent("top_dir");
        host.wire(agent, true);
        host.new_mac = _s("aa:bb:cc:00:00:01");
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h1"}});
        agent.recheck_held_moves();
        RTF_ASSERT(load_unconfirmed_addresses("top_dir").count("garage") == 1);
        agent.forget("garage");
        RTF_ASSERT(load_unconfirmed_addresses("top_dir").empty());
        host.cameras["garage"].ipv4 = _s("10.0.0.78");
        agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h2"}});
        RTF_ASSERT(host.saved.size() == 1 && host.saved[0].mac.value() == "aa:bb:cc:00:00:01");
    }

    // Many cameras forgotten at once: each change is written in turn, so the file ends with none, never an older
    // list.
    for(int round = 0; round < 40; ++round)
    {
        std::map<string, string> seeded;
        for(int i = 0; i < 8; ++i)
            seeded["cam" + to_string(i)] = "10.0.0." + to_string(10 + i);
        RTF_ASSERT(save_unconfirmed_addresses("top_dir", seeded));
        r_agent agent("top_dir");
        vector<thread> forgetting;
        for(const auto& [id, ipv4] : seeded)
            forgetting.emplace_back([&agent, id = id]() { agent.forget(id); });
        for(auto& t : forgetting)
            t.join();
        RTF_ASSERT(load_unconfirmed_addresses("top_dir").empty());
    }
}

void test_r_disco::test_camera_move_policy_file()
{
    RTF_ASSERT(!parse_camera_move_policy(""));
    RTF_ASSERT(!parse_camera_move_policy("not json"));
    RTF_ASSERT(!parse_camera_move_policy("{}"));
    RTF_ASSERT(!parse_camera_move_policy("{\"follow_unverified_moves\": \"yes\"}"));
    RTF_ASSERT(!parse_camera_move_policy("{\"follow_unverified_moves\": false}"));
    RTF_ASSERT(parse_camera_move_policy("{\"follow_unverified_moves\": true}"));
    // The older setting is not read: it was off by default, and off must not become "follow".
    RTF_ASSERT(!parse_camera_move_policy("{\"pause_on_address_change\": false}"));
    RTF_ASSERT(!parse_camera_move_policy("{\"pause_on_address_change\": true}"));
    RTF_ASSERT(parse_camera_move_policy(camera_move_policy_json(true)));
    RTF_ASSERT(!parse_camera_move_policy(camera_move_policy_json(false)));
    RTF_ASSERT(mac_check_for("") == "match" && mac_check_for("mac_mismatch") == "changed" &&
               mac_check_for("mac_unknown") == "unknown" && mac_check_for("no_stored_mac") == "none");

    // Kept across restarts; none saved is off.
    auto dir = string("top_dir") + PATH_SLASH + "camera_moves_ut";
    r_fs::mkdir_p(dir);
    RTF_ASSERT(!load_camera_move_policy(dir));
    RTF_ASSERT(save_camera_move_policy(dir, true));
    RTF_ASSERT(load_camera_move_policy(dir));
    RTF_ASSERT(save_camera_move_policy(dir, false));
    RTF_ASSERT(!load_camera_move_policy(dir));

    // The unconfirmed addresses: none when missing or bad, strings only, and kept across restarts.
    RTF_ASSERT(parse_unconfirmed_addresses("").empty());
    RTF_ASSERT(parse_unconfirmed_addresses("[\"garage\"]").empty());
    auto parsed = parse_unconfirmed_addresses("{\"garage\": \"10.0.0.78\", \"porch\": 5}");
    RTF_ASSERT(parsed.size() == 1 && parsed["garage"] == "10.0.0.78");
    RTF_ASSERT(load_unconfirmed_addresses(dir).empty());
    RTF_ASSERT(save_unconfirmed_addresses(dir, {{"garage", "10.0.0.78"}}));
    RTF_ASSERT(load_unconfirmed_addresses(dir) == (std::map<string, string>{{"garage", "10.0.0.78"}}));
    RTF_ASSERT(save_unconfirmed_addresses(dir, {}));
    RTF_ASSERT(load_unconfirmed_addresses(dir).empty());
    // teardown removes what this leaves.
}

void test_r_disco::test_agent_holds_a_move_and_writes_nothing()
{
    r_agent agent("top_dir");
    fake_host host;
    host.cameras["cam1"] = _assigned("cam1", "10.0.0.5", _s("00:1b:2c:3d:4e:5f"));
    host.wire(agent);

    agent.apply_discovered_changes({{_discovered("cam1", "10.0.0.9"), "h1"}});
    RTF_ASSERT(host.written.empty());
    RTF_ASSERT(!host.moves["cam1"].is_null());
    RTF_ASSERT(host.moves["cam1"].value().status == "held");
    RTF_ASSERT(agent.camera_moves().count("cam1") == 1);

    // Another camera that didn't move is written as before.
    host.cameras["cam2"] = _assigned("cam2", "10.0.0.6", _s("00:00:00:00:00:02"));
    agent.apply_discovered_changes({{_discovered("cam2", "10.0.0.6"), "h2"}});
    RTF_ASSERT(host.written.size() == 1 && host.written[0].id == "cam2");

    // Seen back at its stored address: the held move is dropped.
    agent.apply_discovered_changes({{_discovered("cam1", "10.0.0.5"), "h3"}});
    RTF_ASSERT(host.moves["cam1"].is_null());
    RTF_ASSERT(agent.camera_moves().count("cam1") == 0);
}

void test_r_disco::test_agent_follows_at_once_when_mac_matches()
{
    // After a power cut: the camera answers at a new address with its MAC.
    // Followed by the poll that found it, so it keeps recording; whatever
    // answers at its old address doesn't matter.
    r_agent agent("top_dir");
    fake_host host;
    host.cameras["cam1"] = _assigned("cam1", "10.0.0.5", _s("00:1b:2c:3d:4e:5f"));
    host.wire(agent);
    host.new_mac = _s("00:1B:2C:3D:4E:5F");

    agent.apply_discovered_changes({{_discovered("cam1", "10.0.0.9"), "h1"}});
    agent.recheck_held_moves();
    RTF_ASSERT(host.written.size() == 1 && host.written[0].ipv4.value() == "10.0.0.9");
    RTF_ASSERT(host.moves["cam1"].value().status == "followed");
    RTF_ASSERT(host.moves["cam1"].value().hold_reason.empty());
    RTF_ASSERT(agent.camera_moves().at("cam1").status == "followed");

    // The followed notice stays a day, then goes.
    host.minutes(24 * 60 + 1);
    agent.recheck_held_moves();
    RTF_ASSERT(host.moves["cam1"].is_null());
}

void test_r_disco::test_agent_holds_when_mac_differs_unknown_or_none()
{
    struct holding { r_nullable<string> stored, at_new; };
    for(auto& c : vector<holding>{
        {_s("00:1b:2c:3d:4e:5f"), _s("66:77:88:99:aa:bb")},
        {_s("00:1b:2c:3d:4e:5f"), r_nullable<string>()},
        {r_nullable<string>(), _s("00:1b:2c:3d:4e:5f")}})
    {
        r_agent agent("top_dir");
        fake_host host;
        host.cameras["cam1"] = _assigned("cam1", "10.0.0.5", c.stored);
        host.wire(agent);
        host.new_mac = c.at_new;
        agent.apply_discovered_changes({{_discovered("cam1", "10.0.0.9"), "h1"}});
        agent.recheck_held_moves();
        host.minutes(60);
        agent.recheck_held_moves();
        RTF_ASSERT(host.written.empty());
        RTF_ASSERT(host.moves["cam1"].value().status == "held");
    }
}

void test_r_disco::test_agent_confirm_and_dismiss()
{
    r_agent agent("top_dir");
    fake_host host;
    host.cameras["cam1"] = _assigned("cam1", "10.0.0.5", r_nullable<string>());
    host.wire(agent);

    // Keep current: nothing written, and the same new address isn't raised again...
    agent.apply_discovered_changes({{_discovered("cam1", "10.0.0.9"), "h1"}});
    RTF_ASSERT(agent.dismiss_camera_move("cam1"));
    RTF_ASSERT(host.moves["cam1"].is_null());
    agent.apply_discovered_changes({{_discovered("cam1", "10.0.0.9"), "h2"}});
    RTF_ASSERT(host.moves["cam1"].is_null());
    RTF_ASSERT(host.written.empty());
    // ...but a different one is.
    agent.apply_discovered_changes({{_discovered("cam1", "10.0.0.10"), "h3"}});
    RTF_ASSERT(!host.moves["cam1"].is_null());

    // Use new address: written at once, and noted as followed.
    RTF_ASSERT(agent.confirm_camera_move("cam1"));
    RTF_ASSERT(host.written.size() == 1 && host.written[0].ipv4.value() == "10.0.0.10");
    RTF_ASSERT(host.moves["cam1"].value().status == "followed");
    agent.clear_followed_move("cam1");
    RTF_ASSERT(host.moves["cam1"].is_null());

    RTF_ASSERT(!agent.confirm_camera_move("nope"));
    RTF_ASSERT(!agent.dismiss_camera_move("nope"));
}

void test_r_disco::test_agent_backfills_mac_at_stored_address()
{
    r_agent agent("top_dir");
    fake_host host;
    host.cameras["cam1"] = _assigned("cam1", "10.0.0.5", r_nullable<string>());
    host.wire(agent);
    host.new_mac = _s("00:1b:2c:3d:4e:5f");

    agent.apply_discovered_changes({{_discovered("cam1", "10.0.0.5"), "h1"}});
    RTF_ASSERT(host.saved.size() == 1);
    RTF_ASSERT(host.saved[0].mac.value() == "00:1b:2c:3d:4e:5f");

    // Already known: not looked up or saved again.
    agent.apply_discovered_changes({{_discovered("cam1", "10.0.0.5"), "h2"}});
    RTF_ASSERT(host.saved.size() == 1);
}

static string cameras_db_path()
{
    return string("top_dir") + PATH_SLASH + "db" + PATH_SLASH + "cameras.db";
}

// cameras.db as an older build left it: the original table, the columns of
// versions 2 to 7, then the given extra columns, at the given user_version.
static void make_cameras_db(int version, const vector<string>& extra_columns, const string& drop = string())
{
    r_fs::mkdir_p(string("top_dir") + PATH_SLASH + "db");
    r_db::r_sqlite_conn conn(cameras_db_path(), true);
    conn.exec(
        "CREATE TABLE cameras ("
            "id TEXT PRIMARY KEY NOT NULL UNIQUE, camera_name TEXT, friendly_name TEXT, ipv4 TEXT, "
            "xaddrs TEXT, address TEXT, rtsp_url TEXT, rtsp_username TEXT, rtsp_password TEXT, "
            "video_codec TEXT, video_codec_parameters TEXT, video_timebase INTEGER, "
            "audio_codec TEXT, audio_codec_parameters TEXT, audio_timebase INTEGER, state TEXT, "
            "record_file_path TEXT, n_record_file_blocks INTEGER, record_file_block_size INTEGER, "
            "do_motion_detection INTEGER, motion_detection_file_path TEXT, "
            "last_update_time INTEGER, stream_config_hash TEXT);"
    );
    vector<string> columns = {
        "do_motion_pruning INTEGER DEFAULT 0", "min_continuous_recording_hours INTEGER DEFAULT 24",
        "onvif_profile_token TEXT", "onvif_port INTEGER", "onvif_protocol TEXT", "motion_tier TEXT",
        "motion_tier_verified INTEGER", "rtsp_transport TEXT"
    };
    columns.insert(columns.end(), extra_columns.begin(), extra_columns.end());
    for(auto& c : columns)
        if(drop.empty() || c.rfind(drop + " ", 0) != 0)
            conn.exec("ALTER TABLE cameras ADD COLUMN " + c + ";");
    conn.exec("INSERT INTO cameras (id, camera_name, ipv4, state, rtsp_url) VALUES ('cam-1', 'Cats', '10.0.0.5', 'assigned', 'rtsp://10.0.0.5/stream1');");
    conn.exec("PRAGMA user_version=" + to_string(version) + ";");
}

static int db_version()
{
    r_db::r_sqlite_conn conn(cameras_db_path(), false);
    return stoi(conn.exec("PRAGMA user_version;").front().begin()->second.value());
}

static set<string> db_columns()
{
    r_db::r_sqlite_conn conn(cameras_db_path(), false);
    set<string> names;
    for(auto& row : conn.exec("PRAGMA table_info(cameras);"))
        names.insert(row.at("name").value());
    return names;
}

// Starts r_devices on top_dir, then saves the camera's ONVIF device information,
// which names the manufacturer, model and firmware_version columns.
static r_nullable<r_camera> start_and_save_device_info()
{
    r_devices devices("top_dir");
    devices.start();
    r_stream_config sc;
    sc.id = "cam-1";
    sc.ipv4 = "10.0.0.5";
    sc.rtsp_url = "rtsp://10.0.0.5/stream1";
    sc.manufacturer = "TP-Link";
    sc.model = "C500";
    sc.firmware_version = "1.3.7";
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    auto camera = devices.get_camera_by_id("cam-1");
    devices.stop();
    return camera;
}

void test_r_disco::test_db_upgrade_from_mac_at_version_8()
{
    // One build added mac as version 8; another added the device information as
    // version 8 and mac as 9. A database from the first is at 8 with mac and
    // without the device information. It used to fail on "duplicate column name:
    // mac" at every start, and every write naming the device information failed.
    make_cameras_db(8, {"mac TEXT"});
    {
        r_db::r_sqlite_conn conn(cameras_db_path(), true);
        conn.exec("UPDATE cameras SET mac='aa:bb:cc:dd:ee:ff' WHERE id='cam-1';");
    }

    auto camera = start_and_save_device_info();
    RTF_ASSERT(!camera.is_null());
    RTF_ASSERT(camera.value().manufacturer.value() == "TP-Link");
    RTF_ASSERT(camera.value().firmware_version.value() == "1.3.7");
    RTF_ASSERT(camera.value().mac.value() == "aa:bb:cc:dd:ee:ff");

    RTF_ASSERT_EQUAL(db_version(), 15);
    auto columns = db_columns();
    for(auto c : {"manufacturer", "model", "firmware_version", "mac"})
        RTF_ASSERT(columns.count(c) == 1);
}

void test_r_disco::test_db_upgrade_from_device_info_at_version_8()
{
    // The other order: the device information at 8, without mac.
    make_cameras_db(8, {"manufacturer TEXT", "model TEXT", "firmware_version TEXT"});
    auto camera = start_and_save_device_info();
    RTF_ASSERT(camera.value().model.value() == "C500");
    RTF_ASSERT_EQUAL(db_version(), 15);
    RTF_ASSERT(db_columns().count("mac") == 1);
}

void test_r_disco::test_db_upgrade_repairs_a_missing_column()
{
    // At the latest version but without a column: it's added anyway.
    make_cameras_db(9, {"manufacturer TEXT", "model TEXT", "firmware_version TEXT", "mac TEXT"}, "model");
    RTF_ASSERT(db_columns().count("model") == 0);
    auto camera = start_and_save_device_info();
    RTF_ASSERT(camera.value().model.value() == "C500");
    RTF_ASSERT(db_columns().count("model") == 1);
    RTF_ASSERT_EQUAL(db_version(), 15);
}

void test_r_disco::test_db_upgrade_keeps_a_newer_version()
{
    // A database a newer build has used keeps its version.
    make_cameras_db(16, {"manufacturer TEXT", "model TEXT", "firmware_version TEXT", "mac TEXT"});
    auto camera = start_and_save_device_info();
    RTF_ASSERT(!camera.is_null());
    RTF_ASSERT_EQUAL(db_version(), 16);
}

// The camera's substream choice after an upgrade from the given version, with the old computer-wide switch's file as given
// (none when empty).
static r_camera upgraded_substream_camera(const string& switch_file, int version = 14)
{
    if(r_fs::file_exists(cameras_db_path()))
        r_fs::remove_file(cameras_db_path());
    make_cameras_db(version, {"manufacturer TEXT", "model TEXT", "firmware_version TEXT", "mac TEXT", "sub_mode TEXT",
                         "sub_status TEXT", "sub_rtsp_url TEXT", "sub_analysis INTEGER", "record_from TEXT"});
    {
        r_db::r_sqlite_conn conn(cameras_db_path(), true);
        conn.exec("UPDATE cameras SET sub_mode='on', sub_status='ok', sub_rtsp_url='rtsp://10.0.0.5/sub', sub_analysis=1, record_from='sub';");
    }
    const auto config = string("top_dir") + PATH_SLASH + "config";
    const auto path = config + PATH_SLASH + "substreams.json";
    r_fs::mkdir_p(config);
    if(r_fs::file_exists(path))
        r_fs::remove_file(path);
    if(!switch_file.empty())
        r_fs::atomic_write_file((const uint8_t*)switch_file.c_str(), switch_file.size(), path);
    return start_and_save_device_info().value();
}

void test_r_disco::test_db_upgrade_keeps_substreams_unused_where_the_switch_was_off()
{
    for(const char* off : {"", "{\"enabled\":false}", "not json"})
    {
        auto camera = upgraded_substream_camera(off);
        RTF_ASSERT(camera.sub_mode.value() == "off");
        RTF_ASSERT(camera.record_from.value() == "main");
        RTF_ASSERT(camera.sub_analysis.value() == 0);
        // What was found about the stream stays, for choosing it again.
        RTF_ASSERT(camera.sub_status.value() == "ok" && camera.sub_rtsp_url.value() == "rtsp://10.0.0.5/sub");
    }

    // A database another build has already taken past this version gets the step too.
    RTF_ASSERT(upgraded_substream_camera("", 15).sub_mode.value() == "off");

    // Once only: a choice made afterwards survives the next start.
    {
        r_db::r_sqlite_conn conn(cameras_db_path(), true);
        conn.exec("UPDATE cameras SET sub_mode='on', record_from='sub';");
    }
    auto again = start_and_save_device_info().value();
    RTF_ASSERT(again.sub_mode.value() == "on" && again.record_from.value() == "sub");
}

void test_r_disco::test_db_upgrade_keeps_substreams_where_the_switch_was_on()
{
    auto camera = upgraded_substream_camera("{\"enabled\":true}");
    RTF_ASSERT(camera.sub_mode.value() == "on");
    RTF_ASSERT(camera.record_from.value() == "sub");
    RTF_ASSERT(camera.sub_analysis.value() == 1);
}

void test_r_disco::test_db_upgrade_twice()
{
    // A new database, then a second start on it: nothing to add, nothing fails.
    auto first = start_and_save_device_info();
    RTF_ASSERT(first.value().manufacturer.value() == "TP-Link");
    RTF_ASSERT_EQUAL(db_version(), 15);
    auto columns = db_columns();
    auto second = start_and_save_device_info();
    RTF_ASSERT(second.value().manufacturer.value() == "TP-Link");
    RTF_ASSERT(db_columns() == columns);
    RTF_ASSERT_EQUAL(db_version(), 15);
}

void test_r_disco::test_db_upgrade_from_version_7()
{
    // A database from before either version 8: none of manufacturer, model,
    // firmware_version or mac. All four are added, and the version becomes the latest.
    make_cameras_db(7, {});
    auto before = db_columns();
    for(auto c : {"manufacturer", "model", "firmware_version", "mac"})
        RTF_ASSERT(before.count(c) == 0);

    auto camera = start_and_save_device_info();
    RTF_ASSERT(camera.value().manufacturer.value() == "TP-Link");
    RTF_ASSERT(camera.value().firmware_version.value() == "1.3.7");
    RTF_ASSERT_EQUAL(db_version(), 15);
    auto after = db_columns();
    for(auto c : {"manufacturer", "model", "firmware_version", "mac"})
        RTF_ASSERT(after.count(c) == 1);
}

// Log lines that contain `what`, from set_log_callback.
struct log_capture
{
    log_capture(const string& what) : _what(what)
    {
        r_logger::set_log_callback([this](r_logger::LOG_LEVEL, const string& msg) {
            if(msg.find(_what) != string::npos)
            {
                lock_guard<mutex> g(_lock);
                _lines.push_back(msg);
            }
        });
    }
    ~log_capture() { r_logger::clear_log_callback(); }
    vector<string> lines() { lock_guard<mutex> g(_lock); return _lines; }
    string _what;
    mutex _lock;
    vector<string> _lines;
};

void test_r_disco::test_startup_logs_the_database()
{
    // Which file it opened and its schema version, so a log shows which data
    // dir a gateway runs from.
    log_capture log("Cameras database:");
    {
        r_devices devices("top_dir");
        devices.start();
        devices.get_all_cameras();
        devices.stop();
    }
    auto lines = log.lines();
    RTF_ASSERT_EQUAL(lines.size(), (size_t)1);
    RTF_ASSERT(lines[0].find(string("top_dir") + PATH_SLASH + "db" + PATH_SLASH + "cameras.db") != string::npos);
    RTF_ASSERT(lines[0].find("(schema version 15, was 0)") != string::npos);
}

static r_stream_config discovered(const string& id, const string& name);

void test_r_disco::test_database_is_held_open()
{
    // SQLite deletes a WAL database's -shm file when its last writer closes, and the next open writes a new one. With
    // the connection held, the file stays the same one however many commands run. A second name for it (a hard link)
    // tells whether it was replaced.
    const auto db = string("top_dir") + PATH_SLASH + "db" + PATH_SLASH + "cameras.db";
    const auto first_shm = string("top_dir") + PATH_SLASH + "db" + PATH_SLASH + "first-shm";
    r_devices devices("top_dir");
    devices.start();
    auto sc = discovered("cam-1", "Front");
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    RTF_ASSERT(!devices.get_camera_by_id("cam-1").is_null());
    filesystem::create_hard_link(db + "-shm", first_shm);
    for(int i = 0; i < 5; ++i)
        RTF_ASSERT(!devices.get_camera_by_id("cam-1").is_null());
    RTF_ASSERT(filesystem::equivalent(db + "-shm", first_shm));

    // The held connection sees what another one writes.
    {
        r_db::r_sqlite_conn other(db, true);
        other.exec("UPDATE cameras SET camera_name='Back' WHERE id='cam-1';");
    }
    RTF_ASSERT(devices.get_camera_by_id("cam-1").value().camera_name.value() == "Back");

    // A write is in cameras.db itself by the time its command has run, so a copy of that file alone has it.
    auto name_in_a_copy = [&](){
        const auto copy = string("top_dir") + PATH_SLASH + "db" + PATH_SLASH + "copy.db";
        for(auto suffix : {"", "-wal", "-shm"})
            filesystem::remove(copy + suffix);
        filesystem::copy_file(db, copy);
        r_db::r_sqlite_conn conn(copy, true);
        return conn.exec("SELECT camera_name FROM cameras WHERE id='cam-1';").at(0).at("camera_name").value();
    };
    auto camera = devices.get_camera_by_id("cam-1").value();
    camera.camera_name = "Side";
    devices.save_camera(camera);
    RTF_ASSERT(name_in_a_copy() == "Side");

    sc.camera_name = "Yard";
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    RTF_ASSERT(devices.get_camera_by_id("cam-1").value().camera_name.value() == "Yard");
    RTF_ASSERT(name_in_a_copy() == "Yard");

    // stop() closes it: the last connection out takes the -wal and -shm files with it.
    devices.stop();
    RTF_ASSERT(!r_fs::file_exists(db + "-shm"));
    RTF_ASSERT(!r_fs::file_exists(db + "-wal"));
}

void test_r_disco::test_failed_writes_are_logged()
{
    // insert_or_update_devices doesn't wait for its write. One that fails is
    // logged, at most once a minute however often discovery tries.
    log_capture log("Saving discovered cameras failed");
    r_devices devices("top_dir");
    devices.start();
    devices.get_all_cameras();

    // Refuse inserts, so the write that fails is the INSERT itself, whose text
    // has the camera's address and URL in it.
    {
        r_db::r_sqlite_conn conn(string("top_dir") + PATH_SLASH + "db" + PATH_SLASH + "cameras.db", true);
        conn.exec("CREATE TRIGGER refuse_writes BEFORE INSERT ON cameras BEGIN SELECT RAISE(ABORT, 'writes refused'); END;");
    }
    r_stream_config sc;
    sc.id = "cam-1";
    sc.ipv4 = "10.0.0.5";
    // A URL with a user in it, as some cameras give.
    sc.rtsp_url = "rtsp://secret-user@10.0.0.5/stream1";
    for(int i = 0; i < 3; ++i)
        devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    // A command after them, so they have run (it fails too, and logs its own error).
    devices.get_all_cameras();
    devices.stop();

    auto lines = log.lines();
    RTF_ASSERT_EQUAL(lines.size(), (size_t)1);
    // SQLite's reason when it gives one; never the query, which has the camera's
    // address and credentials in it.
    RTF_ASSERT(lines[0].find("Saving discovered cameras failed: ") != string::npos);
    RTF_ASSERT(lines[0].find("10.0.0.5") == string::npos);
    RTF_ASSERT(lines[0].find("secret-user") == string::npos);
    RTF_ASSERT(lines[0].find("INSERT") == string::npos);
}

// A discovered camera, as the agent writes it from a WS-Discovery reply: the
// name is whatever the camera on the network sent.
static r_stream_config discovered(const string& id, const string& name)
{
    r_stream_config sc;
    sc.id = id;
    sc.camera_name = name;
    sc.ipv4 = "10.0.0.5";
    sc.rtsp_url = "rtsp://10.0.0.5/stream1";
    return sc;
}

void test_r_disco::test_quote_in_a_discovered_name()
{
    r_devices devices("top_dir");
    devices.start();

    // Inserted, then updated: both used to build their SQL from the name.
    auto sc = discovered("cam-1", "Bob's Camera");
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    auto camera = devices.get_camera_by_id("cam-1");
    RTF_ASSERT(!camera.is_null());
    RTF_ASSERT(camera.value().camera_name.value() == "Bob's Camera");
    RTF_ASSERT(camera.value().state == "discovered");

    sc.camera_name = "O'Brien's \"Porch\"";
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    camera = devices.get_camera_by_id("cam-1");
    RTF_ASSERT(camera.value().camera_name.value() == "O'Brien's \"Porch\"");
    RTF_ASSERT(camera.value().stream_config_hash == hash_stream_config(sc));

    devices.stop();
}

void test_r_disco::test_sql_in_a_discovered_name()
{
    r_devices devices("top_dir");
    devices.start();

    auto other = discovered("cam-other", "Garage");
    devices.insert_or_update_devices({{other, hash_stream_config(other)}});

    // On the update path, this name used to set the camera's own state: a camera
    // on the network could assign itself.
    auto sc = discovered("cam-1", "Front");
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    const string assign_itself = "x', state='assigned', camera_name='x";
    sc.camera_name = assign_itself;
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    auto camera = devices.get_camera_by_id("cam-1");
    RTF_ASSERT(camera.value().state == "discovered");
    RTF_ASSERT(camera.value().camera_name.value() == assign_itself);
    RTF_ASSERT(devices.get_assigned_cameras().empty());

    // A new camera whose name ends the statement and starts another.
    const string drop_rows = "x'); DELETE FROM cameras; --";
    auto evil = discovered("cam-evil", drop_rows);
    devices.insert_or_update_devices({{evil, hash_stream_config(evil)}});
    RTF_ASSERT(devices.get_all_cameras().size() == 3);
    RTF_ASSERT(devices.get_camera_by_id("cam-evil").value().camera_name.value() == drop_rows);
    RTF_ASSERT(devices.get_camera_by_id("cam-other").value().camera_name.value() == "Garage");

    devices.stop();
}

void test_r_disco::test_sql_in_a_camera_id()
{
    r_devices devices("top_dir");
    devices.start();

    auto sc = discovered("cam-1", "Front");
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});

    // An id that matched every row when formatted into the WHERE.
    const string any_row = "x' OR '1'='1";
    RTF_ASSERT(devices.get_camera_by_id(any_row).is_null());

    // cam-1's credentials, under a key of this test's own (never the user's).
    r_fs::mkdir_p(TEST_KEY_DIR);
    r_secure_store::set_key_dir(TEST_KEY_DIR);
    auto with_creds = devices.get_camera_by_id("cam-1").value();
    with_creds.rtsp_username = "admin";
    with_creds.rtsp_password = "s3cret";
    devices.save_camera(with_creds);
    RTF_ASSERT(devices.get_credentials("cam-1").first.value() == "admin");
    RTF_ASSERT(devices.get_credentials("cam-1").second.value() == "s3cret");

    auto creds = devices.get_credentials(any_row);
    RTF_ASSERT(creds.first.is_null());
    RTF_ASSERT(creds.second.is_null());

    r_camera stale;
    stale.id = "x\" OR \"1\"=\"1";
    stale.stream_config_hash = "none";
    RTF_ASSERT(devices.get_modified_cameras({stale}).empty());

    r_camera gone;
    gone.id = any_row;
    devices.remove_camera(gone);
    RTF_ASSERT(devices.get_all_cameras().size() == 1);

    // An id with a quote is a camera like any other.
    auto quoted = discovered("cam-'2'", "Back");
    devices.insert_or_update_devices({{quoted, hash_stream_config(quoted)}});
    RTF_ASSERT(devices.get_camera_by_id("cam-'2'").value().camera_name.value() == "Back");
    r_camera remove_quoted;
    remove_quoted.id = "cam-'2'";
    devices.remove_camera(remove_quoted);
    RTF_ASSERT(devices.get_camera_by_id("cam-'2'").is_null());
    RTF_ASSERT(devices.get_all_cameras().size() == 1);

    devices.stop();
}

void test_r_disco::test_saved_camera_round_trips()
{
    r_devices devices("top_dir");
    devices.start();

    auto sc = discovered("cam-'1'", "Front");
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});

    auto camera = devices.get_camera_by_id("cam-'1'").value();
    camera.friendly_name = "Bob's \"Front\" Door'); DELETE FROM cameras; --";
    camera.record_file_path = "/data/it's here/cam-1.nts";
    camera.n_record_file_blocks = 2016;
    camera.record_file_block_size = 10485760;
    camera.do_motion_detection = true;
    camera.motion_tier = "a'b";
    camera.state = "assigned";
    devices.save_camera(camera);

    auto saved = devices.get_camera_by_id("cam-'1'");
    RTF_ASSERT(!saved.is_null());
    RTF_ASSERT(saved.value().friendly_name.value() == camera.friendly_name.value());
    RTF_ASSERT(saved.value().record_file_path.value() == "/data/it's here/cam-1.nts");
    RTF_ASSERT(saved.value().n_record_file_blocks.value() == 2016);
    RTF_ASSERT(saved.value().record_file_block_size.value() == 10485760);
    RTF_ASSERT(saved.value().do_motion_detection.value());
    RTF_ASSERT(saved.value().motion_tier.value() == "a'b");
    RTF_ASSERT(saved.value().camera_name.value() == "Front");
    RTF_ASSERT(saved.value().state == "assigned");
    RTF_ASSERT(devices.get_assigned_cameras().size() == 1);

    // Read back by id again for the cameras newly assigned since a snapshot.
    auto added = devices.get_assigned_cameras_added({});
    RTF_ASSERT(added.size() == 1);
    RTF_ASSERT(added.front().id == "cam-'1'");

    devices.stop();
}

static r_camera substream_camera(r_devices& devices)
{
    r_stream_config sc;
    sc.id = "cam-1";
    sc.ipv4 = "10.0.0.5";
    sc.rtsp_url = "rtsp://10.0.0.5/stream1";
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    return devices.get_camera_by_id("cam-1").value();
}

void test_r_disco::test_substream_saved_and_loaded()
{
    r_camera unset;
    RTF_ASSERT(!substream_on(unset));
    unset.sub_mode = string("On");
    RTF_ASSERT(!substream_on(unset));
    unset.sub_mode = string("on");
    RTF_ASSERT(substream_on(unset));

    r_devices devices("top_dir");
    devices.start();
    auto c = substream_camera(devices);
    RTF_ASSERT(c.sub_mode.value() == "off");   // a new camera has none
    RTF_ASSERT(c.sub_rtsp_url.is_null());
    RTF_ASSERT(c.sub_analysis.is_null() || c.sub_analysis.value() == 0);     // and finds no motion in it

    c.sub_mode = string("on");
    c.sub_status = string("ok");
    c.sub_onvif_profile_token = string("Profile_2");
    c.sub_rtsp_url = string("rtsp://10.0.0.5/stream2?it's=bound");  // a quote: bound, not formatted into the SQL
    c.sub_video_codec = string("h264");
    c.sub_video_codec_parameters = string("sprop-parameter-sets=Z2QAKA==,aO48gA==");
    c.sub_video_timebase = 90000;
    c.sub_width = 640;
    c.sub_height = 480;
    c.sub_key_interval_ms = 1000;
    c.sub_analysis = 1;
    devices.save_camera(c);

    auto r = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(r.sub_mode.value() == "on");
    RTF_ASSERT(r.sub_status.value() == "ok");
    RTF_ASSERT(r.sub_onvif_profile_token.value() == "Profile_2");
    RTF_ASSERT(r.sub_rtsp_url.value() == "rtsp://10.0.0.5/stream2?it's=bound");
    RTF_ASSERT(r.sub_video_codec.value() == "h264");
    RTF_ASSERT(r.sub_video_codec_parameters.value() == "sprop-parameter-sets=Z2QAKA==,aO48gA==");
    RTF_ASSERT_EQUAL(r.sub_video_timebase.value(), 90000);
    RTF_ASSERT_EQUAL(r.sub_width.value(), 640);
    RTF_ASSERT_EQUAL(r.sub_height.value(), 480);
    RTF_ASSERT_EQUAL(r.sub_key_interval_ms.value(), 1000);
    RTF_ASSERT_EQUAL(r.sub_analysis.value(), 1);

    // Rediscovery updates the camera's own fields and keeps its substream.
    r_stream_config sc;
    sc.id = "cam-1";
    sc.ipv4 = "10.0.0.6";
    sc.rtsp_url = "rtsp://10.0.0.6/stream1";
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    auto moved = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(moved.ipv4.value() == "10.0.0.6");
    RTF_ASSERT(moved.sub_rtsp_url.value() == "rtsp://10.0.0.5/stream2?it's=bound");
    RTF_ASSERT_EQUAL(moved.sub_width.value(), 640);
    RTF_ASSERT_EQUAL(moved.sub_analysis.value(), 1);

    // Turned off: null clears every field, and anything but "on" is stored as off.
    r_camera off = moved;
    off.sub_mode = string("maybe");
    off.sub_status.clear();
    off.sub_onvif_profile_token.clear();
    off.sub_rtsp_url.clear();
    off.sub_video_codec.clear();
    off.sub_video_codec_parameters.clear();
    off.sub_video_timebase.clear();
    off.sub_width.clear();
    off.sub_height.clear();
    off.sub_key_interval_ms.clear();
    devices.save_camera(off);
    auto o = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(o.sub_mode.value() == "off");
    RTF_ASSERT(o.sub_status.is_null());
    RTF_ASSERT(o.sub_onvif_profile_token.is_null());
    RTF_ASSERT(o.sub_rtsp_url.is_null());
    RTF_ASSERT(o.sub_video_codec.is_null());
    RTF_ASSERT(o.sub_video_codec_parameters.is_null());
    RTF_ASSERT(o.sub_video_timebase.is_null());
    RTF_ASSERT(o.sub_width.is_null());
    RTF_ASSERT(o.sub_height.is_null());
    RTF_ASSERT(o.sub_key_interval_ms.is_null());

    devices.stop();
}

void test_r_disco::test_db_upgrade_existing_camera_has_no_substream()
{
    // A camera from before the substream columns reads as off after the upgrade,
    // so an upgrade opens no second stream.
    make_cameras_db(9, {"manufacturer TEXT", "model TEXT", "firmware_version TEXT", "mac TEXT"});
    r_devices devices("top_dir");
    devices.start();
    auto c = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(c.sub_mode.value() == "off");
    RTF_ASSERT(c.sub_status.is_null());
    RTF_ASSERT(c.sub_rtsp_url.is_null());
    RTF_ASSERT(c.sub_analysis.is_null() || c.sub_analysis.value() == 0);   // an existing camera finds motion where it did
    devices.stop();
    RTF_ASSERT_EQUAL(db_version(), 15);
    auto columns = db_columns();
    for(auto col : {"sub_mode", "sub_status", "sub_onvif_profile_token", "sub_rtsp_url", "sub_video_codec",
                    "sub_video_codec_parameters", "sub_video_timebase", "sub_width", "sub_height", "sub_key_interval_ms", "sub_analysis"})
        RTF_ASSERT(columns.count(col) == 1);
}

void test_r_disco::test_camera_kind()
{
    // The person's choice, else what the model says.
    r_camera c;
    RTF_ASSERT(camera_kind(c) == "camera");
    c.model = string("Reolink Video Doorbell PoE");
    RTF_ASSERT(camera_kind(c) == "doorbell");
    c.model = string("D340P DOORBELL");
    RTF_ASSERT(camera_kind(c) == "doorbell");
    c.model = string("RLC-810A");
    RTF_ASSERT(camera_kind(c) == "camera");
    c.kind = string("doorbell");
    RTF_ASSERT(camera_kind(c) == "doorbell");          // chosen for a model that doesn't say
    c.model = string("Reolink Video Doorbell PoE");
    c.kind = string("camera");
    RTF_ASSERT(camera_kind(c) == "camera");            // chosen against what the model says
    c.kind = string("Doorbell");
    RTF_ASSERT(camera_kind(c) == "doorbell");          // not a kind: the model decides
    c.model.clear();
    RTF_ASSERT(camera_kind(c) == "camera");

    RTF_ASSERT(valid_camera_kind("camera"));
    RTF_ASSERT(valid_camera_kind("doorbell"));
    RTF_ASSERT(!valid_camera_kind("Doorbell"));
    RTF_ASSERT(!valid_camera_kind(""));
    RTF_ASSERT(!valid_camera_kind("sensor"));
}

void test_r_disco::test_camera_kind_saved_and_loaded()
{
    r_devices devices("top_dir");
    devices.start();
    auto c = substream_camera(devices);
    RTF_ASSERT(c.kind.is_null());                     // a new camera: nobody has chosen

    c.kind = string("doorbell");
    devices.save_camera(c);
    RTF_ASSERT(devices.get_camera_by_id("cam-1").value().kind.value() == "doorbell");

    // Rediscovery keeps it.
    r_stream_config sc;
    sc.id = "cam-1";
    sc.ipv4 = "10.0.0.6";
    sc.rtsp_url = "rtsp://10.0.0.6/stream1";
    sc.model = "Reolink Video Doorbell PoE";
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    auto moved = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(moved.ipv4.value() == "10.0.0.6");
    RTF_ASSERT(moved.kind.value() == "doorbell");

    // Back to camera, and cleared.
    moved.kind = string("camera");
    devices.save_camera(moved);
    RTF_ASSERT(devices.get_camera_by_id("cam-1").value().kind.value() == "camera");
    moved.kind.clear();
    devices.save_camera(moved);
    auto cleared = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(cleared.kind.is_null());
    RTF_ASSERT(camera_kind(cleared) == "doorbell");   // the model says so
    devices.stop();
}

void test_r_disco::test_talk_capability_saved_and_loaded()
{
    {
        r_devices devices("top_dir");
        devices.start();
        auto c = substream_camera(devices);
        RTF_ASSERT(devices.get_talk_capabilities().empty());     // not asked yet

        r_camera_talk t;
        t.can = 1;
        t.probe_key = "rtsp://10.0.0.5/stream1|admin|x|Reolink Video Doorbell PoE";
        t.codec = "PCMU";
        t.rate = 8000;
        devices.set_talk_capability("cam-1", t);
        r_camera_talk other;
        other.can = 0;
        other.probe_key = "k2";
        devices.set_talk_capability("cam-2", other);

        // Saving the camera whole (as the UI does, with a copy read before) keeps it.
        devices.save_camera(c);
        auto found = devices.get_talk_capabilities();
        RTF_ASSERT(found.size() == 2);
        RTF_ASSERT(found["cam-1"].can == 1 && found["cam-1"].codec == "PCMU" && found["cam-1"].rate == 8000);
        RTF_ASSERT(found["cam-1"].probe_key == t.probe_key);
        RTF_ASSERT(found["cam-2"].can == 0 && found["cam-2"].codec.empty());
        devices.stop();

        // The key is made of the login: cameras.db holds it only encrypted.
        r_db::r_sqlite_conn raw(cameras_db_path(), false);
        auto rows = raw.exec("SELECT probe_key FROM camera_talk WHERE camera_id='cam-1';");
        RTF_ASSERT(rows.size() == 1);
        auto stored = rows.front()["probe_key"].value();
        RTF_ASSERT(!stored.empty() && stored != t.probe_key);
        RTF_ASSERT(stored.find("admin") == string::npos);
        RTF_ASSERT(stored.find("rtsp://") == string::npos);
    }
    {
        // A restart reads it; a removed camera's goes with it.
        r_devices devices("top_dir");
        devices.start();
        RTF_ASSERT(devices.get_talk_capabilities()["cam-1"].can == 1);
        devices.remove_camera(devices.get_camera_by_id("cam-1").value());
        auto found = devices.get_talk_capabilities();
        RTF_ASSERT(found.count("cam-1") == 0);
        RTF_ASSERT(found.count("cam-2") == 1);
        devices.stop();
    }
}

void test_r_disco::test_press_source_saved_and_loaded()
{
    r_devices devices("top_dir");
    devices.start();
    auto c = substream_camera(devices);
    RTF_ASSERT(c.press_source.is_null());
    RTF_ASSERT(camera_press_source(c) == "onvif");     // nothing chosen: ONVIF
    c.press_source = string("reolink_email");
    devices.save_camera(c);
    auto saved = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(saved.press_source.value() == "reolink_email");
    RTF_ASSERT(camera_press_source(saved) == "reolink_email");
    // Rediscovery keeps it.
    r_stream_config sc;
    sc.id = "cam-1";
    sc.ipv4 = "10.0.0.6";
    sc.rtsp_url = "rtsp://10.0.0.6/stream1";
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    RTF_ASSERT(devices.get_camera_by_id("cam-1").value().press_source.value() == "reolink_email");
    devices.stop();

    r_camera x;
    x.press_source = string("sip");                     // not one revere has: ONVIF
    RTF_ASSERT(camera_press_source(x) == "onvif");
    RTF_ASSERT(valid_press_source("onvif"));
    RTF_ASSERT(valid_press_source("reolink_email"));
    RTF_ASSERT(!valid_press_source("Reolink_Email"));
    RTF_ASSERT(!valid_press_source(""));
}

void test_r_disco::test_db_upgrade_adds_press_source()
{
    // A camera from version 12 has no press source after the upgrade: ONVIF.
    make_cameras_db(12, {"manufacturer TEXT", "model TEXT", "firmware_version TEXT", "mac TEXT", "kind TEXT"});
    RTF_ASSERT(db_columns().count("press_source") == 0);
    r_devices devices("top_dir");
    devices.start();
    auto c = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(c.press_source.is_null());
    RTF_ASSERT(camera_press_source(c) == "onvif");
    devices.stop();
    RTF_ASSERT(db_columns().count("press_source") == 1);
    RTF_ASSERT_EQUAL(db_version(), 15);
}

void test_r_disco::test_db_upgrade_from_13_adds_record_from()
{
    // A database that already ran version 13 (the doorbell press source) still gets version 14's record_from, and
    // keeps press_source. An existing camera has none set, so it records from main.
    make_cameras_db(13, {"manufacturer TEXT", "model TEXT", "firmware_version TEXT", "mac TEXT", "press_source TEXT"});
    RTF_ASSERT(db_columns().count("record_from") == 0);
    r_devices devices("top_dir");
    devices.start();
    auto c = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(c.record_from.is_null());
    RTF_ASSERT(!record_from_sub(c));
    devices.stop();
    RTF_ASSERT_EQUAL(db_version(), 15);
    RTF_ASSERT(db_columns().count("record_from") == 1);
    RTF_ASSERT(db_columns().count("press_source") == 1);
}

// A stop (POST /stop_camera) is kept across a restart, and nothing else that saves the camera undoes it.
void test_r_disco::test_stopped_camera_stays_stopped()
{
    {
        r_devices devices("top_dir");
        devices.start();
        auto c = substream_camera(devices);
        RTF_ASSERT(!c.stopped);
        // Only an added camera can be stopped.
        RTF_ASSERT(!devices.set_camera_stopped("cam-1", true, "plugin"));
        RTF_ASSERT(!devices.set_camera_stopped("no-such-camera", true, "plugin"));
        c.state = "assigned";
        devices.save_camera(c);
        auto before = devices.get_camera_by_id("cam-1").value();

        RTF_ASSERT(devices.set_camera_stopped("cam-1", true, "plugin"));
        auto stopped = devices.get_camera_by_id("cam-1").value();
        RTF_ASSERT(stopped.stopped);
        RTF_ASSERT(stopped.stopped_by == "plugin");
        auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
        RTF_ASSERT(stopped.stopped_at_ms > now_ms - 60000 && stopped.stopped_at_ms <= now_ms);
        RTF_ASSERT(devices.get_assigned_cameras().front().stopped);
        // A copy read before the stop, saved after it (a settings change, a move followed), keeps it stopped.
        RTF_ASSERT(!before.stopped);
        before.friendly_name = string("Garage");
        devices.save_camera(before);
        RTF_ASSERT(devices.get_camera_by_id("cam-1").value().stopped);
        RTF_ASSERT(devices.get_camera_by_id("cam-1").value().stopped_by == "plugin");
        RTF_ASSERT(devices.get_camera_by_id("cam-1").value().stopped_at_ms == stopped.stopped_at_ms);
        RTF_ASSERT(devices.get_camera_by_id("cam-1").value().friendly_name.value() == "Garage");
        // So does the camera being found again.
        r_stream_config sc;
        sc.id = "cam-1";
        sc.ipv4 = "10.0.0.6";
        sc.rtsp_url = "rtsp://10.0.0.6/stream1";
        devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
        RTF_ASSERT(devices.get_camera_by_id("cam-1").value().stopped);
        devices.stop();
    }
    {
        // A restart.
        r_devices devices("top_dir");
        devices.start();
        RTF_ASSERT(devices.get_camera_by_id("cam-1").value().stopped);
        RTF_ASSERT(devices.get_camera_by_id("cam-1").value().stopped_by == "plugin");
        RTF_ASSERT(devices.set_camera_stopped("cam-1", false, "person"));
        auto started = devices.get_camera_by_id("cam-1").value();
        RTF_ASSERT(!started.stopped);
        RTF_ASSERT(started.stopped_by.empty() && started.stopped_at_ms == 0);

        // Removed while stopped, then added again: it records. A stop is not something the camera keeps.
        RTF_ASSERT(devices.set_camera_stopped("cam-1", true, "plugin"));
        auto removed = devices.get_camera_by_id("cam-1").value();
        devices.unassign_camera(removed);
        RTF_ASSERT(!devices.get_camera_by_id("cam-1").value().stopped);
        RTF_ASSERT(!devices.set_camera_stopped("cam-1", true, "plugin"));   // not added: can't be stopped
        auto again = devices.get_camera_by_id("cam-1").value();
        again.state = "assigned";
        devices.save_camera(again);
        RTF_ASSERT(!devices.get_camera_by_id("cam-1").value().stopped);
        devices.stop();
    }
}

void test_r_disco::test_db_upgrade_from_14_adds_stopped()
{
    // A camera from version 14 is not stopped after the upgrade, and keeps what it had.
    make_cameras_db(14, {"manufacturer TEXT", "model TEXT", "firmware_version TEXT", "mac TEXT", "press_source TEXT", "record_from TEXT"});
    RTF_ASSERT(db_columns().count("stopped") == 0);
    r_devices devices("top_dir");
    devices.start();
    auto c = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(!c.stopped);
    devices.stop();
    RTF_ASSERT_EQUAL(db_version(), 15);
    RTF_ASSERT(db_columns().count("stopped") == 1);
    RTF_ASSERT(db_columns().count("record_from") == 1);
}

void test_r_disco::test_db_upgrade_existing_camera_has_no_kind()
{
    // A camera from version 11 has no kind after the upgrade: nobody chose one.
    make_cameras_db(11, {"manufacturer TEXT", "model TEXT", "firmware_version TEXT", "mac TEXT"});
    RTF_ASSERT(db_columns().count("kind") == 0);
    r_devices devices("top_dir");
    devices.start();
    auto c = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(c.kind.is_null());
    RTF_ASSERT(camera_kind(c) == "camera");
    devices.stop();
    RTF_ASSERT_EQUAL(db_version(), 15);
    RTF_ASSERT(db_columns().count("kind") == 1);
}

namespace
{
// An agent with one assigned camera "garage" at 10.0.0.93 whose MAC on file is aa:bb:cc:00:00:01.
struct address_fixture
{
    fake_host host;
    // Its own directory (the agent keeps its holds there), unless one is given; removed with it.
    string own_dir;
    r_agent agent;

    static string _make_dir(const string& given, string& own)
    {
        if(!given.empty())
            return given;
        static int n = 0;
        own = (std::filesystem::temp_directory_path() / ("r_disco_address_fixture_" + to_string(++n))).string();
        std::filesystem::remove_all(own);
        return own;
    }

    address_fixture(const r_nullable<string>& mac = _s("aa:bb:cc:00:00:01"), const string& top_dir = string()) : agent(_make_dir(top_dir, own_dir))
    {
        host.cameras["garage"] = _assigned("garage", "10.0.0.93", mac);
        host.wire(agent);
        agent.set_assigned_cameras_cb([this](){ vector<r_camera> out; for(auto& [id, c] : host.cameras) if(c.state == "assigned") out.push_back(c); return out; });
    }
    size_t holds() { return agent.address_checks().size(); }
    ~address_fixture() { if(!own_dir.empty()) std::filesystem::remove_all(own_dir); }
};
}

// Two MACs differ only when both are known and are not the same device's, whatever the notation.
void test_r_disco::test_mac_differs()
{
    RTF_ASSERT(!mac_differs(_s("aa:bb:cc:00:00:01"), _s("AA-BB-CC-00-00-01")));
    RTF_ASSERT(!mac_differs(_s("aa:bb:cc:00:00:01"), _s("aabb.cc00.0001")));
    RTF_ASSERT(mac_differs(_s("aa:bb:cc:00:00:01"), _s("aa:bb:cc:00:00:02")));
    // Unknown on either side says nothing, and so does text that is not a MAC.
    RTF_ASSERT(!mac_differs(r_nullable<string>(), _s("aa:bb:cc:00:00:02")));
    RTF_ASSERT(!mac_differs(_s("aa:bb:cc:00:00:01"), r_nullable<string>()));
    RTF_ASSERT(!mac_differs(r_nullable<string>(), r_nullable<string>()));
    RTF_ASSERT(!mac_differs(_s("aa:bb:cc:00:00:01"), _s("not a mac")));
    RTF_ASSERT(!mac_differs(_s("not a mac"), _s("aa:bb:cc:00:00:01")));
}

// Each discovery pass reads the MAC at the stored address of the cameras it saw there: a different device holds the
// camera, the same one (however its MAC is written) does not, and what can't be read or compared says nothing.
// What the stream keeper does with a held camera (r_address_check.h): one that is running is stopped, one that is not
// is never started (its login would be sent to the device), and a camera that is not held is left alone either way.
void test_r_disco::test_the_keeper_stops_or_never_starts_a_held_camera()
{
    RTF_ASSERT(address_hold_action_for(true, true) == address_hold_action::stop);
    RTF_ASSERT(address_hold_action_for(false, true) == address_hold_action::do_not_start);
    RTF_ASSERT(address_hold_action_for(true, false) == address_hold_action::none);
    RTF_ASSERT(address_hold_action_for(false, false) == address_hold_action::none);
}

void test_r_disco::test_a_different_device_at_a_cameras_address_holds_it()
{
    // The same MAC, written another way: nothing.
    {
        address_fixture f;
        f.host.new_mac = _s("AA-BB-CC-00-00-01");
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.host.lookups == 1 && f.holds() == 0 && f.host.checks.empty());
    }
    // A different MAC: held, and the host told with the address and when.
    {
        address_fixture f;
        f.host.new_mac = _s("0c:cd:d0:03:7b:d9");
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.holds() == 1);
        RTF_ASSERT(f.host.checks.size() == 1 && f.host.checks[0].first == "garage" && !f.host.checks[0].second.is_null());
        RTF_ASSERT(f.host.checks[0].second.value().ipv4 == "10.0.0.93" && f.host.checks[0].second.value().since_ms == f.host.now_ms);
        // It names the device held (normalized MAC), and the card's line says so; with none known there is no line.
        RTF_ASSERT(f.host.checks[0].second.value().seen_mac == "0c:cd:d0:03:7b:d9");
        RTF_ASSERT(address_check_device_line(f.host.checks[0].second.value()).find("0c:cd:d0:03:7b:d9") != string::npos);
        RTF_ASSERT(address_check_device_line(r_address_check()).empty());
        RTF_ASSERT(f.host.saved.empty());      // nothing is written: the camera's record is as it was
    }
    // A MAC that can't be read says nothing: no hold.
    {
        address_fixture f;
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.host.lookups == 1 && f.holds() == 0);
    }
    // No MAC on file to compare with, or not assigned: not read.
    {
        address_fixture none{r_nullable<string>()};
        none.host.new_mac = _s("0c:cd:d0:03:7b:d9");
        none.agent.check_stored_addresses();
        RTF_ASSERT(none.host.lookups == 0 && none.holds() == 0);

        address_fixture f;
        f.host.new_mac = _s("0c:cd:d0:03:7b:d9");
        f.host.cameras["garage"].state = "discovered";
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.host.lookups == 0 && f.holds() == 0);
    }
    // A camera discovery did NOT see at its address is read all the same: a device that took the address after the
    // camera went away answers no discovery as the camera.
    {
        address_fixture f;
        f.host.new_mac = _s("0c:cd:d0:03:7b:d9");
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.holds() == 1 && f.agent.is_address_held("garage") && !f.agent.is_address_held("other"));
    }
    // Nothing answers there (no neighbour entry): nothing changes, and a camera that is off is not held.
    {
        address_fixture f;
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.host.lookups == 1 && f.holds() == 0 && !f.agent.is_address_held("garage"));
    }
    // A hold for a camera that is no longer assigned is dropped, and the host told.
    {
        address_fixture f;
        f.host.new_mac = _s("0c:cd:d0:03:7b:d9");
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.holds() == 1 && load_address_holds(f.own_dir).size() == 1);
        f.host.cameras.erase("garage");
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.holds() == 0 && f.host.checks.back().first == "garage" && f.host.checks.back().second.is_null());
        RTF_ASSERT(load_address_holds(f.own_dir).empty());      // and the file says so
    }
    // A camera whose move is held stays at its stored address meanwhile, so that address is read too.
    {
        address_fixture f;
        f.host.new_mac = _s("0c:cd:d0:03:7b:d9");
        f.agent.apply_discovered_changes({{_discovered("garage", "10.0.0.78"), "h1"}});
        f.agent.recheck_held_moves();
        RTF_ASSERT(f.host.moves["garage"].value().status == "held");
        const int before = f.host.lookups;
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.host.lookups == before + 1 && f.holds() == 1);
    }
    // How often: every five minutes while not held, every minute while held; a held camera whose own MAC is seen
    // again is released at once, and a different device than the first one is held again, as new.
    {
        address_fixture f;
        f.host.new_mac = _s("aa:bb:cc:00:00:01");
        f.agent.check_stored_addresses();
        f.agent.check_stored_addresses();
        f.host.minutes(4);
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.host.lookups == 1);
        f.host.minutes(1);
        f.host.new_mac = _s("0c:cd:d0:03:7b:d9");
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.host.lookups == 2 && f.holds() == 1);
        const auto first_since = f.host.checks.back().second.value().since_ms;
        f.host.now_ms += 30 * 1000;
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.host.lookups == 2);                 // held: not again within a minute
        f.host.now_ms += 40 * 1000;
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.host.lookups == 3 && f.holds() == 1 && f.host.checks.size() == 1);    // the same device: still held, not told again
        f.host.minutes(1);
        f.host.new_mac = _s("0c:cd:d0:03:7b:ee");
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.holds() == 1 && f.host.checks.size() == 2 && f.host.checks[1].second.value().since_ms > first_since);
        f.host.minutes(1);
        f.host.new_mac = _s("aa:bb:cc:00:00:01");        // the camera's own again
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.holds() == 0 && f.host.checks.size() == 3 && f.host.checks[2].second.is_null());
    }
}

// A person's answer that it is their camera: the MAC seen is learned (saved) and the camera released; an answer
// for another device than the one held, or for a camera not held, is refused and changes nothing.
void test_r_disco::test_confirming_a_held_address_learns_the_mac_and_releases_it()
{
    address_fixture f;
    f.host.new_mac = _s("0c:cd:d0:03:7b:d9");
    RTF_ASSERT(f.agent.confirm_address_check("garage", 1) == address_answer::no_hold);
    f.agent.check_stored_addresses();
    const auto since = f.host.checks.back().second.value().since_ms;

    RTF_ASSERT(f.agent.confirm_address_check("garage", since + 1) == address_answer::changed);
    RTF_ASSERT(f.holds() == 1 && f.host.saved.empty());
    RTF_ASSERT(f.agent.confirm_address_check("nobody", since) == address_answer::no_hold);

    RTF_ASSERT(f.agent.confirm_address_check("garage", since) == address_answer::ok);
    RTF_ASSERT(f.holds() == 0);
    RTF_ASSERT(f.host.saved.size() == 1 && f.host.saved[0].mac.value() == "0c:cd:d0:03:7b:d9");
    RTF_ASSERT(f.host.saved[0].ipv4.value() == "10.0.0.93");
    RTF_ASSERT(f.host.checks.back().second.is_null());
    // Once more is refused, and the device it is now is the camera's: not held again.
    RTF_ASSERT(f.agent.confirm_address_check("garage", since) == address_answer::no_hold);
    f.host.minutes(10);
    f.agent.check_stored_addresses();
    RTF_ASSERT(f.holds() == 0);
}

// What is kept of a hold: written as it is raised and as it ends, so a restart brings it back before the stream keeper
// connects, and anything that is not a hold in the file is ignored.
void test_r_disco::test_a_hold_is_kept_across_a_restart()
{
    // The file's text.
    r_address_hold_record r;
    r.ipv4 = "10.0.0.93";
    r.since_ms = 1'800'000'000'123LL;
    r.seen_mac = "0c:cd:d0:03:7b:d9";
    auto back = parse_address_holds(address_holds_json({{"garage", r}}));
    RTF_ASSERT(back.size() == 1 && back["garage"].ipv4 == "10.0.0.93" && back["garage"].since_ms == r.since_ms && back["garage"].seen_mac == r.seen_mac);
    RTF_ASSERT(parse_address_holds("").empty() && parse_address_holds("[1]").empty() && parse_address_holds("not json").empty());
    RTF_ASSERT(parse_address_holds("{\"a\": {\"ipv4\": \"1\"}, \"b\": 5, \"c\": {\"ipv4\": 1, \"since_ms\": 1, \"seen_mac\": \"x\"}}").empty());

    const string dir = (std::filesystem::temp_directory_path() / "r_disco_address_holds_test").string();
    std::filesystem::remove_all(dir);
    RTF_ASSERT(load_address_holds(dir).empty());

    int64_t since = 0;
    {
        address_fixture f(_s("aa:bb:cc:00:00:01"), dir);
        f.host.new_mac = _s("0c:cd:d0:03:7b:d9");
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.holds() == 1);
        since = f.host.checks.back().second.value().since_ms;
        auto saved = load_address_holds(dir);
        RTF_ASSERT(saved.size() == 1 && saved["garage"].since_ms == since && saved["garage"].ipv4 == "10.0.0.93");
    }
    // A new run: restored before anything else, and the host told, so the keeper is told not to connect.
    {
        address_fixture f(_s("aa:bb:cc:00:00:01"), dir);
        RTF_ASSERT(f.holds() == 0 && !f.agent.is_address_held("garage"));
        f.agent.restore_address_holds();
        RTF_ASSERT(f.holds() == 1 && f.agent.is_address_held("garage"));
        RTF_ASSERT(f.host.checks.size() == 1 && f.host.checks[0].first == "garage" && f.host.checks[0].second.value().since_ms == since);
        // A person's answer to the hold shown before the restart still counts.
        f.host.new_mac = _s("0c:cd:d0:03:7b:d9");
        f.agent.check_stored_addresses();       // the same device: still held, the same hold
        RTF_ASSERT(f.holds() == 1 && f.agent.address_checks()["garage"].since_ms == since);
        RTF_ASSERT(f.agent.confirm_address_check("garage", since) == address_answer::ok);
        RTF_ASSERT(load_address_holds(dir).empty());       // confirmed: the file no longer holds it
    }
    // Held again, then the camera's own MAC comes back: released, and the file says so.
    {
        address_fixture f(_s("aa:bb:cc:00:00:01"), dir);
        f.host.new_mac = _s("0c:cd:d0:03:7b:d9");
        f.agent.check_stored_addresses();
        RTF_ASSERT(load_address_holds(dir).size() == 1);
        f.host.minutes(2);
        f.host.new_mac = _s("aa:bb:cc:00:00:01");
        f.agent.check_stored_addresses();
        RTF_ASSERT(f.holds() == 0 && load_address_holds(dir).empty());
    }
    // A restored hold is released by the first check if the camera's own MAC answers.
    {
        address_fixture f(_s("aa:bb:cc:00:00:01"), dir);
        f.host.new_mac = _s("0c:cd:d0:03:7b:d9");
        f.agent.check_stored_addresses();
        address_fixture g(_s("aa:bb:cc:00:00:01"), dir);
        g.agent.restore_address_holds();
        RTF_ASSERT(g.holds() == 1);
        g.host.new_mac = _s("aa:bb:cc:00:00:01");
        g.agent.check_stored_addresses();
        RTF_ASSERT(g.holds() == 0 && g.host.checks.back().second.is_null());
    }
    std::filesystem::remove_all(dir);
}

// Discovery hears a name from whatever answers under a camera's id. A camera that hasn't been added takes it; one that
// has keeps its own, and still takes the rest (the address it's at).
void test_r_disco::test_discovery_does_not_rename_an_added_camera()
{
    r_devices devices("top_dir");
    devices.start();

    auto sc = discovered("cam-1", "Front");
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    sc.camera_name = "Front Door";
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    RTF_ASSERT(devices.get_camera_by_id("cam-1").value().camera_name.value() == "Front Door");

    auto camera = devices.get_camera_by_id("cam-1").value();
    camera.state = "assigned";
    devices.save_camera(camera);

    sc.camera_name = "Someone else";
    sc.ipv4 = "10.0.0.77";
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    auto after = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(after.camera_name.value() == "Front Door");
    RTF_ASSERT(after.ipv4.value() == "10.0.0.77");
    RTF_ASSERT(after.state == "assigned");

    devices.stop();
}

// A device chooses the id it's found under. One that changes it every time doesn't fill the table: past the limit a
// new id takes the place of the one heard from longest ago, and added cameras aren't counted or replaced.
void test_r_disco::test_discovered_cameras_are_limited()
{
    r_devices devices("top_dir");
    devices.start();

    auto mine = discovered("added", "Mine");
    devices.insert_or_update_devices({{mine, hash_stream_config(mine)}});
    auto camera = devices.get_camera_by_id("added").value();
    camera.state = "assigned";
    devices.save_camera(camera);

    auto count_discovered = [&]() {
        int n = 0;
        for(auto& c : devices.get_all_cameras())
            if(c.state == "discovered")
                ++n;
        return n;
    };

    vector<pair<r_stream_config, string>> batch;
    for(int i = 0; i < MAX_DISCOVERED_CAMERAS; ++i)
    {
        auto sc = discovered("found-" + to_string(i), "Found");
        batch.push_back({sc, hash_stream_config(sc)});
    }
    devices.insert_or_update_devices(batch);
    RTF_ASSERT(count_discovered() == MAX_DISCOVERED_CAMERAS);

    // Three more: still at the limit, the three oldest gone, the newest in.
    batch.clear();
    for(int i = 0; i < 3; ++i)
    {
        auto sc = discovered("late-" + to_string(i), "Late");
        batch.push_back({sc, hash_stream_config(sc)});
    }
    devices.insert_or_update_devices(batch);
    RTF_ASSERT(count_discovered() == MAX_DISCOVERED_CAMERAS);
    RTF_ASSERT(devices.get_camera_by_id("found-0").is_null());
    RTF_ASSERT(devices.get_camera_by_id("found-2").is_null());
    RTF_ASSERT(!devices.get_camera_by_id("found-3").is_null());
    RTF_ASSERT(!devices.get_camera_by_id("late-2").is_null());

    // One that is already there is updated in place, and takes nobody's.
    auto again = discovered("found-3", "Renamed");
    devices.insert_or_update_devices({{again, hash_stream_config(again)}});
    RTF_ASSERT(count_discovered() == MAX_DISCOVERED_CAMERAS);
    RTF_ASSERT(!devices.get_camera_by_id("found-4").is_null());

    auto kept = devices.get_camera_by_id("added");
    RTF_ASSERT(!kept.is_null() && kept.value().state == "assigned");

    devices.stop();
}

void test_r_disco::test_a_dropped_camera_is_found_again()
{
    // The agent only passes on a camera that is new or changed, so a real camera that never changes has the oldest
    // row in the table: the first to go when ids flood in. It has to be listed again once discovery next hears it.
    r_devices devices("top_dir");
    r_agent agent("top_dir");
    agent.set_stream_change_cb([&](const vector<pair<r_stream_config, string>>& scs){ devices.insert_or_update_devices(scs); });
    devices.set_discovered_dropped_cb([&](const string& id){ agent.discovered_camera_dropped(id); });
    devices.start();

    auto real = discovered("real", "Front Door");
    agent.process_discovered({real});
    RTF_ASSERT(!devices.get_camera_by_id("real").is_null());

    // A pass that hears it, unchanged, among enough made-up ids to fill the table.
    vector<r_stream_config> flood = {real};
    for(int i = 0; i < MAX_DISCOVERED_CAMERAS; ++i)
        flood.push_back(discovered("made-up-" + to_string(i), "Made up"));
    agent.process_discovered(flood);
    RTF_ASSERT(devices.get_camera_by_id("real").is_null());

    // The next pass hears it again, still unchanged: listed.
    agent.process_discovered({real});
    auto back = devices.get_camera_by_id("real");
    RTF_ASSERT(!back.is_null() && back.value().state == "discovered");
    RTF_ASSERT(back.value().camera_name.value() == "Front Door");

    // And a pass after that, with nothing dropped in between, passes nothing on (it isn't written at every pass).
    int passed = 0;
    agent.set_stream_change_cb([&](const vector<pair<r_stream_config, string>>& scs){ passed += (int)scs.size(); });
    agent.process_discovered({real});
    RTF_ASSERT(passed == 0);

    devices.stop();
}

void test_r_disco::test_remembered_configs_are_limited()
{
    r_agent agent("top_dir");
    int passed = 0;
    agent.set_stream_change_cb([&](const vector<pair<r_stream_config, string>>& scs){ passed += (int)scs.size(); });

    auto real = discovered("real", "Front Door");
    agent.process_discovered({real});
    RTF_ASSERT(passed == 1 && agent.remembered_configs() == 1);

    // A device that answers under a new id every time, a few each pass: what is remembered stops growing.
    int n = 0;
    for(int pass = 0; pass < 300; ++pass)
    {
        vector<r_stream_config> heard = {real};
        for(int i = 0; i < 8; ++i)
            heard.push_back(discovered("made-up-" + to_string(n++), "Made up"));
        agent.process_discovered(heard);
        RTF_ASSERT(agent.remembered_configs() <= MAX_REMEMBERED_CONFIGS);
    }
    RTF_ASSERT(n > (int)MAX_REMEMBERED_CONFIGS);

    // The real camera, heard at every pass, was passed on once only.
    RTF_ASSERT(passed == 1 + n);

    // Under the limit nothing is forgotten: a camera that misses a pass isn't passed on again.
    r_agent under_limit("top_dir");
    int under_limit_passed = 0;
    under_limit.set_stream_change_cb([&](const vector<pair<r_stream_config, string>>& scs){ under_limit_passed += (int)scs.size(); });
    auto other = discovered("other", "Back Door");
    under_limit.process_discovered({real, other});
    under_limit.process_discovered({other});
    under_limit.process_discovered({real, other});
    RTF_ASSERT(under_limit_passed == 2 && under_limit.remembered_configs() == 2);
}

// The stored row's URLs and whether its credentials read back as the plain text given (they're kept encrypted).
static map<string, r_nullable<string>> stored_row(const string& id)
{
    r_db::r_sqlite_conn conn(cameras_db_path(), false);
    auto stmt = conn.prepare("SELECT * FROM cameras WHERE id=?;");
    stmt.bind(1, id);
    return stmt.exec().front();
}

void test_r_disco::test_a_saved_camera_keeps_no_login_in_its_url()
{
    // Under a key of this test's own (never the user's).
    r_fs::mkdir_p(TEST_KEY_DIR);
    r_secure_store::set_key_dir(TEST_KEY_DIR);
    {
        r_devices devices("top_dir");
        devices.start();
        r_camera c;
        c.id = "cam-1";
        c.state = "assigned";
        c.rtsp_url = string("rtsp://admin:s3cret@10.0.0.5/stream1");
        c.sub_rtsp_url = string("rtsp://admin:s3cret@10.0.0.5/stream2");
        devices.save_camera(c);

        auto saved = devices.get_camera_by_id("cam-1").value();
        RTF_ASSERT(saved.rtsp_url.value() == "rtsp://10.0.0.5/stream1");
        RTF_ASSERT(saved.sub_rtsp_url.value() == "rtsp://10.0.0.5/stream2");
        RTF_ASSERT(saved.rtsp_username.value() == "admin");
        RTF_ASSERT(saved.rtsp_password.value() == "s3cret");
        devices.stop();
    }
    auto row = stored_row("cam-1");
    RTF_ASSERT(row.at("rtsp_url").value() == "rtsp://10.0.0.5/stream1");
    RTF_ASSERT(row.at("sub_rtsp_url").value() == "rtsp://10.0.0.5/stream2");
    RTF_ASSERT(row.at("rtsp_password").value().find("s3cret") == string::npos);
}

void test_r_disco::test_discovery_keeps_no_login_in_the_url()
{
    r_fs::mkdir_p(TEST_KEY_DIR);
    r_secure_store::set_key_dir(TEST_KEY_DIR);
    r_devices devices("top_dir");
    devices.start();

    // A camera that gives its login in its stream's URL: the login becomes its credentials.
    auto sc = discovered("cam-1", "Front");
    sc.rtsp_url = "rtsp://admin:s3cret@10.0.0.5/stream1";
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    auto found = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(found.rtsp_url.value() == "rtsp://10.0.0.5/stream1");
    RTF_ASSERT(found.rtsp_username.value() == "admin");
    RTF_ASSERT(found.rtsp_password.value() == "s3cret");

    // One that has credentials keeps them.
    found.rtsp_username = string("owner");
    found.rtsp_password = string("mine");
    devices.save_camera(found);
    sc.rtsp_url = "rtsp://viewer:other@10.0.0.5/stream1";
    devices.insert_or_update_devices({{sc, hash_stream_config(sc)}});
    auto again = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(again.rtsp_url.value() == "rtsp://10.0.0.5/stream1");
    RTF_ASSERT(again.rtsp_username.value() == "owner");
    RTF_ASSERT(again.rtsp_password.value() == "mine");

    devices.stop();
}

void test_r_disco::test_db_upgrade_moves_logins_out_of_urls()
{
    r_fs::mkdir_p(TEST_KEY_DIR);
    r_secure_store::set_key_dir(TEST_KEY_DIR);
    if(r_fs::file_exists(cameras_db_path()))
        r_fs::remove_file(cameras_db_path());
    make_cameras_db(14, {"manufacturer TEXT", "model TEXT", "firmware_version TEXT", "mac TEXT", "sub_mode TEXT",
                         "sub_status TEXT", "sub_rtsp_url TEXT", "sub_analysis INTEGER", "record_from TEXT"});
    {
        // A camera saved by an older build, with the login in its URLs.
        r_db::r_sqlite_conn conn(cameras_db_path(), true);
        conn.exec("UPDATE cameras SET rtsp_url='rtsp://admin:s3cret@10.0.0.5/stream1', sub_rtsp_url='rtsp://admin:s3cret@10.0.0.5/stream2';");
    }

    r_devices devices("top_dir");
    devices.start();
    auto c = devices.get_camera_by_id("cam-1").value();
    RTF_ASSERT(c.rtsp_url.value() == "rtsp://10.0.0.5/stream1");
    RTF_ASSERT(c.sub_rtsp_url.value() == "rtsp://10.0.0.5/stream2");
    RTF_ASSERT(c.rtsp_username.value() == "admin");
    RTF_ASSERT(c.rtsp_password.value() == "s3cret");
    devices.stop();

    auto row = stored_row("cam-1");
    RTF_ASSERT(row.at("rtsp_url").value() == "rtsp://10.0.0.5/stream1");
    RTF_ASSERT(row.at("rtsp_username").value() != "admin");
}

void test_r_disco::test_db_upgrade_leaves_credentials_it_cant_read()
{
    // An ONVIF camera whose stored credentials won't decrypt (here, not encrypted at all): it keeps its own, so the
    // pass takes the login out of its URL and leaves the columns exactly as they were, not encrypted a second time.
    r_fs::mkdir_p(TEST_KEY_DIR);
    r_secure_store::set_key_dir(TEST_KEY_DIR);
    if(r_fs::file_exists(cameras_db_path()))
        r_fs::remove_file(cameras_db_path());
    make_cameras_db(14, {"manufacturer TEXT", "model TEXT", "firmware_version TEXT", "mac TEXT", "sub_mode TEXT",
                         "sub_status TEXT", "sub_rtsp_url TEXT", "sub_analysis INTEGER", "record_from TEXT"});
    {
        r_db::r_sqlite_conn conn(cameras_db_path(), true);
        conn.exec("UPDATE cameras SET xaddrs='http://10.0.0.5/onvif/device_service', rtsp_username='owner', rtsp_password='mine', "
                  "rtsp_url='rtsp://viewer:other@10.0.0.5/stream1';");
    }

    r_devices devices("top_dir");
    devices.start();
    devices.stop();

    auto row = stored_row("cam-1");
    RTF_ASSERT(row.at("rtsp_url").value() == "rtsp://10.0.0.5/stream1");
    RTF_ASSERT(row.at("rtsp_username").value() == "owner");
    RTF_ASSERT(row.at("rtsp_password").value() == "mine");
}
