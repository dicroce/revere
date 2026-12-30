#include "test_r_storage_ops.h"
#include "r_vss/r_storage_ops.h"
#include "r_vss/r_substream_recorder.h"
#include "r_storage/r_thumb_storage_file.h"
#include "r_storage/r_storage_file.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_disco/r_agent.h"
#include "r_disco/r_devices.h"
#include "r_db/r_sqlite_conn.h"
#include "r_vss/r_query.h"
#include "r_vss/r_stream_keeper.h"
#include "r_disco/r_camera.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

using namespace r_vss;
using namespace std;
namespace fs = std::filesystem;

REGISTER_TEST_FIXTURE(test_r_storage_ops);

// Moving a camera's storage must never lose a recording: the camera is saved
// only once every file is in place, a copied file's original is deleted only
// after that save, and a cancel or failure before it puts everything back.

static fs::path _root;
static fs::path _from;
static fs::path _to;

void test_r_storage_ops::setup()
{
    _root = fs::temp_directory_path() / ("r_storage_ops_ut_" + to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::remove_all(_root);
    _from = _root / "from";
    _to = _root / "to";
    fs::create_directories(_from);
    fs::create_directories(_to);
}

void test_r_storage_ops::teardown()
{
    std::error_code ec;
    fs::remove_all(_root, ec);
}

static void _write(const fs::path& p, const string& body)
{
    ofstream out(p, ios::binary);
    out << body;
}

static string _read(const fs::path& p)
{
    ifstream in(p, ios::binary);
    return string(istreambuf_iterator<char>(in), istreambuf_iterator<char>());
}

// A recording and its motion file, and where each should go.
static vector<pair<string, string>> _camera_files()
{
    _write(_from / "cam.nts", string(9 * 1024 * 1024, 'n'));  // over two copy chunks
    _write(_from / "cam.mdb", "motion");
    return {
        {(_from / "cam.nts").string(), (_to / "cam.nts").string()},
        {(_from / "cam.mdb").string(), (_to / "cam.mdb").string()},
    };
}

// Another filesystem, as far as move_storage_files can tell: rename fails.
static bool _no_rename(const string&, const string&) { return false; }

void test_r_storage_ops::test_rename_moves_then_commits()
{
    auto moves = _camera_files();
    r_storage_op op;
    bool both_there_at_commit = false;
    move_storage_files(moves, op, [&]() {
        both_there_at_commit = fs::exists(_to / "cam.nts") && fs::exists(_to / "cam.mdb");
    });
    RTF_ASSERT(both_there_at_commit);
    RTF_ASSERT(!fs::exists(_from / "cam.nts") && !fs::exists(_from / "cam.mdb"));
    RTF_ASSERT(_read(_to / "cam.mdb") == "motion");
    RTF_ASSERT(op.progress.load() == 1.f);
}

void test_r_storage_ops::test_copy_keeps_sources_until_commit()
{
    auto moves = _camera_files();
    r_storage_op op;
    bool sources_kept_at_commit = false;
    bool copies_there_at_commit = false;
    move_storage_files(moves, op, [&]() {
        sources_kept_at_commit = fs::exists(_from / "cam.nts") && fs::exists(_from / "cam.mdb");
        copies_there_at_commit = fs::file_size(_to / "cam.nts") == 9 * 1024 * 1024 && _read(_to / "cam.mdb") == "motion";
    }, _no_rename);
    // Until the save, both copies of everything exist; after it, only the new ones.
    RTF_ASSERT(sources_kept_at_commit);
    RTF_ASSERT(copies_there_at_commit);
    RTF_ASSERT(!fs::exists(_from / "cam.nts") && !fs::exists(_from / "cam.mdb"));
    RTF_ASSERT(fs::exists(_to / "cam.nts") && fs::exists(_to / "cam.mdb"));
}

// A camera's thumbnail database was open when its files were listed, so SQLite's -shm and -wal were there; closing it
// removed them before their turn. The move goes on without them, by rename or by copy. Another file gone by its turn
// still fails the move, which puts everything back.
void test_r_storage_ops::test_a_database_sidecar_gone_by_its_turn_is_skipped()
{
    for(bool copy : {false, true})
    {
        teardown();   // the last round's folder, so none is left behind
        setup();
        auto moves = _camera_files();
        _write(_from / "cam.thumbs.db", "thumbs");
        moves.push_back({(_from / "cam.thumbs.db").string(), (_to / "cam.thumbs.db").string()});
        moves.push_back({(_from / "cam.thumbs.db-shm").string(), (_to / "cam.thumbs.db-shm").string()});
        moves.push_back({(_from / "cam.thumbs.db-wal").string(), (_to / "cam.thumbs.db-wal").string()});
        r_storage_op op;
        bool committed = false;
        auto rename = [](const string& src, const string& dst) { std::error_code ec; fs::rename(src, dst, ec); return !ec; };
        bool threw = false;
        try
        {
            if(copy)
                move_storage_files(moves, op, [&]() { committed = true; }, _no_rename);
            else
                move_storage_files(moves, op, [&]() { committed = true; }, rename);
        }
        catch(const std::exception&) { threw = true; }
        RTF_ASSERT(!threw);
        RTF_ASSERT(committed);
        RTF_ASSERT(_read(_to / "cam.thumbs.db") == "thumbs" && _read(_to / "cam.mdb") == "motion");
        RTF_ASSERT(fs::file_size(_to / "cam.nts") == 9 * 1024 * 1024);
        RTF_ASSERT(!fs::exists(_to / "cam.thumbs.db-shm") && !fs::exists(_to / "cam.thumbs.db-wal"));
        RTF_ASSERT(!fs::exists(_from / "cam.nts") && !fs::exists(_from / "cam.thumbs.db"));

        // The database itself gone: the move fails, and what it moved goes back.
        teardown();   // the last round's folder, so none is left behind
        setup();
        moves = _camera_files();
        moves.push_back({(_from / "cam.thumbs.db").string(), (_to / "cam.thumbs.db").string()});
        committed = false;
        threw = false;
        try
        {
            if(copy)
                move_storage_files(moves, op, [&]() { committed = true; }, _no_rename);
            else
                move_storage_files(moves, op, [&]() { committed = true; }, rename);
        }
        catch(const std::exception&) { threw = true; }
        RTF_ASSERT(threw);
        RTF_ASSERT(!committed);
        RTF_ASSERT(fs::exists(_from / "cam.nts") && fs::exists(_from / "cam.mdb"));
        RTF_ASSERT(!fs::exists(_to / "cam.nts") && !fs::exists(_to / "cam.mdb"));
    }
}

void test_r_storage_ops::test_cancel_partway_puts_everything_back()
{
    // Same filesystem for the recording, then a cancel while the motion file copies:
    // the recording, already renamed, must come back, and nothing is saved.
    for(bool copy_first : {false, true})
    {
        teardown();
        setup();
        auto moves = _camera_files();
        r_storage_op op;
        int renames = 0;
        bool committed = false;
        auto rename_then_cancel = [&](const string& src, const string& dst) -> bool {
            if(renames++ == 0 && !copy_first)
            {
                fs::rename(src, dst);
                return true;
            }
            op.cancel_requested = true;   // the next copy stops at its first chunk
            return false;
        };
        bool threw = false;
        try { move_storage_files(moves, op, [&]() { committed = true; }, rename_then_cancel); }
        catch(const std::exception&) { threw = true; }
        RTF_ASSERT(threw);
        RTF_ASSERT(!committed);
        RTF_ASSERT(fs::file_size(_from / "cam.nts") == 9 * 1024 * 1024);
        RTF_ASSERT(_read(_from / "cam.mdb") == "motion");
        RTF_ASSERT(!fs::exists(_to / "cam.nts") && !fs::exists(_to / "cam.mdb"));
        teardown();
    }
}

void test_r_storage_ops::test_cancel_between_files()
{
    // Cancel pressed once the recording has moved: the motion file, which would rename at
    // once, isn't moved, nothing is saved, and the recording comes back.
    auto moves = _camera_files();
    r_storage_op op;
    bool committed = false;
    auto rename_then_cancel = [&](const string& src, const string& dst) -> bool {
        fs::rename(src, dst);
        op.cancel_requested = true;
        return true;
    };
    bool threw = false;
    try { move_storage_files(moves, op, [&]() { committed = true; }, rename_then_cancel); }
    catch(const std::exception&) { threw = true; }
    RTF_ASSERT(threw);
    RTF_ASSERT(!committed);
    RTF_ASSERT(fs::file_size(_from / "cam.nts") == 9 * 1024 * 1024);
    RTF_ASSERT(_read(_from / "cam.mdb") == "motion");
    RTF_ASSERT(!fs::exists(_to / "cam.nts") && !fs::exists(_to / "cam.mdb"));
}

void test_r_storage_ops::test_failed_save_puts_everything_back()
{
    // Renamed and copied alike: a save that throws leaves the files where the camera says they are.
    for(bool copy : {false, true})
    {
        teardown();
        setup();
        auto moves = _camera_files();
        r_storage_op op;
        bool threw = false;
        try
        {
            move_storage_files(moves, op, []() { throw std::runtime_error("database is locked"); },
                               copy ? std::function<bool(const string&, const string&)>(_no_rename) : nullptr);
        }
        catch(const std::exception& e) { threw = string(e.what()) == "database is locked"; }
        RTF_ASSERT(threw);
        RTF_ASSERT(fs::file_size(_from / "cam.nts") == 9 * 1024 * 1024);
        RTF_ASSERT(_read(_from / "cam.mdb") == "motion");
        RTF_ASSERT(!fs::exists(_to / "cam.nts") && !fs::exists(_to / "cam.mdb"));
        teardown();
    }
}

void test_r_storage_ops::test_failed_copy_leaves_no_partial_file()
{
    // The second file can't be read: the first file's copy is removed, its original kept.
    auto moves = _camera_files();
    moves.push_back({(_from / "missing.mdnts").string(), (_to / "missing.mdnts").string()});
    r_storage_op op;
    bool committed = false;
    bool threw = false;
    try { move_storage_files(moves, op, [&]() { committed = true; }, _no_rename); }
    catch(const std::exception&) { threw = true; }
    RTF_ASSERT(threw);
    RTF_ASSERT(!committed);
    RTF_ASSERT(fs::exists(_from / "cam.nts") && fs::exists(_from / "cam.mdb"));
    RTF_ASSERT(!fs::exists(_to / "cam.nts") && !fs::exists(_to / "cam.mdb") && !fs::exists(_to / "missing.mdnts"));
}

// A camera's substream ring (<name>_sub.nts, 130 MiB) goes with its other files when they're deleted, and only that
// camera's: a ring of the same name in another directory and a neighbour's stay.
void test_r_storage_ops::test_deleting_a_camera_takes_its_substream_ring()
{
    auto touch = [](const fs::path& p) { std::ofstream(p.string(), std::ios::binary) << "x"; };
    fs::create_directories(_from);
    fs::create_directories(_to);
    touch(_from / "front.nts");
    touch(_from / "front_sub.nts");
    touch(_from / "back.nts");
    touch(_from / "back_sub.nts");
    touch(_to / "front_sub.nts");

    r_disco::r_camera camera;
    camera.id = "front";
    camera.record_file_path = (_from / "front.nts").string();

    RTF_ASSERT((fs::path(substream_ring_path((_from / "front.nts").string())) == _from / "front_sub.nts"));
    RTF_ASSERT_EQUAL(delete_camera_files(_root.string(), {camera}, camera), string());

    RTF_ASSERT(!fs::exists(_from / "front.nts"));
    RTF_ASSERT(!fs::exists(_from / "front_sub.nts"));
    RTF_ASSERT(fs::exists(_from / "back.nts"));
    RTF_ASSERT(fs::exists(_from / "back_sub.nts"));
    RTF_ASSERT(fs::exists(_to / "front_sub.nts"));
}

// A camera's thumbnail strip (<name>.thumbs), its catalog and the catalog's journals go with its other files when they're
// deleted, and only that camera's.
void test_r_storage_ops::test_deleting_a_camera_takes_its_thumbnail_strip()
{
    auto touch = [](const fs::path& p) { std::ofstream(p.string(), std::ios::binary) << "x"; };
    fs::create_directories(_from);
    fs::create_directories(_to);
    for(const char* name : {"front.nts", "front.thumbs", "front.thumbs.db", "front.thumbs.db-shm", "front.thumbs.db-wal",
                            "back.nts", "back.thumbs", "back.thumbs.db"})
        touch(_from / name);
    touch(_to / "front.thumbs");

    r_disco::r_camera camera;
    camera.id = "front";
    camera.record_file_path = (_from / "front.nts").string();

    RTF_ASSERT_EQUAL(delete_camera_files(_root.string(), {camera}, camera), string());

    for(const char* name : {"front.nts", "front.thumbs", "front.thumbs.db", "front.thumbs.db-shm", "front.thumbs.db-wal"})
        RTF_ASSERT(!fs::exists(_from / name));
    for(const char* name : {"back.nts", "back.thumbs", "back.thumbs.db"})
        RTF_ASSERT(fs::exists(_from / name));
    RTF_ASSERT(fs::exists(_to / "front.thumbs"));
}

// The setup and retention dialogs show one size, the recording file and its thumbnail strip, and the strip is made with
// the recording for the same days: the size shown is the room taken.
void test_r_storage_ops::test_a_strip_is_made_beside_the_recording_for_the_days_asked()
{
    using namespace r_storage;
    const auto nts = (_from / "front.nts").string();
    const auto strip = _from / "front.thumbs";

    RTF_ASSERT(allocate_camera_strip(nts, thumb_blocks_for_days(2.0)));
    RTF_ASSERT(fs::exists(strip));
    RTF_ASSERT_EQUAL((uint64_t)fs::file_size(strip), thumb_bytes_for_days(2.0));
    RTF_ASSERT_EQUAL(thumb_blocks_of_file(strip.string()), thumb_blocks_for_days(2.0));

    // One that is there is left as it is: its pictures are not lost to a second asking.
    RTF_ASSERT(allocate_camera_strip(nts, thumb_blocks_for_days(1.0)));
    RTF_ASSERT_EQUAL((uint64_t)fs::file_size(strip), thumb_bytes_for_days(2.0));

    // No recording, no size, or a folder that isn't there: no strip, said so, and nothing thrown.
    RTF_ASSERT(!allocate_camera_strip("", thumb_blocks_for_days(1.0)));
    RTF_ASSERT(!allocate_camera_strip((_from / "back.nts").string(), 0));
    RTF_ASSERT(!fs::exists(_from / "back.thumbs"));
    RTF_ASSERT(!allocate_camera_strip((_root / "no_such_folder" / "side.nts").string(), thumb_blocks_for_days(1.0)));

    // A camera's picture files together, as the dialogs count them: the strip, and with motion detection its event
    // pictures at their starting size.
    const auto quiet = (_from / "quiet.nts").string();
    RTF_ASSERT(allocate_camera_pictures(quiet, 1.0, false));
    RTF_ASSERT(fs::exists(_from / "quiet.thumbs"));
    RTF_ASSERT(!fs::exists(_from / "quiet.pics"));
    RTF_ASSERT_EQUAL(camera_pictures_bytes_on_disk(quiet), thumb_bytes_on_disk((_from / "quiet.thumbs").string()));

    const auto busy = (_from / "busy.nts").string();
    RTF_ASSERT(allocate_camera_pictures(busy, 1.0, true));
    RTF_ASSERT(fs::exists(_from / "busy.thumbs"));
    RTF_ASSERT(fs::exists(_from / "busy.pics"));
    RTF_ASSERT_EQUAL(thumb_blocks_of_file((_from / "busy.pics").string()), event_picture_blocks_for_days(1.0));
    RTF_ASSERT_EQUAL((uint64_t)fs::file_size(_from / "busy.thumbs") + (uint64_t)fs::file_size(_from / "busy.pics"),
                     camera_pictures_bytes_for_days(1.0, true));
    // One that is there is left as it is.
    RTF_ASSERT(allocate_camera_event_pictures(busy, 2));
    RTF_ASSERT_EQUAL(thumb_blocks_of_file((_from / "busy.pics").string()), event_picture_blocks_for_days(1.0));
    RTF_ASSERT(!allocate_camera_event_pictures("", 4));
    RTF_ASSERT(!allocate_camera_event_pictures(busy, 0));
    RTF_ASSERT(!allocate_camera_pictures((_root / "no_such_folder" / "side.nts").string(), 1.0, true));
}

static r_disco::r_camera _entry(const string& id, const string& state, const string& nts, const string& mdb = string())
{
    r_disco::r_camera c;
    c.id = id;
    c.state = state;
    c.camera_name.set_value(id + " name");
    c.rtsp_url.set_value("rtsp://127.0.0.1:1/none");
    c.record_file_path.set_value(nts);
    if(!mdb.empty())
        c.motion_detection_file_path.set_value(mdb);
    return c;
}

static const vector<string> CAMERA_FILE_ENDS = {".nts", ".db", "_sub.nts", "_sub.db", ".thumbs", ".thumbs.db", ".pics", ".mdb", ".mdnts", ".mdnts.db"};

static void _make_files(const fs::path& dir, const string& name)
{
    fs::create_directories(dir);
    for(const auto& e : CAMERA_FILE_ENDS)
        _write(dir / (name + e), name + e);
}

// How many of the camera's files are there with what was put in them.
static size_t _files_left(const fs::path& dir, const string& name)
{
    size_t n = 0;
    for(const auto& e : CAMERA_FILE_ENDS)
        n += fs::exists(dir / (name + e)) && _read(dir / (name + e)) == name + e;
    return n;
}

// A camera set up again on its existing recording leaves two entries with its paths. Nothing of the files goes while
// either names them, whichever is removed and however the paths are spelled.
void test_r_storage_ops::test_files_another_entry_uses_are_never_deleted()
{
    const auto video = _root / "video";
    const auto top = _root.string();
    const auto nts = (video / "Garage.nts").string(), mdb = (video / "Garage.mdb").string();
    std::error_code no_links;   // Windows makes them only for some accounts
    fs::create_directory_symlink(video, _root / "link", no_links);
    fs::create_directories(video / "deeper");

    const auto live = _entry("new", "assigned", nts, mdb);
    vector<r_disco::r_camera> twins = {
        _entry("old", "discovered", nts, mdb),
        _entry("old", "discovered", "Garage.nts", "Garage.mdb"),                          // names in the video folder
        _entry("old", "discovered", nts),                                                  // the recording alone
        _entry("old", "discovered", (_from / "other.nts").string(), mdb),                  // the motion file alone
        _entry("old", "discovered", (video / "deeper" / ".." / "Garage.nts").string()),
        _entry("old", "", nts, mdb),                                                       // a row without a state
        _entry("old", "assigned", nts, mdb),
    };
    if(!no_links)
        twins.push_back(_entry("old", "discovered", (_root / "link" / "Garage.nts").string()));   // through a link
    for(const auto& twin : twins)
    {
        _make_files(video, "Garage");
        const vector<r_disco::r_camera> all = {live, twin};
        RTF_ASSERT(!delete_camera_files(top, all, live).empty());
        RTF_ASSERT(!delete_camera_files(top, all, twin).empty());
        RTF_ASSERT_EQUAL(_files_left(video, "Garage"), CAMERA_FILE_ENDS.size());
    }

    // Files that aren't there now (their drive is unplugged) are compared by path, however it is written.
    for(const auto& end : CAMERA_FILE_ENDS)
        fs::remove(video / (string("Garage") + end));
    const auto spelled = _entry("old", "discovered", (video / "deeper" / ".." / "Garage.nts").string());
    RTF_ASSERT(files_shared_with(top, {live, spelled}, live).any());

    // The entry forgotten, or on files of its own: they are deleted.
    const auto elsewhere = _entry("old", "discovered", (_from / "Garage.nts").string(), (_from / "Garage.mdb").string());
    for(const auto& all : vector<vector<r_disco::r_camera>>{{live}, {live, elsewhere}})
    {
        _make_files(video, "Garage");
        _make_files(_from, "Garage");
        RTF_ASSERT_EQUAL(delete_camera_files(top, all, live), string());
        RTF_ASSERT_EQUAL(_files_left(video, "Garage"), (size_t)0);
        RTF_ASSERT_EQUAL(_files_left(_from, "Garage"), CAMERA_FILE_ENDS.size());
    }

    // A list the camera isn't in wasn't read: nothing is known about who uses the files.
    _make_files(video, "Garage");
    RTF_ASSERT(!delete_camera_files(top, {}, live).empty());
    RTF_ASSERT_EQUAL(_files_left(video, "Garage"), CAMERA_FILE_ENDS.size());
}

// "Front door" keeps its smaller stream in Front_door_sub.nts, which is the recording of a camera named "Front door sub".
void test_r_storage_ops::test_a_ring_that_is_another_cameras_recording_is_kept()
{
    const auto door_nts = (_from / "Front_door.nts").string(), sub_nts = (_from / "Front_door_sub.nts").string();
    auto door = _entry("door", "assigned", door_nts, (_from / "Front_door.mdb").string());
    const auto named_sub = _entry("named-sub", "assigned", sub_nts, (_from / "Front_door_sub.mdb").string());

    // Removing the first deletes its own files, and leaves the other's recording.
    _make_files(_from, "Front_door");
    RTF_ASSERT_EQUAL(delete_camera_files(_root.string(), {door, named_sub}, door), string());
    RTF_ASSERT_EQUAL(_files_left(_from, "Front_door"), (size_t)2);
    RTF_ASSERT(fs::exists(sub_nts) && fs::exists(_from / "Front_door_sub.db"));

    // The other's files are its own, whether or not the first has a smaller stream: that is never recorded there.
    door.sub_mode.set_value("on");
    door.sub_status.set_value("ok");
    door.sub_rtsp_url.set_value("rtsp://127.0.0.1:1/sub");
    RTF_ASSERT(substream_wanted(door));
    RTF_ASSERT_EQUAL(delete_camera_files(_root.string(), {door, named_sub}, named_sub), string());
    RTF_ASSERT(!fs::exists(sub_nts));
}

void test_r_storage_ops::test_a_person_is_told_who_else_uses_the_files()
{
    const auto nts = (_from / "Garage.nts").string();
    const auto camera = _entry("this", "assigned", nts);
    auto old = _entry("old", "discovered", nts), live = _entry("live", "assigned", nts);
    old.friendly_name.set_value("Garage");
    old.ipv4.set_value("192.0.2.7");
    const auto top = _root.string();

    auto shared = files_shared_with(top, {camera, old}, camera);
    RTF_ASSERT(shared.any() && shared.live.is_null());
    RTF_ASSERT(files_kept_note(shared).find("\"Garage\" (192.0.2.7)") != string::npos);
    RTF_ASSERT(files_kept_note(shared).find("forget that entry") != string::npos);
    RTF_ASSERT(files_deleted_note(shared).find("\"Garage\" (192.0.2.7)") != string::npos);

    // An added camera comes first, wherever it is in the list, and there's nothing to forget.
    shared = files_shared_with(top, {camera, old, live}, camera);
    RTF_ASSERT_EQUAL(shared.live.value().id, string("live"));
    RTF_ASSERT(files_kept_note(shared).find("live name") != string::npos);
    RTF_ASSERT(files_kept_note(shared).find("forget") == string::npos);

    shared = files_shared_with(top, {camera}, camera);
    RTF_ASSERT(!shared.any());
    RTF_ASSERT(files_kept_note(shared).empty() && files_deleted_note(shared).empty());
}

namespace
{
// Real devices and a stream keeper that is never started: enough for what an operation refuses, as it suspends the
// camera (which waits for the keeper) only once it goes ahead.
struct ops_rig
{
    string top;
    r_disco::r_devices devices;
    r_disco::r_agent agent;
    unique_ptr<r_stream_keeper> sk;

    explicit ops_rig(const string& t) : top(t), devices(t), agent(t)
    {
        gst_init(nullptr, nullptr);
        devices.start();
        // The keeper isn't started, but its web server is, on Revere's own ports: where they're taken it goes without.
        sk = make_unique<r_stream_keeper>(devices, agent, top, RTF_NEXT_PORT());
    }
    ~ops_rig()
    {
        sk.reset();
        devices.stop();
    }
};
}

// Removing a camera with its files, through what the web UI calls.
void test_r_storage_ops::test_remove_says_why_the_files_were_kept()
{
    ops_rig rig(_root.string());
    const auto nts = (_from / "Garage.nts").string(), mdb = (_from / "Garage.mdb").string();
    rig.devices.save_camera(_entry("new", "assigned", nts, mdb));
    rig.devices.save_camera(_entry("old", "discovered", nts, mdb));

    // The old entry, by its id: the camera that records keeps its files.
    _make_files(_from, "Garage");
    RTF_ASSERT(query_remove_camera(rig.top, rig.devices, "old", true).find("new name") != string::npos);
    RTF_ASSERT_EQUAL(_files_left(_from, "Garage"), CAMERA_FILE_ENDS.size());
    RTF_ASSERT_EQUAL(rig.devices.get_camera_by_id("new").value().state, string("assigned"));

    // The camera itself: removed, its files kept for the old entry.
    RTF_ASSERT(query_remove_camera(rig.top, rig.devices, "new", true).find("old name") != string::npos);
    RTF_ASSERT_EQUAL(rig.devices.get_camera_by_id("new").value().state, string("discovered"));
    RTF_ASSERT_EQUAL(_files_left(_from, "Garage"), CAMERA_FILE_ENDS.size());

    // The old entry forgotten, they go.
    rig.devices.remove_camera(rig.devices.get_camera_by_id("old").value());
    RTF_ASSERT_EQUAL(query_remove_camera(rig.top, rig.devices, "new", true), string());
    RTF_ASSERT_EQUAL(_files_left(_from, "Garage"), (size_t)0);
}

void test_r_storage_ops::test_operations_leave_another_cameras_files_alone()
{
    ops_rig rig(_root.string());
    const auto nts = (_from / "Garage.nts").string(), mdb = (_from / "Garage.mdb").string();
    auto camera = _entry("new", "assigned", nts, mdb);
    rig.devices.save_camera(camera);
    rig.devices.save_camera(_entry("twin", "assigned", nts, mdb));

    // While another added camera uses them, none of the operations touches the files.
    _make_files(_from, "Garage");
    auto refused = [&](const std::function<void(r_storage_op&)>& run) {
        r_storage_op op;
        run(op);
        return op.error && !op.running && op.get_status() == "Error: The camera \"twin name\" uses the same files, so they can't be moved or deleted." && _files_left(_from, "Garage") == CAMERA_FILE_ENDS.size();
    };
    RTF_ASSERT(refused([&](r_storage_op& op) { storage_move(rig.top, *rig.sk, rig.devices, camera, _to.string(), op); }));
    RTF_ASSERT(refused([&](r_storage_op& op) { storage_reset(rig.top, *rig.sk, rig.devices, camera, _to.string(), op); }));
    RTF_ASSERT(refused([&](r_storage_op& op) { storage_change_retention(rig.top, *rig.sk, rig.devices, camera, 5, 65536, 1.0, op); }));
    RTF_ASSERT(fs::is_empty(_to));

    // Starting fresh in a folder with another camera's file of that name would empty it: refused, nothing deleted.
    rig.devices.save_camera(_entry("twin", "discovered", nts, mdb));
    for(const char* there : {"Garage.nts", "Garage.db", "Garage.mdb", "Garage.thumbs"})
    {
        _write(_to / there, "another camera's");
        r_storage_op op;
        storage_reset(rig.top, *rig.sk, rig.devices, camera, _to.string(), op);
        RTF_ASSERT(op.error && !op.running);
        RTF_ASSERT(op.get_status().find("already exists") != string::npos);
        RTF_ASSERT_EQUAL(_read(_to / there), string("another camera's"));
        RTF_ASSERT_EQUAL(_files_left(_from, "Garage"), CAMERA_FILE_ENDS.size());
        fs::remove(_to / there);
    }

    // Its smaller stream would be recorded into a file of that name there: both refused too, with or without one of its
    // own to move.
    camera.sub_mode.set_value("on");
    camera.sub_status.set_value("ok");
    camera.sub_rtsp_url.set_value("rtsp://127.0.0.1:1/sub");
    RTF_ASSERT(substream_wanted(camera));
    rig.devices.save_camera(camera);
    _write(_to / "Garage_sub.nts", "another camera's");
    for(bool own_ring : {true, false})
    {
        if(!own_ring)
            fs::remove(_from / "Garage_sub.nts");
        const auto left = CAMERA_FILE_ENDS.size() - (own_ring ? 0 : 1);
        for(bool move : {true, false})
        {
            r_storage_op op;
            if(move)
                storage_move(rig.top, *rig.sk, rig.devices, camera, _to.string(), op);
            else storage_reset(rig.top, *rig.sk, rig.devices, camera, _to.string(), op);
            RTF_ASSERT(op.error && !op.running);
            RTF_ASSERT(op.get_status().find("Garage_sub.nts") != string::npos);
            RTF_ASSERT_EQUAL(_read(_to / "Garage_sub.nts"), string("another camera's"));
            RTF_ASSERT_EQUAL(_files_left(_from, "Garage"), left);
        }
    }
}

namespace
{
// A recording with a few blocks of video in it; returns when its newest picture is from.
int64_t _record(const fs::path& nts, int64_t from_ms, int frames = 40)
{
    if(!fs::exists(nts))
        r_storage::r_storage_file::allocate(nts.string(), 65536, 10);
    r_storage::r_storage_file sf(nts.string());
    r_utils::r_nullable<string> params;
    params.set_value(string("params"));
    const vector<uint8_t> frame(6000, 0x11);
    auto wc = sf.create_write_context("h264", params, r_storage::R_STORAGE_MEDIA_TYPE_VIDEO);
    for(int i = 0; i < frames; ++i)
        sf.write_frame(wc, r_storage::R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), i % 5 == 0, from_ms + i * 100, i * 100);
    return from_ms + (frames - 1) * 100;
}

int64_t _newest(const fs::path& nts)
{
    try
    {
        r_storage::r_storage_file_reader reader(nts.string());
        const auto ts = reader.last_ts();
        return ts.is_null() || reader.query_key(r_storage::R_STORAGE_MEDIA_TYPE_VIDEO, ts.value()).empty() ? 0 : ts.value();
    }
    catch(const std::exception&) {}
    return -1;
}

size_t _files_in(const fs::path& dir)
{
    return fs::exists(dir) ? (size_t)distance(fs::directory_iterator(dir), fs::directory_iterator()) : 0;
}

const int64_t AN_HOUR_AGO = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count() - 3600000;
}

