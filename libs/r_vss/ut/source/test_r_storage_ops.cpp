#include "test_r_storage_ops.h"
#include "r_vss/r_storage_ops.h"
#include "r_vss/r_substream_recorder.h"
#include "r_storage/r_thumb_storage_file.h"
#include "r_storage/r_storage_file.h"
#include "r_disco/r_agent.h"
#include "r_disco/r_devices.h"
#include "r_vss/r_query.h"
#include "r_vss/r_stream_keeper.h"
#include "r_disco/r_camera.h"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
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

static const vector<string> CAMERA_FILE_ENDS = {".nts", "_sub.nts", ".thumbs", ".thumbs.db", ".pics", ".mdb", ".db", ".mdnts", ".mdnts.db"};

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
    RTF_ASSERT_EQUAL(_files_left(_from, "Front_door"), (size_t)1);
    RTF_ASSERT(fs::exists(sub_nts));

    // Removing the other while the first records its smaller stream to it: kept. Without that stream it's only its own.
    door.sub_mode.set_value("on");
    door.sub_status.set_value("ok");
    door.sub_rtsp_url.set_value("rtsp://127.0.0.1:1/sub");
    RTF_ASSERT(substream_wanted(door));
    RTF_ASSERT(!delete_camera_files(_root.string(), {door, named_sub}, named_sub).empty());
    RTF_ASSERT(fs::exists(sub_nts));
    door.sub_mode.set_value("off");
    RTF_ASSERT(!substream_wanted(door));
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
        sk = make_unique<r_stream_keeper>(devices, agent, top, RTF_NEXT_PORT());   // never bound: the keeper isn't started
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
    for(const char* there : {"Garage.nts", "Garage.mdb", "Garage.thumbs"})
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