// A recording can't be recorded to or played without its index. A camera without motion detection has no motion file,
// whose name the index shares, and its smaller stream's recording has an index too.
void test_r_storage_ops::test_a_move_takes_the_index()
{
    for(bool copy : {false, true})
    {
        teardown();
        setup();
        const auto newest = _record(_from / "Garage.nts", AN_HOUR_AGO), sub_newest = _record(_from / "Garage_sub.nts", AN_HOUR_AGO, 30);
        const auto blocks = recorded_blocks((_from / "Garage.nts").string()), sub_blocks = recorded_blocks((_from / "Garage_sub.nts").string());
        RTF_ASSERT(blocks > 1 && sub_blocks > 1);

        r_storage_op op;
        string saved;
        RTF_ASSERT(move_camera_files(_root.string(), _entry("garage", "assigned", (_from / "Garage.nts").string()), _to.string(), true, op,
                                     [&](const r_disco::r_camera& c) { saved = c.record_file_path.value(); },
                                     copy ? std::function<bool(const string&, const string&)>(_no_rename) : nullptr));
        RTF_ASSERT((fs::path(saved) == _to / "Garage.nts"));
        RTF_ASSERT_EQUAL(recorded_blocks((_to / "Garage.nts").string()), blocks);
        RTF_ASSERT_EQUAL(recorded_blocks((_to / "Garage_sub.nts").string()), sub_blocks);
        RTF_ASSERT_EQUAL(_newest(_to / "Garage.nts"), newest);
        RTF_ASSERT_EQUAL(_newest(_to / "Garage_sub.nts"), sub_newest);
        RTF_ASSERT_EQUAL(_files_in(_from), (size_t)0);
        // And it records on.
        RTF_ASSERT(_record(_to / "Garage.nts", AN_HOUR_AGO + 60000) == _newest(_to / "Garage.nts"));
    }
}

void test_r_storage_ops::test_a_move_that_didnt_work_is_undone()
{
    const auto newest = _record(_from / "Garage.nts", AN_HOUR_AGO);
    const auto blocks = recorded_blocks((_from / "Garage.nts").string());
    _write(_from / "Garage.thumbs", "strip");
    const auto camera = _entry("garage", "assigned", (_from / "Garage.nts").string());

    // The index arrives empty, or as one that knows of less.
    r_storage::r_storage_file::allocate((_root / "empty.nts").string(), 65536, 10);
    for(bool gone : {true, false})
    {
        auto spoil = [&](const string& src, const string&) {
            if(fs::path(src).extension() == ".thumbs")   // copied after the index
            {
                fs::resize_file(_to / "Garage.db", 0);
                if(!gone)
                    fs::copy_file(_root / "empty.db", _to / "Garage.db", fs::copy_options::overwrite_existing);
            }
            return false;
        };
        r_storage_op op;
        bool saved = false;
        string why;
        try { move_camera_files(_root.string(), camera, _to.string(), true, op, [&](const r_disco::r_camera&) { saved = true; }, spoil); }
        catch(const std::exception& e) { why = e.what(); }
        RTF_ASSERT(why.find("everything was put back") != string::npos);
        RTF_ASSERT(!saved);
        RTF_ASSERT_EQUAL(_files_in(_to), (size_t)0);
        RTF_ASSERT_EQUAL(recorded_blocks((_from / "Garage.nts").string()), blocks);
        RTF_ASSERT_EQUAL(_newest(_from / "Garage.nts"), newest);
        RTF_ASSERT_EQUAL(_read(_from / "Garage.thumbs"), string("strip"));
    }

    // One that couldn't be recorded to before can still be moved: it is no worse off.
    fs::remove(_from / "Garage.db");
    r_storage_op op;
    bool saved = false;
    RTF_ASSERT(move_camera_files(_root.string(), camera, _to.string(), true, op, [&](const r_disco::r_camera&) { saved = true; }));
    RTF_ASSERT(saved && fs::exists(_to / "Garage.nts"));
}

namespace
{
// A move of cam "garage" to _to that copies, as to another disk; `meanwhile` runs once, before the first file is copied.
// Returns why it failed, "" when it didn't.
string _move_copying(r_disco::r_devices& devices, const std::function<void()>& meanwhile)
{
    const auto camera = devices.get_camera_by_id("garage").value();
    bool ran = false;
    r_storage_op op;
    try
    {
        move_camera_files(_root.string(), camera, _to.string(), true, op, [&](const r_disco::r_camera& moved) { save_moved_camera(devices, camera, moved); },
                          [&](const string&, const string&) { if(!ran) { ran = true; meanwhile(); } return false; });
    }
    catch(const std::exception& e) { return e.what(); }
    return string();
}
}

// A move to another disk can take hours, and the camera can be changed meanwhile.
void test_r_storage_ops::test_a_move_keeps_what_was_changed_meanwhile()
{
    const auto newest = _record(_from / "Garage.nts", AN_HOUR_AGO);
    _write(_from / "Garage.mdb", "motion");
    r_disco::r_devices devices(_root.string());
    devices.start();
    auto camera = _entry("garage", "assigned", (_from / "Garage.nts").string(), (_from / "Garage.mdb").string());
    camera.friendly_name.set_value("Garage");
    devices.save_camera(camera);

    RTF_ASSERT_EQUAL(_move_copying(devices, [&]() {
        auto changed = devices.get_camera_by_id("garage").value();
        changed.friendly_name.set_value("Workshop");
        changed.rtsp_password.set_value("a new one");
        changed.ipv4.set_value("192.0.2.9");
        devices.save_camera(changed);
        devices.set_camera_stopped("garage", true, "person");
    }), string());

    const auto after = devices.get_camera_by_id("garage").value();
    RTF_ASSERT((fs::path(after.record_file_path.value()) == _to / "Garage.nts"));
    RTF_ASSERT((fs::path(after.motion_detection_file_path.value()) == _to / "Garage.mdb"));
    RTF_ASSERT_EQUAL(after.friendly_name.value(), string("Workshop"));
    RTF_ASSERT_EQUAL(after.rtsp_password.value(), string("a new one"));
    RTF_ASSERT_EQUAL(after.ipv4.value(), string("192.0.2.9"));
    RTF_ASSERT(after.stopped && after.state == "assigned");
    RTF_ASSERT_EQUAL(_newest(_to / "Garage.nts"), newest);
    RTF_ASSERT_EQUAL(_files_in(_from), (size_t)0);

    // Motion detection turned on during a move: its files are made beside the old recording, and stay the camera's.
    auto plain = devices.get_camera_by_id("garage").value();
    plain.motion_detection_file_path.clear();
    devices.save_camera(plain);
    fs::remove(_to / "Garage.mdb");
    std::swap(_from, _to);
    RTF_ASSERT_EQUAL(_move_copying(devices, [&]() {
        auto changed = devices.get_camera_by_id("garage").value();
        _write(_from / "Garage.mdb", "new motion");
        changed.motion_detection_file_path.set_value((_from / "Garage.mdb").string());
        devices.save_camera(changed);
    }), string());
    const auto last = devices.get_camera_by_id("garage").value();
    RTF_ASSERT((fs::path(last.record_file_path.value()) == _to / "Garage.nts"));
    RTF_ASSERT((fs::path(last.motion_detection_file_path.value()) == _from / "Garage.mdb"));
    RTF_ASSERT_EQUAL(_read(_from / "Garage.mdb"), string("new motion"));
    devices.stop();
}

// How many days are kept is worked out from the recording's size, which is stored with the camera: starting the recording over
// makes a file of that size, and the settings show the days it holds.
void test_r_storage_ops::test_a_move_leaves_how_much_is_kept()
{
    _record(_from / "Garage.nts", AN_HOUR_AGO);
    uint32_t block_size = 0, blocks = 0;
    RTF_ASSERT(recording_file_geometry((_from / "Garage.nts").string(), block_size, blocks));
    RTF_ASSERT(block_size > 0 && blocks > 0);
    r_disco::r_devices devices(_root.string());
    devices.start();
    auto camera = _entry("garage", "assigned", (_from / "Garage.nts").string());
    camera.record_file_block_size.set_value(block_size);
    camera.n_record_file_blocks.set_value(blocks);
    camera.do_motion_pruning.set_value(true);
    camera.min_continuous_recording_hours.set_value(72);
    devices.save_camera(camera);

    RTF_ASSERT_EQUAL(_move_copying(devices, []() {}), string());

    const auto after = devices.get_camera_by_id("garage").value();
    RTF_ASSERT((fs::path(after.record_file_path.value()) == _to / "Garage.nts"));
    RTF_ASSERT_EQUAL(after.record_file_block_size.value(), (int64_t)block_size);
    RTF_ASSERT_EQUAL(after.n_record_file_blocks.value(), (int64_t)blocks);
    RTF_ASSERT(after.do_motion_pruning.value());
    RTF_ASSERT_EQUAL(after.min_continuous_recording_hours.value(), 72);
    uint32_t size_after = 0, blocks_after = 0;
    RTF_ASSERT(recording_file_geometry((_to / "Garage.nts").string(), size_after, blocks_after));
    RTF_ASSERT_EQUAL(size_after, block_size);
    RTF_ASSERT_EQUAL(blocks_after, blocks);

    // A camera without the numbers gets none from a move either.
    auto without = after;
    without.record_file_block_size.clear();
    without.n_record_file_blocks.clear();
    devices.save_camera(without);
    std::swap(_from, _to);
    RTF_ASSERT_EQUAL(_move_copying(devices, []() {}), string());
    const auto last = devices.get_camera_by_id("garage").value();
    RTF_ASSERT((fs::path(last.record_file_path.value()) == _to / "Garage.nts"));
    RTF_ASSERT(last.record_file_block_size.is_null() && last.n_record_file_blocks.is_null());
    devices.stop();
}

void test_r_storage_ops::test_a_camera_removed_during_a_move_stays_removed()
{
    const auto newest = _record(_from / "Garage.nts", AN_HOUR_AGO);
    r_disco::r_devices devices(_root.string());
    devices.start();
    // Removed, and forgotten altogether.
    for(bool forgotten : {false, true})
    {
        devices.save_camera(_entry("garage", "assigned", (_from / "Garage.nts").string()));
        const auto why = _move_copying(devices, [&]() {
            auto c = devices.get_camera_by_id("garage").value();
            devices.unassign_camera(c);
            if(forgotten)
                devices.remove_camera(c);
        });
        RTF_ASSERT(why.find("everything was put back") != string::npos);
        RTF_ASSERT(devices.get_assigned_cameras().empty());
        RTF_ASSERT_EQUAL(devices.get_camera_by_id("garage").is_null(), forgotten);
        if(!forgotten)
            RTF_ASSERT((fs::path(devices.get_camera_by_id("garage").value().record_file_path.value()) == _from / "Garage.nts"));
        RTF_ASSERT_EQUAL(_files_in(_to), (size_t)0);
        RTF_ASSERT_EQUAL(_newest(_from / "Garage.nts"), newest);
    }
    devices.stop();
}

// The camera's entry still names the old folder when it can't be written, so the files have to be there.
void test_r_storage_ops::test_a_move_that_couldnt_be_saved_is_undone()
{
    const auto newest = _record(_from / "Garage.nts", AN_HOUR_AGO);
    r_disco::r_devices devices(_root.string());
    devices.start();
    devices.save_camera(_entry("garage", "assigned", (_from / "Garage.nts").string()));
    {
        // Another program writing to the database for longer than a save waits for it.
        unique_ptr<r_db::r_sqlite_conn> other;
        const auto why = _move_copying(devices, [&]() {
            other = make_unique<r_db::r_sqlite_conn>((_root / "db" / "cameras.db").string());
            other->exec("BEGIN IMMEDIATE;");
        });
        RTF_ASSERT(!why.empty());
        other->exec("ROLLBACK;");
    }
    RTF_ASSERT((fs::path(devices.get_camera_by_id("garage").value().record_file_path.value()) == _from / "Garage.nts"));
    RTF_ASSERT_EQUAL(_files_in(_to), (size_t)0);
    RTF_ASSERT_EQUAL(_newest(_from / "Garage.nts"), newest);

    // And the next try works.
    RTF_ASSERT_EQUAL(_move_copying(devices, []() {}), string());
    RTF_ASSERT((fs::path(devices.get_camera_by_id("garage").value().record_file_path.value()) == _to / "Garage.nts"));
    RTF_ASSERT_EQUAL(_newest(_to / "Garage.nts"), newest);
    devices.stop();
}

void test_r_storage_ops::test_deleting_a_camera_takes_the_index()
{
    _record(_from / "Garage.nts", AN_HOUR_AGO);
    ensure_substream_ring((_from / "Garage_sub.nts").string());
    _record(_from / "Garage_sub.nts", AN_HOUR_AGO);
    _write(_from / "Garage_2.db", "another's");
    const auto camera = _entry("garage", "assigned", (_from / "Garage.nts").string());
    RTF_ASSERT_EQUAL(delete_camera_files(_root.string(), {camera}, camera), string());
    RTF_ASSERT_EQUAL(_files_in(_from), (size_t)1);

    // A motion file named otherwise doesn't take the index of the recording that has its name.
    _record(_from / "Porch.nts", AN_HOUR_AGO);
    _write(_from / "Porch.mdb", "motion");
    const auto other = _entry("other", "assigned", (_from / "Other.nts").string(), (_from / "Porch.mdb").string());
    RTF_ASSERT_EQUAL(delete_camera_files(_root.string(), {other}, other), string());
    RTF_ASSERT(!fs::exists(_from / "Porch.mdb"));
    RTF_ASSERT(recorded_blocks((_from / "Porch.nts").string()) > 0);
}

// What a move by an earlier version left: the recordings in the new folder, their indexes in the old one.
void test_r_storage_ops::test_an_index_left_behind_comes_back()
{
    const auto newest = _record(_from / "Garage.nts", AN_HOUR_AGO), sub_newest = _record(_from / "Garage_sub.nts", AN_HOUR_AGO, 30);
    fs::rename(_from / "Garage.nts", _to / "Garage.nts");
    fs::rename(_from / "Garage_sub.nts", _to / "Garage_sub.nts");
    // Trying to record made an empty one.
    try { r_storage::r_storage_file opened((_to / "Garage.nts").string()); } catch(const std::exception&) {}
    RTF_ASSERT(fs::exists(_to / "Garage.db"));
    RTF_ASSERT_EQUAL(recorded_blocks((_to / "Garage.nts").string()), (int64_t)-1);

    // Of the same name and longer, but another recording's.
    const auto elsewhere = _root / "elsewhere";
    fs::create_directories(elsewhere);
    _record(elsewhere / "Garage.nts", AN_HOUR_AGO - 60000, 90);
    fs::remove(elsewhere / "Garage.nts");

    const auto garage = _entry("garage", "assigned", (_to / "Garage.nts").string());
    const auto porch = _entry("porch", "discovered", (_from / "Porch.nts").string());
    const auto yard = _entry("yard", "assigned", (elsewhere / "Yard.nts").string());

    // Where it is isn't known: nothing found, and the wrong one isn't taken.
    RTF_ASSERT_EQUAL(bring_back_indexes(_root.string(), {garage, yard}), (size_t)0);
    RTF_ASSERT(fs::exists(elsewhere / "Garage.db") && fs::exists(_from / "Garage.db"));
    RTF_ASSERT(_newest(_to / "Garage.nts") <= 0);

    RTF_ASSERT_EQUAL(bring_back_indexes(_root.string(), {garage, yard, porch}), (size_t)2);
    RTF_ASSERT_EQUAL(_files_in(_to), (size_t)4);
    RTF_ASSERT_EQUAL(_newest(_to / "Garage.nts"), newest);
    RTF_ASSERT_EQUAL(_newest(_to / "Garage_sub.nts"), sub_newest);
    RTF_ASSERT_EQUAL(_files_in(_from), (size_t)0);
    RTF_ASSERT(fs::exists(elsewhere / "Garage.db"));
    RTF_ASSERT(_record(_to / "Garage.nts", AN_HOUR_AGO + 60000) == _newest(_to / "Garage.nts"));

    RTF_ASSERT_EQUAL(bring_back_indexes(_root.string(), {garage, yard, porch}), (size_t)0);

    // Put back by hand, over the empty one, as the log says when Revere can't find it.
    const auto last = _newest(_to / "Garage.nts");
    RTF_ASSERT(recorded_blocks((_to / "Garage.nts").string()) > 0);   // closed as a writer: all of it is in the one file
    fs::rename(_to / "Garage.db", _root / "kept.db");
    try { r_storage::r_storage_file opened((_to / "Garage.nts").string()); } catch(const std::exception&) {}
    RTF_ASSERT_EQUAL(bring_back_indexes(_root.string(), {garage, yard, porch}), (size_t)0);
    fs::copy_file(_root / "kept.db", _to / "Garage.db", fs::copy_options::overwrite_existing);
    RTF_ASSERT_EQUAL(_newest(_to / "Garage.nts"), last);
}

void test_r_storage_ops::test_an_index_in_use_is_never_replaced()
{
    // Started fresh after the move: the new recording has an index of its own, if only an empty recording's.
    _record(_from / "Garage.nts", AN_HOUR_AGO);
    fs::remove(_from / "Garage.nts");
    const auto old_index = _read(_from / "Garage.db");
    r_storage::r_storage_file::allocate((_to / "Garage.nts").string(), 65536, 10);
    const auto garage = _entry("garage", "assigned", (_to / "Garage.nts").string());
    const auto porch = _entry("porch", "assigned", (_from / "Porch.nts").string());
    RTF_ASSERT_EQUAL(bring_back_indexes(_root.string(), {garage, porch}), (size_t)0);
    RTF_ASSERT_EQUAL(recorded_blocks((_to / "Garage.nts").string()), (int64_t)0);
    RTF_ASSERT(_read(_from / "Garage.db") == old_index);

    // One with its recording beside it stays there, though a copy of that recording was made without it.
    fs::remove(_from / "Garage.db");
    const auto newest = _record(_from / "Garage.nts", AN_HOUR_AGO);
    fs::remove(_to / "Garage.db");
    fs::copy_file(_from / "Garage.nts", _to / "Garage.nts", fs::copy_options::overwrite_existing);
    RTF_ASSERT_EQUAL(bring_back_indexes(_root.string(), {garage, porch}), (size_t)0);
    RTF_ASSERT_EQUAL(_newest(_from / "Garage.nts"), newest);

    // One that can't be read isn't an empty one.
    fs::remove(_from / "Garage.nts");
    _write(_to / "Garage.db", string(5000, 'x'));
    RTF_ASSERT_EQUAL(bring_back_indexes(_root.string(), {garage, porch}), (size_t)0);
    RTF_ASSERT(_read(_to / "Garage.db") == string(5000, 'x'));
}

// "Front door" keeps its smaller stream in Front_door_sub.nts, which is what a camera named "Front door sub" records to.
static r_disco::r_camera _with_smaller_stream(r_disco::r_camera c)
{
    c.sub_mode.set_value("on");
    c.sub_status.set_value("ok");
    c.sub_rtsp_url.set_value("rtsp://127.0.0.1:1/sub");
    return c;
}

void test_r_storage_ops::test_a_new_name_clashes_with_no_camera()
{
    const auto dir = _from.string();
    const auto door = _entry("door", "assigned", (_from / "Front_door.nts").string());
    const auto sub = _entry("sub", "assigned", (_from / "Front_door_sub.nts").string());

    RTF_ASSERT_EQUAL(free_recording_name(dir, "Garage", {door, sub}, "new"), string("Garage.nts"));
    // Either way round, with the smaller stream off: it may be turned on later.
    RTF_ASSERT_EQUAL(free_recording_name(dir, "Front_door_sub", {door}, "new"), string("Front_door_sub_1.nts"));
    RTF_ASSERT_EQUAL(free_recording_name(dir, "Front_door", {sub}, "new"), string("Front_door_1.nts"));
    // Not with itself, nor with a camera that records in another folder.
    RTF_ASSERT_EQUAL(free_recording_name(dir, "Front_door", {door}, "door"), string("Front_door.nts"));
    RTF_ASSERT_EQUAL(free_recording_name(_to.string(), "Front_door_sub", {door}, "new"), string("Front_door_sub.nts"));

    // Files that are there without a camera count too, also where the smaller stream would go.
    _write(_from / "Garage.nts", "x");
    _write(_from / "Garage_1_sub.nts", "x");
    RTF_ASSERT_EQUAL(free_recording_name(dir, "Garage", {}, "new"), string("Garage_2.nts"));
}

void test_r_storage_ops::test_a_smaller_stream_is_kept_out_of_other_recordings()
{
    const auto top = _root.string();
    const auto ring = (_from / "Front_door_sub.nts").string();
    const auto door = _with_smaller_stream(_entry("door", "assigned", (_from / "Front_door.nts").string()));
    auto sub = _entry("sub", "assigned", ring);
    sub.friendly_name.set_value("Front door sub");
    sub.ipv4.set_value("192.0.2.7");

    RTF_ASSERT(substream_file_check(top, {door}, door).ok);
    RTF_ASSERT(substream_file_check(top, {door}, door).note.empty());

    // An added camera's, whichever order they come in; the note says whose, and what to do.
    for(const auto& all : {vector<r_disco::r_camera>{door, sub}, vector<r_disco::r_camera>{sub, door}})
    {
        const auto answer = substream_file_check(top, all, door);
        RTF_ASSERT(!answer.ok);
        RTF_ASSERT(answer.note.find("Front_door_sub.nts, is the recording of the camera \"Front door sub\" (192.0.2.7)") != string::npos);
        RTF_ASSERT(answer.note.find("move this camera's recordings to another folder") != string::npos);
    }
    // One that was removed, with its recordings kept.
    sub.state = "discovered";
    RTF_ASSERT(substream_file_check(top, {door, sub}, door).note.find("the recording of an old entry, \"Front door sub\"") != string::npos);

    // Its entry forgotten too: a recording is told from a smaller stream's file by how it was made.
    r_storage::r_storage_file::allocate(ring, 65536, 4);
    uint32_t block_size = 0, blocks = 0;
    RTF_ASSERT(recording_file_geometry(ring, block_size, blocks));
    RTF_ASSERT_EQUAL(block_size, (uint32_t)65536);
    RTF_ASSERT_EQUAL(blocks, (uint32_t)4);
    RTF_ASSERT(!substream_file_check(top, {door}, door).ok);
    RTF_ASSERT(substream_file_check(top, {door}, door).note.find("has other recordings in it") != string::npos);
    // It isn't this camera's to delete either.
    RTF_ASSERT_EQUAL(delete_camera_files(top, {door}, door), string());
    RTF_ASSERT(fs::exists(ring));

    // Its own is, from the last time it ran.
    fs::remove(ring);
    ensure_substream_ring(ring);
    RTF_ASSERT(substream_file_check(top, {door}, door).ok);
    // One that can't be read isn't taken for someone's recording.
    fs::remove(ring);
    _write(ring, "x");
    RTF_ASSERT(!recording_file_geometry(ring, block_size, blocks));
    RTF_ASSERT(substream_file_check(top, {door}, door).ok);

    // A list without the camera wasn't read: not now, and nothing to say.
    RTF_ASSERT(!substream_file_check(top, {}, door).ok);
    RTF_ASSERT(substream_file_check(top, {}, door).note.empty());
}

void test_r_storage_ops::test_whether_it_may_record_is_asked_now_and_then()
{
    r_substream_file_guard guard;
    int asked = 0;
    substream_file_answer answer {false, "it is another camera's"};
    auto ask = [&]() { ++asked; return answer; };
    RTF_ASSERT(guard.note("door").empty());
    RTF_ASSERT(!guard.may_record("door", "a", 1000, ask));
    RTF_ASSERT_EQUAL(guard.note("door"), answer.note);
    RTF_ASSERT(guard.note("other").empty());
    // Not again on the next pass, though the answer would be another now.
    answer = {true, string()};
    RTF_ASSERT(!guard.may_record("door", "a", 1000 + SUBSTREAM_RESTART_BACKOFF_MS - 1, ask));
    RTF_ASSERT_EQUAL(asked, 1);
    RTF_ASSERT(guard.may_record("door", "a", 1000 + SUBSTREAM_RESTART_BACKOFF_MS, ask));
    RTF_ASSERT(guard.note("door").empty());
    RTF_ASSERT_EQUAL(asked, 2);
    // At once for another file: the camera was moved.
    answer = {false, "again"};
    RTF_ASSERT(!guard.may_record("door", "b", 1001 + SUBSTREAM_RESTART_BACKOFF_MS, ask));
    RTF_ASSERT_EQUAL(guard.note("door"), string("again"));
    guard.forget("door");
    RTF_ASSERT(guard.note("door").empty());
}

void test_r_storage_ops::test_a_file_in_use_is_not_taken_by_another_camera()
{
    ops_rig rig(_root.string());
    const auto nts = (_from / "Garage.nts").string(), ring = (_from / "Garage_sub.nts").string();
    r_storage::r_storage_file::allocate(nts, 65536, 4);
    r_storage::r_storage_file::allocate(ring, 65536, 4);
    auto garage = _with_smaller_stream(_entry("garage", "assigned", nts));
    auto porch = _entry("porch", "assigned", (_from / "Porch.nts").string());
    rig.devices.save_camera(garage);
    rig.devices.save_camera(porch);

    // Repair, with a file another camera records to, or keeps its smaller stream in; also spelled otherwise.
    auto refused = [&](const string& path, const string& why) {
        r_storage_op op;
        storage_locate(rig.top, *rig.sk, rig.devices, porch, path, op);
        return op.error && !op.running && op.get_status() == "Error: The camera \"garage name\" " + why + " that file. Choose this camera's own." &&
               rig.devices.get_camera_by_id("porch").value().record_file_path.value() == (_from / "Porch.nts").string();
    };
    RTF_ASSERT(refused(nts, "records to"));
    RTF_ASSERT(refused((_from / ".." / _from.filename() / "Garage.nts").string(), "records to"));
    RTF_ASSERT(refused(ring, "keeps its smaller stream in"));

    // Set up on such a file ("Existing recording file").
    auto taken = [&](const string& path) {
        auto c = _entry("new", "discovered", path);
        try { rig.devices.assign_camera(c); }
        catch(const r_utils::r_invalid_argument_exception&) { return true; }
        return false;
    };
    RTF_ASSERT(taken(nts));
    RTF_ASSERT(taken(ring));
    // With the smaller stream off, that file is nobody's.
    garage.sub_mode.set_value("off");
    rig.devices.save_camera(garage);
    RTF_ASSERT(!taken(ring));
}

void test_r_storage_ops::test_another_cameras_video_is_not_played_as_the_smaller_stream()
{
    ops_rig rig(_root.string());
    const auto nts = (_from / "Front_door.nts").string(), ring = (_from / "Front_door_sub.nts").string();
    const auto door = _with_smaller_stream(_entry("door", "assigned", nts));
    rig.devices.save_camera(door);
    auto played = [&]() {
        try { query_get_video(rig.top, rig.devices, "door", std::chrono::system_clock::now() - std::chrono::minutes(1), std::chrono::system_clock::now(), true); }
        catch(const r_utils::r_not_found_exception&) { return false; }
        catch(const std::exception&) { return true; }   // opened: there is no video in it
        return true;
    };
    RTF_ASSERT(!played());
    ensure_substream_ring(ring);
    RTF_ASSERT(played());
    fs::remove(ring);
    fs::remove(_from / "Front_door_sub.db");
    r_storage::r_storage_file::allocate(ring, 65536, 4);
    rig.devices.save_camera(_entry("sub", "assigned", ring));
    RTF_ASSERT(!played());
}
