#include "test_r_storage_ops.h"
#include "r_vss/r_storage_ops.h"
#include "r_vss/r_substream_recorder.h"
#include "r_disco/r_record_file.h"
#include "r_storage/r_thumb_storage_file.h"
#include "r_storage/r_storage_file.h"
#include "r_storage/r_md_storage_file.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_disco/r_agent.h"
#include "r_disco/r_devices.h"
#include "r_db/r_sqlite_conn.h"
#include "r_vss/r_query.h"
#include "r_vss/r_stream_keeper.h"
#include "r_vss/r_teardown_queue.h"
#include "r_disco/r_camera.h"
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#ifdef IS_LINUX
#include <csignal>
#include <sys/resource.h>
#endif
#ifndef IS_WINDOWS
#include <sys/stat.h>
#endif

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

void test_r_storage_ops::test_cancel_as_a_copy_ends()
{
    // A cancel is looked for after each chunk, and then the copy is written out to the disk, which can take long. One that
    // came after the last look left the whole copy there, and the next move was refused because of it. An empty file has no
    // chunk to look after.
    auto moves = _camera_files();
    std::ofstream((_from / "cam.mdb").string(), std::ios::binary | std::ios::trunc).close();
    r_storage_op op;
    bool committed = false;
    string why;
    auto cancel_at_the_second = [&](const string& src, const string&) { op.cancel_requested = src == moves[1].first; return false; };
    try { move_storage_files(moves, op, [&]() { committed = true; }, cancel_at_the_second); }
    catch(const std::exception& e) { why = e.what(); }
    RTF_ASSERT(why.find("Cancelled") != string::npos);
    RTF_ASSERT(!committed);
    RTF_ASSERT(fs::exists(_from / "cam.nts") && fs::exists(_from / "cam.mdb"));
    RTF_ASSERT(!fs::exists(_to / "cam.nts") && !fs::exists(_to / "cam.mdb"));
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

// Copies the camera's files with a recording that can't be read whole in the place of cam.nts, and says whether the
// move was refused with nothing saved, no original gone and no copy left.
static bool _refused_and_put_back(const string& unreadable)
{
    auto moves = _camera_files();
    fs::remove(_from / "cam.nts");
    fs::create_symlink(unreadable, _from / "cam.nts");
    std::swap(moves[0], moves[1]);   // the motion file is copied before it
    r_storage_op op;
    bool committed = false;
    bool threw = false;
    try { move_storage_files(moves, op, [&]() { committed = true; }, _no_rename); }
    catch(const std::exception& e) { threw = string(e.what()).find("could read only part of") != string::npos; }
    return threw && !committed && fs::is_symlink(_from / "cam.nts") && _read(_from / "cam.mdb") == "motion" &&
           !fs::exists(_to / "cam.nts") && !fs::exists(_to / "cam.mdb");
}

// A disk that has begun to fail: a read returns an error, and what was copied up to there must not be taken for the
// recording. Here it's the first read, of a file whose length says nothing; the next test has the length.
void test_r_storage_ops::test_a_read_error_is_not_the_end_of_the_file()
{
    // Reading its first byte is a read error (EIO) for everybody: nothing is mapped there.
    if(!fs::exists("/proc/self/mem"))
        RTF_SKIP("needs a file whose reads fail, which only Linux has");
    RTF_ASSERT(_refused_and_put_back("/proc/self/mem"));
}

// The same where the read only comes back short, with no error to see (Windows).
void test_r_storage_ops::test_a_short_copy_is_not_a_copy()
{
    // Said to be 4096 bytes long, and at its end after a few.
    std::error_code ec;
    const string shorter = "/sys/class/net/lo/mtu";
    if(!fs::exists(shorter, ec) || fs::file_size(shorter, ec) <= _read(shorter).size())
        RTF_SKIP("needs a file that ends before its size, which only Linux has");
    RTF_ASSERT(_refused_and_put_back(shorter));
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

// How many stretches the recording has, -1 when it can't be recorded to.
int64_t _recorded(const string& nts)
{
    const auto all = recorded_stretches(nts);
    return all.is_null() ? -1 : (int64_t)all.value().size();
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
        const auto blocks = _recorded((_from / "Garage.nts").string()), sub_blocks = _recorded((_from / "Garage_sub.nts").string());
        RTF_ASSERT(blocks > 0 && sub_blocks > 0);

        r_storage_op op;
        string saved;
        RTF_ASSERT(move_camera_files(_root.string(), _entry("garage", "assigned", (_from / "Garage.nts").string()), _to.string(), true, op,
                                     [&](const r_disco::r_camera& c) { saved = c.record_file_path.value(); },
                                     copy ? std::function<bool(const string&, const string&)>(_no_rename) : nullptr));
        RTF_ASSERT((fs::path(saved) == _to / "Garage.nts"));
        RTF_ASSERT_EQUAL(_recorded((_to / "Garage.nts").string()), blocks);
        RTF_ASSERT_EQUAL(_recorded((_to / "Garage_sub.nts").string()), sub_blocks);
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
    const auto blocks = _recorded((_from / "Garage.nts").string());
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
        RTF_ASSERT_EQUAL(_recorded((_from / "Garage.nts").string()), blocks);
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
    RTF_ASSERT(_recorded((_from / "Porch.nts").string()) > 0);
}

// Apps and plugins ask for recordings while Revere starts. SQLite's shared memory of the index has to stay as it is for them:
// emptied or deleted under a reader, it ends the whole program (SIGBUS), or the newest recording is lost from the index.
void test_r_storage_ops::test_the_start_leaves_an_index_in_use_alone()
{
#ifndef IS_WINDOWS
    _record(_from / "Garage.nts", AN_HOUR_AGO);
    const auto garage = _entry("garage", "assigned", (_from / "Garage.nts").string());
    r_storage::r_storage_file in_use((_from / "Garage.nts").string());
    const auto shm = _from / "Garage.db-shm";
    struct stat before {}, after {};
    RTF_ASSERT(::stat(shm.c_str(), &before) == 0 && before.st_size >= 32768);
    // A mark near the end of the shared memory, where so small an index has nothing: gone when the file is emptied.
    { std::fstream f(shm, std::ios::in | std::ios::out | std::ios::binary); f.seekp(32760); f.write("in use!", 7); }

    RTF_ASSERT_EQUAL(bring_back_indexes(_root.string(), {garage}), (size_t)0);
    RTF_ASSERT(::stat(shm.c_str(), &after) == 0);
    RTF_ASSERT(after.st_ino == before.st_ino && _read(shm).substr(32760, 7) == "in use!");
#endif
}

// The same for a move, which looks at the index before and after: somebody may be playing the recording.
void test_r_storage_ops::test_a_moves_check_leaves_an_index_in_use_alone()
{
#ifndef IS_WINDOWS
    _record(_from / "Garage.nts", AN_HOUR_AGO);
    r_storage::r_storage_file in_use((_from / "Garage.nts").string());
    struct stat before {}, after {};
    RTF_ASSERT(::stat((_from / "Garage.db-shm").c_str(), &before) == 0);
    RTF_ASSERT_EQUAL(_recorded((_from / "Garage.nts").string()), (int64_t)1);
    RTF_ASSERT(::stat((_from / "Garage.db-shm").c_str(), &after) == 0);
    RTF_ASSERT(after.st_ino == before.st_ino && after.st_size >= 32768);
#endif
}

// Somebody reading during a move leaves SQLite's sidecars in the old folder. They go with the move, and where an earlier
// version left them they neither stop a move back nor count as part of the index that arrives.
void test_r_storage_ops::test_a_moves_leftovers_go()
{
    const auto newest = _record(_from / "Garage.nts", AN_HOUR_AGO);
    const auto garage = _entry("garage", "assigned", (_from / "Garage.nts").string());
    _write(_to / "Garage.db-wal", string(5000, 'x'));
    _write(_to / "Garage.db-shm", string(32768, 'x'));
    _write(_to / "Other.db-wal", "another's");
    r_storage_op op;
    string saved;
    RTF_ASSERT(move_camera_files(_root.string(), garage, _to.string(), false, op, [&](const r_disco::r_camera& c) {
        saved = c.record_file_path.value();
        _write(_from / "Garage.db-wal", "");
        _write(_from / "Garage.db-shm", string(32768, 'x'));
    }, [](const string&, const string&) { return false; }));
    RTF_ASSERT_EQUAL(saved, (_to / "Garage.nts").string());
    RTF_ASSERT_EQUAL(_files_in(_from), (size_t)0);
    RTF_ASSERT_EQUAL(_newest(_to / "Garage.nts"), newest);
    RTF_ASSERT_EQUAL(_read(_to / "Other.db-wal"), string("another's"));
}

// On the same disk the recording is renamed, but its index is a new file: somebody who still has the old one open shares
// nothing with it. When the camera can't be saved, the old one is there, untouched.
void test_r_storage_ops::test_a_move_on_the_same_disk_copies_the_index()
{
    const auto newest = _record(_from / "Garage.nts", AN_HOUR_AGO);
    const auto garage = _entry("garage", "assigned", (_from / "Garage.nts").string());
    fs::create_hard_link(_from / "Garage.db", _root / "index");   // tells which file it is
    fs::create_hard_link(_from / "Garage.nts", _root / "video");
    _write(_from / "Garage.thumbs", "strip");
    r_storage_op failing;
    RTF_ASSERT_THROWS(move_camera_files(_root.string(), garage, _to.string(), false, failing, [](const r_disco::r_camera&) {
        throw std::runtime_error("database is locked"); }), std::exception);
    RTF_ASSERT(fs::equivalent(_from / "Garage.db", _root / "index"));
    RTF_ASSERT_EQUAL(_files_in(_to), (size_t)0);
    r_storage_op op;
    bool all_there = false;
    RTF_ASSERT(move_camera_files(_root.string(), garage, _to.string(), false, op, [](const r_disco::r_camera&) {},
                                 [&](const string& src, const string& dst) {
                                     // The video's turn is last, and until then its index is in both folders.
                                     if(fs::path(src).extension() == ".nts")
                                         all_there = fs::exists(_from / "Garage.db") && fs::exists(_to / "Garage.db") && fs::exists(_to / "Garage.thumbs");
                                     fs::rename(src, dst);
                                     return true;
                                 }));
    RTF_ASSERT(all_there);
    RTF_ASSERT(!fs::equivalent(_to / "Garage.db", _root / "index"));
    RTF_ASSERT(fs::equivalent(_to / "Garage.nts", _root / "video"));
    RTF_ASSERT_EQUAL(_files_in(_from), (size_t)0);
    RTF_ASSERT_EQUAL(_newest(_to / "Garage.nts"), newest);
}

// An index that arrives without the newest recording, though it can be recorded to, isn't the one that left.
void test_r_storage_ops::test_a_move_that_loses_a_recording_is_put_back()
{
    _record(_from / "Garage.nts", AN_HOUR_AGO);
    fs::copy_file(_from / "Garage.db", _root / "older.db");
    const auto newest = _record(_from / "Garage.nts", AN_HOUR_AGO + 60000);
    RTF_ASSERT_EQUAL(_recorded((_from / "Garage.nts").string()), (int64_t)2);
    const auto garage = _entry("garage", "assigned", (_from / "Garage.nts").string());
    _write(_from / "Garage.thumbs", "strip");
    r_storage_op op;
    bool saved = false;
    string why;
    try
    {
        move_camera_files(_root.string(), garage, _to.string(), false, op, [&](const r_disco::r_camera&) { saved = true; },
                          [&](const string& src, const string&) {
                              if(fs::path(src).extension() == ".thumbs")   // copied after the index
                                  fs::copy_file(_root / "older.db", _to / "Garage.db", fs::copy_options::overwrite_existing);
                              return false;
                          });
    }
    catch(const std::exception& e) { why = e.what(); }
    RTF_ASSERT(why.find("everything was put back") != string::npos);
    RTF_ASSERT(!saved);
    RTF_ASSERT_EQUAL(_files_in(_to), (size_t)0);
    RTF_ASSERT_EQUAL(_newest(_from / "Garage.nts"), newest);
}

// An index whose tables are still in its -wal, as a crash leaves one that was just made, isn't an empty one.
void test_r_storage_ops::test_an_index_still_in_its_wal_is_not_replaced()
{
    _record(_from / "Garage.nts", AN_HOUR_AGO);
    fs::rename(_from / "Garage.nts", _to / "Garage.nts");   // its index stays behind, and would be brought back
    _write(_to / "Garage.db", string(4096, '\0'));
    _write(_to / "Garage.db-wal", "tables");
    const auto garage = _entry("garage", "assigned", (_to / "Garage.nts").string());
    const auto porch = _entry("porch", "discovered", (_from / "Porch.nts").string());
    RTF_ASSERT_EQUAL(bring_back_indexes(_root.string(), {garage, porch}), (size_t)0);
    RTF_ASSERT_EQUAL(_read(_to / "Garage.db-wal"), string("tables"));
    RTF_ASSERT(fs::exists(_from / "Garage.db"));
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
    RTF_ASSERT_EQUAL(_recorded((_to / "Garage.nts").string()), (int64_t)-1);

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
    RTF_ASSERT(_recorded((_to / "Garage.nts").string()) > 0);   // closed as a writer: all of it is in the one file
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
    RTF_ASSERT_EQUAL(_recorded((_to / "Garage.nts").string()), (int64_t)0);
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

    // Its index alone, the recording gone: not replaced, and the note names it.
    fs::remove(ring);
    RTF_ASSERT(!substream_file_check(top, {door}, door).ok);
    RTF_ASSERT(substream_file_check(top, {door}, door).note.find("another recording's Front_door_sub.db") != string::npos);
    RTF_ASSERT_THROWS(ensure_substream_ring(ring), std::exception);
    RTF_ASSERT(!fs::exists(ring) && fs::exists(_from / "Front_door_sub.db"));

    // Its own is, from the last time it ran. Deleted without its index, it is made again.
    fs::remove(_from / "Front_door_sub.db");
    ensure_substream_ring(ring);
    RTF_ASSERT(substream_file_check(top, {door}, door).ok);
    fs::remove(ring);
#ifndef IS_WINDOWS
    // Not where it can't be made, as when it is a link to a disk that isn't there: its index stays for when that is back.
    fs::create_symlink(_root / "gone" / "ring.nts", ring);
    RTF_ASSERT_THROWS(ensure_substream_ring(ring), std::exception);
    RTF_ASSERT(fs::is_symlink(ring) && fs::exists(_from / "Front_door_sub.db"));
    fs::remove(ring);
#endif
    RTF_ASSERT(substream_file_check(top, {door}, door).ok);
    ensure_substream_ring(ring);
    RTF_ASSERT(fs::exists(ring) && _recorded(ring) == 0);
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
    RTF_ASSERT(refused((_from / "Garage.old").string(), "records to"));   // recorded to as Garage.nts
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

static size_t _count_in(const fs::path& dir)
{
    return (size_t)std::distance(fs::directory_iterator(dir), fs::directory_iterator());
}

static string _why_not_made(const fs::path& nts, const fs::path& mdb, int64_t blocks = 4)
{
    try { create_camera_files(nts.string(), 1024 * 1024, blocks, 1.0, mdb.string()); }
    catch(const std::exception& e) { return e.what(); }
    return string();
}

// Adding a camera makes its files together. One that can't be made is told to the person, and leaves nothing behind.
void test_r_storage_ops::test_a_new_cameras_files_are_all_made_or_none()
{
    create_camera_files((_to / "cam.nts").string(), 1024 * 1024, 4, 1.0, (_to / "cam.mdb").string());
    for(const auto& made : {_to / "cam.nts", _to / "cam.db", _to / "cam.mdb", _to / "cam.mdnts"})
        RTF_ASSERT(fs::exists(made));
    for(const auto& picture : {r_storage::thumb_file_path((_to / "cam.nts").string()), r_storage::event_pictures_file_path((_to / "cam.nts").string())})
        RTF_ASSERT(fs::exists(picture));

    // The motion files can't be made, once the recording is: their folder isn't there.
    auto why = _why_not_made(_from / "cam.nts", _from / "gone" / "cam.mdb");
    RTF_ASSERT(why.find("couldn't make this camera's motion files in " + (_from / "gone").string()) != string::npos);
    RTF_ASSERT_EQUAL(_count_in(_from), (size_t)0);

    // Nor can the recording.
    why = _why_not_made(_from / "gone" / "cam.nts", _from / "cam.mdb");
    RTF_ASSERT(why.find("couldn't make this camera's recording file") != string::npos && why.find((_from / "gone").string()) != string::npos);
    RTF_ASSERT_EQUAL(_count_in(_from), (size_t)0);
}

// A file that was there before is another camera's, or was: a new camera doesn't get its name, and doesn't touch it.
void test_r_storage_ops::test_a_new_camera_leaves_what_is_there()
{
    for(const char* end : {".nts", ".db", ".db-wal", "_sub.nts", "_sub.db", ".thumbs", ".thumbs.db", ".pics", ".pics.db", ".best", ".mdb", ".mdnts", ".mdnts.db"})
    {
        teardown();
        setup();
        const auto there = _from / (string("Garage") + end);
        _write(there, "before");
        const auto why = _why_not_made(_from / "Garage.nts", _from / "Garage.mdb");
        RTF_ASSERT(why.find(there.filename().string() + " in ") != string::npos && why.find("already. Choose another name.") != string::npos);
        RTF_ASSERT_EQUAL(_read(there), string("before"));
        RTF_ASSERT_EQUAL(_count_in(_from), (size_t)1);
        // The name that is suggested isn't that one.
        RTF_ASSERT_EQUAL(free_recording_name(_from.string(), "Garage", {}, "new"), string("Garage_1.nts"));
    }

    // In a folder with ".nts" in its name the indexes would be files beside the folder.
    fs::create_directories(_root / "cams.nts");
    _write(_root / "cams.db", "before");
    RTF_ASSERT(_why_not_made(_root / "cams.nts" / "Garage.nts", _root / "cams.nts" / "Garage.mdb").find("in its name doesn't work") != string::npos);
    RTF_ASSERT_THROWS(create_motion_files((_root / "cams.nts" / "Garage.mdb").string()), std::exception);
    RTF_ASSERT_THROWS(r_storage::r_md_storage_file::allocate((_root / "cams.nts" / "Garage.mdb").string(), 65536, 4), std::exception);
    RTF_ASSERT_EQUAL(_read(_root / "cams.db"), string("before"));
    RTF_ASSERT_EQUAL(_count_in(_root / "cams.nts"), (size_t)0);

    // A name that doesn't end in .nts names another file.
    fs::create_directories(_root / "ann" / ".local" / "video");
    RTF_ASSERT(!_why_not_made(_root / "ann" / ".local" / "video" / "Front", _root / "ann" / ".local" / "video" / "Front.mdb").empty());
    RTF_ASSERT(!fs::exists(_root / "ann" / ".nts") && fs::is_empty(_root / "ann" / ".local" / "video"));
}

// Turning motion detection on, for a camera that has some of its files.
void test_r_storage_ops::test_motion_files_that_are_there_stay()
{
    const auto mdb = (_from / "cam.mdb").string();
    _write(_from / "cam.mdnts", "old analytics");
    _write(_from / "cam.mdnts.db", "old index");
    create_motion_files(mdb);
    RTF_ASSERT(fs::file_size(mdb) > 28000000);
    RTF_ASSERT(_read(_from / "cam.mdnts") == "old analytics" && _read(_from / "cam.mdnts.db") == "old index");

    // The index alone: its analytics may be somewhere, so it isn't replaced, and the person is told which file it is.
    fs::remove(mdb);
    fs::remove(_from / "cam.mdnts");
    string why;
    try { create_motion_files(mdb); }
    catch(const std::exception& e) { why = e.what(); }
    RTF_ASSERT(why.find("there is cam.mdnts.db, but not") != string::npos);
    RTF_ASSERT_EQUAL(_read(_from / "cam.mdnts.db"), string("old index"));
    RTF_ASSERT_EQUAL(_count_in(_from), (size_t)1);

    // The storage code asks for itself too.
    RTF_ASSERT_THROWS(r_storage::r_md_storage_file::allocate(mdb, 65536, 4), std::exception);
    fs::rename(_from / "cam.mdnts.db", _from / "cam.mdnts");
    RTF_ASSERT_THROWS(r_storage::r_md_storage_file::allocate(mdb, 65536, 4), std::exception);
    RTF_ASSERT_EQUAL(_read(_from / "cam.mdnts"), string("old index"));
}

// A disk too full for the motion file: said as an error. It used to go on and write to the part that isn't there, which
// ends the whole recorder. The same for the recording.
void test_r_storage_ops::test_files_a_disk_cant_hold()
{
#ifdef IS_LINUX
    // A limit on how large this program's files may get stands for the full disk: the file can't be made that long.
    auto old_handler = signal(SIGXFSZ, SIG_IGN);
    struct rlimit old_limit {};
    RTF_ASSERT(getrlimit(RLIMIT_FSIZE, &old_limit) == 0);
    auto at_most = [&](rlim_t mb) { auto l = old_limit; l.rlim_cur = mb * 1024 * 1024; return setrlimit(RLIMIT_FSIZE, &l) == 0; };

    // Analytics that were there before without the motion ring stay.
    _write(_from / "cam.mdnts", "old analytics");
    const bool small = at_most(8);
    bool threw = false;
    try { create_motion_files((_from / "cam.mdb").string()); }
    catch(const std::exception&) { threw = true; }
    const auto left = _read(_from / "cam.mdnts");
    const auto files = _count_in(_from);

    // The recording fits, the motion files (28.5 MB is the largest) don't.
    const auto why_motion = _why_not_made(_to / "cam.nts", _to / "cam.mdb", 4);
    const auto files_motion = _count_in(_to);
    // The other way round.
    const bool larger = at_most(40);
    const auto why = _why_not_made(_to / "cam.nts", _to / "cam.mdb", 64);
    const auto files_to = _count_in(_to);
    setrlimit(RLIMIT_FSIZE, &old_limit);
    signal(SIGXFSZ, old_handler);

    RTF_ASSERT(small && larger);
    RTF_ASSERT(threw);
    RTF_ASSERT_EQUAL(left, string("old analytics"));
    RTF_ASSERT_EQUAL(files, (size_t)1);
    RTF_ASSERT(why_motion.find("couldn't make this camera's motion files") != string::npos);
    RTF_ASSERT_EQUAL(files_motion, (size_t)0);
    RTF_ASSERT(why.find("couldn't make this camera's recording file") != string::npos);
    RTF_ASSERT_EQUAL(files_to, (size_t)0);
#else
    RTF_SKIP("needs a limit on the size of files, set on Linux");
#endif
}

// The recording is kept in a file ending in .nts whatever a person types, so that is the name to ask about: "Garage" passed
// every check beside a camera that records to Garage.nts, and making it emptied that camera's recording.
void test_r_storage_ops::test_a_typed_name_never_empties_a_recording()
{
    RTF_ASSERT_EQUAL(typed_recording_name("Garage.nts"), string("Garage.nts"));
    RTF_ASSERT_EQUAL(typed_recording_name("Garage"), string("Garage.nts"));
    RTF_ASSERT_EQUAL(typed_recording_name("Garage.NTS"), string("Garage.nts"));
    RTF_ASSERT_EQUAL(typed_recording_name("Garage.mp4"), string("Garage.mp4.nts"));
    RTF_ASSERT_EQUAL(typed_recording_name("Cam 1.5"), string("Cam 1.5.nts"));
    for(const char* no : {"a/b", "..\\b", "C:b", "a:b", "what?", "a*", "a\"b", "<a>", "a|b", "a\nb", "Garage.nts2", "Garage.nts.nts"})
        RTF_ASSERT_THROWS(typed_recording_name(no), std::exception);

    const auto newest = _record(_from / "Garage.nts", AN_HOUR_AGO);
    RTF_ASSERT(_why_not_made(_from / "Garage.nts", _from / "Garage.mdb").find("already") != string::npos);
    for(const char* name : {"Garage", "Garage.mp4"})   // by a caller that didn't ask typed_recording_name
        RTF_ASSERT(!_why_not_made(_from / name, _from / "Garage.mdb").empty());
    RTF_ASSERT_EQUAL(_newest(_from / "Garage.nts"), newest);
    RTF_ASSERT(!fs::exists(_from / "Garage.mdb") && !fs::exists(_from / "Garage.mdnts"));

    // Nor one that is another file of a camera's, whose index would be that file's: "Gate.pics.nts" has its at "Gate.pics.db",
    // and so have the pictures of a camera "Gate", also when they are only made later. In any case of the letters.
    for(const string end : {".db", ".thumbs", ".thumbs.db", ".thumbs.new", ".pics", ".pics.db", ".best", ".best.db", ".mdb", ".mdnts", ".mdnts.db", ".PICS", ".Best", ".MDNTS"})
    {
        string why;
        try { typed_recording_name("Gate" + end); }
        catch(const std::exception& e) { why = e.what(); }
        RTF_ASSERT(why.find("can't end in " + end + ", because Revere uses that ending") != string::npos);
        RTF_ASSERT(_why_not_made(_to / ("Gate" + end + ".nts"), _to / ("Gate" + end + ".mdb")).find("uses that ending") != string::npos);
        const auto name = free_recording_name(_to.string(), "Gate" + end, {}, "new");
        RTF_ASSERT_EQUAL(typed_recording_name(name), name);
        RTF_ASSERT(name.find("Gate_") == 0);
    }
    RTF_ASSERT(fs::is_empty(_to));

    // A name suggested from a camera's is one that can be typed.
    for(const char* camera : {"Front/Back", "10:30 cam", "a.nts.b", "Hall.NTSC", ""})
    {
        const auto name = free_recording_name(_from.string(), camera, {}, "new");
        RTF_ASSERT_EQUAL(typed_recording_name(name), name);
    }
}

// Cameras were added with such names, and their recordings are where they are. In a folder like ~/.local the last dot is the
// folder's, so "Front" in it is kept in "~/.nts".
void test_r_storage_ops::test_a_camera_with_an_odd_name_goes_on()
{
    ops_rig rig(_root.string());
    const auto dir = _root / "ann" / ".local" / "video";
    fs::create_directories(dir);
    const auto path = (dir / "Front").string();
    const auto really = _root / "ann" / ".nts";
    auto front = _with_smaller_stream(_entry("front", "assigned", path));
    front.n_record_file_blocks.set_value(10);
    front.record_file_block_size.set_value(65536);
    rig.devices.save_camera(front);
    auto newest = _record(path, AN_HOUR_AGO);
    RTF_ASSERT(fs::exists(really));
    RTF_ASSERT_EQUAL(_newest(path), newest);

    // Its smaller stream would be kept in the same file, and was, emptying it each time it started.
    auto answer = substream_file_check(rig.top, {front}, front);
    RTF_ASSERT(!answer.ok && answer.note.find("both would be kept in one file") != string::npos && answer.note.find("Start fresh") == string::npos);
    ensure_substream_ring(substream_ring_path(path));
    RTF_ASSERT_EQUAL(_newest(path), newest);

    // Where that has happened the file is as small as a smaller stream's, which is still its recording. The person is told how
    // it gets its size back and what that costs, but not where it isn't smaller than set, or can't be started fresh.
    {
        const auto was = _root / "ben" / ".local" / "video";
        fs::create_directories(was);
        auto ben = _with_smaller_stream(_entry("ben", "assigned", (was / "Yard").string()));
        ensure_substream_ring(substream_ring_path((was / "Yard").string()));
        ben.record_file_block_size.set_value((int64_t)SUBSTREAM_RING_BLOCK_SIZE);
        ben.n_record_file_blocks.set_value(1000);
        answer = substream_file_check(rig.top, {ben}, ben);
        RTF_ASSERT(!answer.ok && answer.note.find("choose Start fresh. That deletes what this camera has recorded so far.") != string::npos);
        const auto twin = _entry("twin", "assigned", (was / "Gate").string());
        RTF_ASSERT(substream_file_check(rig.top, {ben, twin}, ben).note.find("Start fresh") == string::npos);
        ben.n_record_file_blocks.set_value((int64_t)SUBSTREAM_RING_BLOCKS);
        answer = substream_file_check(rig.top, {ben}, ben);
        RTF_ASSERT(!answer.ok && answer.note.find("Start fresh") == string::npos);
    }

    // A move would leave the recording behind: refused before the camera is even stopped.
    {
        r_storage_op op;
        storage_move(rig.top, *rig.sk, rig.devices, front, _to.string(), op);
        RTF_ASSERT(op.error && op.get_status().find("recording goes on as before") != string::npos);
        RTF_ASSERT_EQUAL(_newest(path), newest);
        RTF_ASSERT(fs::is_empty(_to));
    }

    // A new camera gets neither its recording nor its name.
    RTF_ASSERT_EQUAL(free_recording_name(dir.string(), "Front", {front}, "new"), string("Front_1.nts"));
    RTF_ASSERT(r_disco::record_file_owner({front}, (dir / "Front.nts").string(), "new") != nullptr);

    // Start fresh and a new retention empty its own recording, as a person asked, by the same path.
    RTF_ASSERT_THROWS(r_storage::r_storage_file::allocate(path, 65536, 12), std::exception);
    RTF_ASSERT_EQUAL(_newest(path), newest);
    r_storage::r_storage_file::allocate(path, 65536, 12, true);
    uint32_t block_size = 0, blocks = 0;
    RTF_ASSERT(recording_file_geometry(really.string(), block_size, blocks) && blocks == 12);
    RTF_ASSERT_EQUAL(_newest(path), (int64_t)0);

    // Starting fresh in a folder where its file would really be another camera's: refused before anything is deleted.
    fs::create_directories(_root / "new.disk");
    const auto there = _record(_root / "new.nts", AN_HOUR_AGO);
    newest = _record(really, AN_HOUR_AGO);
    {
        r_storage_op op;
        storage_reset(rig.top, *rig.sk, rig.devices, front, (_root / "new.disk").string(), op);
        RTF_ASSERT(op.error && op.get_status().find("already exists") != string::npos);
        RTF_ASSERT_EQUAL(_newest(_root / "new.nts"), there);
        RTF_ASSERT_EQUAL(_newest(path), newest);
    }
    // Nor in one where no recording can be made.
    fs::create_directories(_root / "a.nts.b");
    {
        r_storage_op op;
        storage_reset(rig.top, *rig.sk, rig.devices, front, (_root / "a.nts.b").string(), op);
        RTF_ASSERT(op.error && op.get_status().find("in its name") != string::npos);
        RTF_ASSERT_EQUAL(_newest(path), newest);
    }

    // Two such cameras are in one file already. Neither's recordings can be deleted or made anew: they're the other's too.
    rig.devices.save_camera(_entry("back", "assigned", (dir / "Back").string()));
    {
        r_storage_op op;
        storage_change_retention(rig.top, *rig.sk, rig.devices, front, 5, 65536, 1.0, op);
        RTF_ASSERT(op.error && op.get_status().find("back name") != string::npos);
        RTF_ASSERT_EQUAL(_newest(path), newest);
    }

    // Deleted: its other files go, and the person is told that the recording stays, and where.
    for(const char* end : {".db", ".thumbs"})
        _write(dir / (string("Front") + end), "x");
    RTF_ASSERT(recording_stays_note(rig.top, front).find(really.string()) != string::npos);
    const auto garage = _entry("garage", "assigned", (dir / "Front.nts").string());
    RTF_ASSERT(!delete_camera_files(rig.top, {front, garage}, front).empty());
    RTF_ASSERT(fs::exists(dir / "Front.db") && fs::exists(dir / "Front.thumbs"));   // a camera named Front.nts has the same
    RTF_ASSERT(!delete_camera_files(rig.top, {front, garage}, garage).empty());
    RTF_ASSERT_EQUAL(delete_camera_files(rig.top, {front}, front), recording_stays_note(rig.top, front));
    RTF_ASSERT(fs::is_empty(dir));
    RTF_ASSERT_EQUAL(_newest(path), newest);
    RTF_ASSERT_EQUAL(recording_stays_note(rig.top, garage), string());
}

// A name with ".nts" before its end, which Revere used to take: "Front.nts.2" is kept in Front.nts.nts, with its index at
// Front.db, where a camera "Front.nts" has its own. It can't be made again, there or anywhere, so nothing is deleted for that.
void test_r_storage_ops::test_a_name_with_nts_inside_is_not_made_again()
{
    ops_rig rig(_root.string());
    auto odd = _with_smaller_stream(_entry("odd", "assigned", (_from / "Front.nts.2").string()));
    odd.n_record_file_blocks.set_value(4);
    odd.record_file_block_size.set_value(65536);
    rig.devices.save_camera(odd);
    for(const char* there : {"Front.nts.nts", "Front.nts", "Front.db", "Front.nts.thumbs"})
        _write(_from / there, "before");
    r_storage_op same_place, elsewhere, days;
    storage_reset(rig.top, *rig.sk, rig.devices, odd, string(), same_place);
    storage_reset(rig.top, *rig.sk, rig.devices, odd, _to.string(), elsewhere);
    storage_change_retention(rig.top, *rig.sk, rig.devices, odd, 5, 65536, 1.0, days);
    for(auto* o : {&same_place, &elsewhere, &days})
        RTF_ASSERT(o->error && o->get_status().find("remove the camera and add it again") != string::npos);
    for(const char* there : {"Front.nts.nts", "Front.nts", "Front.db", "Front.nts.thumbs"})
        RTF_ASSERT_EQUAL(_read(_from / there), string("before"));
    RTF_ASSERT(_count_in(_from) == (size_t)4 && fs::is_empty(_to));
    RTF_ASSERT(!substream_file_check(rig.top, {odd}, odd).ok);
}

// No camera is moved to a folder its index can't be in.
void test_r_storage_ops::test_a_folder_with_nts_in_its_name_is_refused()
{
    ops_rig rig(_root.string());
    const auto newest = _record(_from / "Garage.nts", AN_HOUR_AGO);
    const auto garage = _entry("garage", "assigned", (_from / "Garage.nts").string());
    rig.devices.save_camera(garage);
    const auto dir = _root / "disk.nts1";
    fs::create_directories(dir);
    r_storage_op op;
    storage_move(rig.top, *rig.sk, rig.devices, garage, dir.string(), op);
    RTF_ASSERT(op.error && op.get_status().find("in its name doesn't work") != string::npos);
    RTF_ASSERT_EQUAL(_newest(_from / "Garage.nts"), newest);
    RTF_ASSERT(fs::is_empty(dir));

    // One that is in such a folder already, with motion detection or without: its files couldn't be made again, or their
    // indexes would be beside the folder, where another file is. So nothing is deleted, and no smaller stream begun.
    _write(_root / "disk.db", "before");
    _make_files(dir, "Yard");
    for(const string motion : {(dir / "Yard.mdb").string(), string()})
    {
        const auto yard = _with_smaller_stream(_entry("yard", "assigned", (dir / "Yard.nts").string(), motion));
        rig.devices.save_camera(yard);
        r_storage_op fresh, days;
        storage_reset(rig.top, *rig.sk, rig.devices, yard, string(), fresh);
        storage_change_retention(rig.top, *rig.sk, rig.devices, yard, 5, 65536, 1.0, days);
        for(auto* o : {&fresh, &days})
            RTF_ASSERT(o->error && o->get_status().find("in its name doesn't work") != string::npos);
        RTF_ASSERT_EQUAL(_files_left(dir, "Yard"), CAMERA_FILE_ENDS.size());
        const auto answer = substream_file_check(rig.top, {garage, yard}, yard);
        RTF_ASSERT(!answer.ok && answer.note.find("\".nts\" inside the name of the folder") != string::npos);
    }
    RTF_ASSERT_THROWS(ensure_substream_ring((dir / "Gate_sub.nts").string()), std::exception);
    RTF_ASSERT_THROWS(r_storage::r_thumb_storage_file::allocate((dir / "Gate.pics").string(), 2), std::exception);
    RTF_ASSERT(!fs::exists(dir / "Gate_sub.nts") && !fs::exists(dir / "Gate.pics"));
    RTF_ASSERT_EQUAL(_read(_root / "disk.db"), string("before"));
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

namespace
{
const string WAITING = "Waiting for this camera's recording to finish. The change then goes on by itself. This camera isn't recording until then.";

// A camera's recording that is closing, for as long as `held` says, and an operation that waits for it as storage_move and
// the others do: with the queue the stream keeper closes recordings on.
struct closing_recording
{
    shared_ptr<atomic<bool>> held = make_shared<atomic<bool>>(true);
    r_teardown_queue closing;
    r_storage_op op;
    std::chrono::milliseconds asked_to_wait {0};

    closing_recording()
    {
        op.running = true;   // as whoever starts one sets it
        auto h = held;
        closing.push("cam", "Cam", shared_ptr<void>(new int(0), [h](void* p) {
            while(*h)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            delete static_cast<int*>(p);
        }));
    }
    ~closing_recording() { *held = false; }

    std::function<bool(std::chrono::milliseconds, const std::function<bool()>&)> suspend()
    {
        return [this](std::chrono::milliseconds wait, const std::function<bool()>& give_up) {
            asked_to_wait = wait;
            return closing.wait_gone("cam", wait, give_up);
        };
    }
    // Once the wait has begun, on another thread.
    template<typename F> std::thread then(F f)
    {
        return std::thread([this, f]() {
            while(!op.waiting)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            f();
        });
    }
};
}

void test_r_storage_ops::test_an_operation_waits_for_the_recording_to_end()
{
    closing_recording rec;
    string said;
    auto t = rec.then([&]() { said = rec.op.get_status(); *rec.held = false; });
    RTF_ASSERT(wait_for_recording_to_end(rec.op, rec.suspend()));
    t.join();
    RTF_ASSERT(!rec.closing.pending("cam"));
    RTF_ASSERT_EQUAL(said, WAITING);
    RTF_ASSERT(rec.asked_to_wait == std::chrono::minutes(5));
    // The operation goes on: still running, and no longer said to wait.
    RTF_ASSERT(!rec.op.waiting && rec.op.running && !rec.op.done && !rec.op.error);
    RTF_ASSERT_EQUAL(rec.op.get_status(), string());
}

void test_r_storage_ops::test_cancel_ends_the_wait_with_nothing_changed()
{
    closing_recording rec;
    auto t = rec.then([&]() { rec.op.cancel_requested = true; });
    const auto began = std::chrono::steady_clock::now();
    RTF_ASSERT(!wait_for_recording_to_end(rec.op, rec.suspend()));
    RTF_ASSERT(std::chrono::steady_clock::now() - began < std::chrono::seconds(3));
    t.join();
    RTF_ASSERT(rec.closing.pending("cam"));   // the recording closes on, by itself
    // Ended, and not as an error. Whoever starts the next one isn't cancelled by this.
    RTF_ASSERT(!rec.op.waiting && !rec.op.running && rec.op.done && !rec.op.error && !rec.op.cancel_requested);
    RTF_ASSERT_EQUAL(rec.op.get_status(), string("Cancelled. Recording will resume."));

    // Asked for in the moment the recording ended: still cancelled, as the operation would delete recordings next.
    r_storage_op op;
    op.running = true;
    RTF_ASSERT(!wait_for_recording_to_end(op, [&](std::chrono::milliseconds, const std::function<bool()>& give_up) {
        op.cancel_requested = true;
        return give_up();   // closed all the same
    }));
    RTF_ASSERT(op.done && !op.error);
}

void test_r_storage_ops::test_a_recording_that_never_ends_is_an_error()
{
    closing_recording rec;
    string why;
    try { wait_for_recording_to_end(rec.op, rec.suspend(), std::chrono::milliseconds(200)); }
    catch(const std::exception& e) { why = e.what(); }
    RTF_ASSERT_EQUAL(why, string("This camera's recording didn't finish, so its files weren't changed. Restart Revere, then try again."));
    RTF_ASSERT(!rec.op.waiting);

    // Nor is it said to wait when asking for it failed.
    r_storage_op op;
    try { wait_for_recording_to_end(op, [](std::chrono::milliseconds, const std::function<bool()>&) -> bool { throw std::runtime_error("no"); }); }
    catch(const std::exception&) {}
    RTF_ASSERT(!op.waiting);
}

// As r_ws::stop() ends the web UI's: cancelled, then joined. It mustn't take the minutes the wait may.
void test_r_storage_ops::test_quitting_ends_the_wait()
{
    closing_recording rec;
    std::thread op([&]() { wait_for_recording_to_end(rec.op, rec.suspend()); });
    while(!rec.op.waiting)
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    const auto began = std::chrono::steady_clock::now();
    rec.op.cancel_requested = true;
    op.join();
    RTF_ASSERT(std::chrono::steady_clock::now() - began < std::chrono::seconds(3));

    // In that order, in the web UI's server.
    std::ifstream in(std::string(R_VSS_SOURCE_DIR) + "/r_ws.cpp");
    RTF_ASSERT(in.good());
    const string src((istreambuf_iterator<char>(in)), istreambuf_iterator<char>());
    const auto stopping = src.find("void r_ws::stop()");
    RTF_ASSERT(stopping != string::npos);
    const auto cancelled = src.find("_storage_op.cancel_requested = true;", stopping);
    const auto joined = src.find("_storage_th.join();", stopping);
    RTF_ASSERT(cancelled != string::npos && joined != string::npos && cancelled < joined);
}

namespace
{
// With a keeper that runs, so that suspend() and resume() are answered. Its cameras are stopped ones: it connects to none.
struct running_rig : ops_rig
{
    explicit running_rig(const string& t) : ops_rig(t) { sk->start(); }
    ~running_rig() { sk->stop(); }
    // An added camera is saved as stopped, so the keeper never has its files open: these tests delete some, and Windows
    // refuses that for an open file. Only an added one can be stopped, and suspended, it isn't started in between.
    void save(const r_disco::r_camera& camera)
    {
        if(!sk->suspend(camera.id, std::chrono::seconds(10), []() { return false; }))
            throw std::runtime_error("the camera's files aren't closed");
        devices.save_camera(camera);
        devices.set_camera_stopped(camera.id, true, "person");
        sk->resume(camera.id);
        if(camera.state == "assigned" && !devices.get_camera_by_id(camera.id).value().stopped)
            throw std::runtime_error("the camera isn't stopped");
    }
};
}

// Each operation is given the camera as it was when it was started. What the database says once the wait is over counts.
void test_r_storage_ops::test_a_camera_removed_during_the_wait_is_left_alone()
{
    running_rig rig(_root.string());
    const auto nts = (_from / "Garage.nts").string(), mdb = (_from / "Garage.mdb").string();
    const auto camera = _entry("garage", "assigned", nts, mdb);
    _make_files(_from, "Garage");
    rig.save(_entry("garage", "discovered", nts, mdb));
    auto left_alone = [&](const std::function<void(r_storage_op&)>& run) {
        r_storage_op op;
        op.running = true;
        run(op);
        const auto now = rig.devices.get_camera_by_id("garage");
        return op.done && !op.error && !op.running && _files_left(_from, "Garage") == CAMERA_FILE_ENDS.size() && fs::is_empty(_to) &&
               !now.is_null() && now.value().state == "discovered" && now.value().record_file_path.value() == nts;
    };
    RTF_ASSERT(left_alone([&](r_storage_op& op) { storage_move(rig.top, *rig.sk, rig.devices, camera, _to.string(), op); }));
    RTF_ASSERT(left_alone([&](r_storage_op& op) { storage_reset(rig.top, *rig.sk, rig.devices, camera, _to.string(), op); }));
    RTF_ASSERT(left_alone([&](r_storage_op& op) { storage_change_retention(rig.top, *rig.sk, rig.devices, camera, 5, 65536, 1.0, op); }));
    RTF_ASSERT(left_alone([&](r_storage_op& op) { storage_locate(rig.top, *rig.sk, rig.devices, camera, nts, op); }));
}

void test_r_storage_ops::test_what_is_in_the_way_after_the_wait_stops_it()
{
    running_rig rig(_root.string());
    const auto nts = (_from / "Garage.nts").string();
    // As it was when the operation was started: nothing is in the way of that one.
    const auto before = _entry("garage", "assigned", (_from / "Old.nts").string());
    rig.save(_entry("garage", "assigned", nts));
    _make_files(_from, "Garage");
    auto refused = [&](const string& why, const std::function<void(r_storage_op&)>& run) {
        r_storage_op op;
        op.running = true;
        run(op);
        return op.error && !op.running && op.get_status().find(why) != string::npos && _files_left(_from, "Garage") == CAMERA_FILE_ENDS.size();
    };

    _write(_to / "Garage.nts", "another camera's");
    RTF_ASSERT(refused("already exists", [&](r_storage_op& op) { storage_move(rig.top, *rig.sk, rig.devices, before, _to.string(), op); }));
    RTF_ASSERT(refused("already exists", [&](r_storage_op& op) { storage_reset(rig.top, *rig.sk, rig.devices, before, _to.string(), op); }));
    RTF_ASSERT_EQUAL(_read(_to / "Garage.nts"), string("another camera's"));

    rig.save(_entry("twin", "assigned", nts));
    RTF_ASSERT(refused("uses the same files", [&](r_storage_op& op) { storage_change_retention(rig.top, *rig.sk, rig.devices, before, 5, 65536, 1.0, op); }));
    rig.save(_entry("twin", "discovered", nts));

    // Nothing in the way any more: the files it has by now are moved, and what was changed in it meanwhile stays.
    for(const auto& f : fs::directory_iterator(_from))
        fs::remove(f.path());
    fs::remove(_to / "Garage.nts");
    r_storage::r_storage_file::allocate(nts, 65536, 4);
    auto changed = _entry("garage", "assigned", nts);
    changed.friendly_name.set_value("Workshop");
    rig.save(changed);
    r_storage_op op;
    op.running = true;
    storage_move(rig.top, *rig.sk, rig.devices, before, _to.string(), op);
    RTF_ASSERT_EQUAL(op.get_status(), string("Move complete. Recording will resume."));
    RTF_ASSERT(op.done && !op.error && !op.running);
    RTF_ASSERT(!fs::exists(nts) && fs::exists(_to / "Garage.nts"));
    const auto now = rig.devices.get_camera_by_id("garage").value();
    RTF_ASSERT_EQUAL(now.record_file_path.value(), (_to / "Garage.nts").string());
    RTF_ASSERT_EQUAL(now.friendly_name.value(), string("Workshop"));
}

namespace r_vss
{
// A camera of the keeper's whose files take until release() to close.
struct r_stream_keeper_closing
{
    shared_ptr<atomic<bool>> held = make_shared<atomic<bool>>(true);

    r_stream_keeper_closing(r_stream_keeper& sk, const string& camera_id)
    {
        auto h = held;
        sk._teardowns.push(camera_id, camera_id, shared_ptr<void>(new int(0), [h](void* p) {
            while(*h)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            delete static_cast<int*>(p);
        }));
    }
    ~r_stream_keeper_closing() { release(); }
    void release() { *held = false; }
};
}

namespace
{
const string ANOTHER = "Error: Another storage operation is still running.";

// An operation on a thread of its own, as both UIs run theirs. It's over when this is gone, whatever a check said.
struct started_op
{
    r_storage_op op;
    std::thread th;

    explicit started_op(const std::function<void(r_storage_op&)>& run)
    {
        op.running = true;
        th = std::thread([this, run]() { run(op); });
    }
    ~started_op()
    {
        op.cancel_requested = true;
        join();
    }
    void join()
    {
        if(th.joinable())
            th.join();
    }
    bool waits()
    {
        for(int i = 0; i < 2000 && !op.waiting && op.running; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        return op.waiting;
    }
};

// Two cameras with their files, and every storage change of one.
struct two_cameras : running_rig
{
    string to, nts;
    r_disco::r_camera garage, yard;

    two_cameras(const string& t, const fs::path& from, const fs::path& to_dir) :
        running_rig(t), to(to_dir.string()), nts((from / "Garage.nts").string()),
        garage(_entry("garage", "assigned", nts)), yard(_entry("yard", "assigned", (from / "Yard.nts").string()))
    {
        for(const auto* c : {&garage, &yard})
        {
            r_storage::r_storage_file::allocate(c->record_file_path.value(), 65536, 4);
            save(*c);
        }
    }
    void move(r_storage_op& op) { storage_move(top, *sk, devices, garage, to, op); }
    void resize(const r_disco::r_camera& camera, r_storage_op& op) { storage_change_retention(top, *sk, devices, camera, 5, 65536, 1.0, op); }
    bool resized(const r_disco::r_camera& camera)
    {
        r_storage_op op;
        op.running = true;
        resize(camera, op);
        return op.done && !op.error && !op.running && op.get_status() == "Retention updated. Recording will resume.";
    }
    // One for the garage that goes well, says that, and leaves the camera free for the next one.
    bool goes_well(const string& said, const std::function<void(r_storage_op&)>& run)
    {
        r_storage_op op;
        op.running = true;
        run(op);
        return op.done && !op.error && !op.running && op.get_status() == said && resized(garage);
    }
    // Every one of them for the garage, with that answer; and its files and its entry are as they were.
    bool all_refused()
    {
        const auto file = _read(nts);
        const std::vector<std::function<void(r_storage_op&)>> all {
            [&](r_storage_op& op) { move(op); },
            [&](r_storage_op& op) { storage_reset(top, *sk, devices, garage, to, op); },
            [&](r_storage_op& op) { resize(garage, op); },
            [&](r_storage_op& op) { storage_locate(top, *sk, devices, garage, nts, op); }};
        for(const auto& run : all)
        {
            r_storage_op op;
            op.running = true;
            run(op);
            if(!op.error || op.running || op.get_status() != ANOTHER)
                return false;
        }
        const auto now = devices.get_camera_by_id("garage").value();
        return _read(nts) == file && now.record_file_path.value() == nts && now.n_record_file_blocks.is_null() == garage.n_record_file_blocks.is_null();
    }
};
}

void test_r_storage_ops::test_a_second_change_is_refused_while_the_first_waits()
{
    two_cameras rig(_root.string(), _from, _to);
    r_vss::r_stream_keeper_closing closing(*rig.sk, "garage");
    started_op first([&](r_storage_op& op) { rig.move(op); });
    RTF_ASSERT(first.waits());
    RTF_ASSERT(rig.all_refused());
    RTF_ASSERT(first.op.waiting && !first.op.error);
    RTF_ASSERT(rig.resized(rig.yard));   // another camera's isn't held up

    // Cancelled while it still waits: the next one is accepted, and waits as well. Now that one has the camera.
    first.op.cancel_requested = true;
    first.join();
    RTF_ASSERT(first.op.done && !first.op.error && fs::exists(rig.nts) && fs::is_empty(_to));
    started_op second([&](r_storage_op& op) { rig.move(op); });
    RTF_ASSERT(second.waits());
    RTF_ASSERT(rig.all_refused());
    closing.release();
    second.join();
    RTF_ASSERT_EQUAL(second.op.get_status(), string("Move complete. Recording will resume."));
    RTF_ASSERT(!fs::exists(rig.nts) && fs::exists(_to / "Garage.nts"));
}

void test_r_storage_ops::test_a_second_change_is_refused_while_the_files_are_changed()
{
    two_cameras rig(_root.string(), _from, _to);
    // What an operation has from the end of its wait until it's done.
    RTF_ASSERT(rig.sk->suspend("garage", std::chrono::seconds(5), nullptr));
    // The file it's copying is there already. Nobody may be told to remove that one.
    _write(_to / "Garage.nts", "half of it");
    RTF_ASSERT(rig.all_refused());
    // One that asked a moment earlier only hears it from suspend() itself. Neither takes the camera away from the first one.
    RTF_ASSERT_THROWS(rig.sk->suspend("garage", std::chrono::seconds(5), nullptr), std::exception);
    RTF_ASSERT(rig.all_refused());
    RTF_ASSERT_EQUAL(_read(_to / "Garage.nts"), string("half of it"));
    RTF_ASSERT(rig.resized(rig.yard));

    rig.sk->resume("garage");
    RTF_ASSERT(rig.resized(rig.garage));
}

void test_r_storage_ops::test_the_next_change_is_accepted_after_an_end_a_cancel_and_an_error()
{
    two_cameras rig(_root.string(), _from, _to);
    RTF_ASSERT(rig.resized(rig.garage));
    RTF_ASSERT(rig.resized(rig.garage));

    r_storage_op cancelled;
    cancelled.running = true;
    cancelled.cancel_requested = true;
    rig.move(cancelled);
    RTF_ASSERT(cancelled.done && !cancelled.error && fs::exists(rig.nts));
    RTF_ASSERT(rig.resized(rig.garage));

    // Refused by what is in the way after the wait: the camera was its own by then.
    _write(_to / "Garage.nts", "another camera's");
    const auto before = _entry("garage", "assigned", (_from / "Old.nts").string());
    r_storage_op failed;
    failed.running = true;
    storage_move(rig.top, *rig.sk, rig.devices, before, _to.string(), failed);
    RTF_ASSERT(failed.error && failed.get_status().find("already exists") != string::npos);
    RTF_ASSERT(rig.resized(rig.garage));

    // The recording never closed its files.
    r_vss::r_stream_keeper_closing closing(*rig.sk, "garage");
    RTF_ASSERT(!rig.sk->suspend("garage", std::chrono::milliseconds(100), nullptr));
    RTF_ASSERT(!rig.sk->suspend("garage", std::chrono::milliseconds(100), nullptr));   // not refused
    closing.release();
    RTF_ASSERT(rig.resized(rig.garage));
}

// A camera that isn't given back records nothing until Revere is restarted, and every further change of it is refused.
void test_r_storage_ops::test_the_next_change_is_accepted_after_each_that_went_well()
{
    two_cameras rig(_root.string(), _from, _to);
    RTF_ASSERT(rig.goes_well("Move complete. Recording will resume.", [&](r_storage_op& op) { rig.move(op); }));
    RTF_ASSERT(fs::exists(_to / "Garage.nts"));
    RTF_ASSERT(rig.goes_well("Reset complete. Recording will resume.", [&](r_storage_op& op) { storage_reset(rig.top, *rig.sk, rig.devices, rig.garage, _from.string(), op); }));
    RTF_ASSERT(fs::exists(rig.nts));
    const auto chosen = (_from / "Chosen.nts").string();
    r_storage::r_storage_file::allocate(chosen, 65536, 4);
    RTF_ASSERT(rig.goes_well("Recording file attached. Recording will resume.", [&](r_storage_op& op) { storage_locate(rig.top, *rig.sk, rig.devices, rig.garage, chosen, op); }));
    RTF_ASSERT_EQUAL(rig.devices.get_camera_by_id("garage").value().record_file_path.value(), chosen);
    // Nothing there to move is an end of its own.
    for(const auto& f : std::vector<fs::directory_entry>(fs::directory_iterator(_from), fs::directory_iterator()))
        if(f.path().stem().string().rfind("Chosen", 0) == 0)
            fs::remove(f.path());
    RTF_ASSERT(rig.goes_well("No storage files found.", [&](r_storage_op& op) { rig.move(op); }));
}

// Two cameras would record to one file. The answer is an error after the wait, so the camera is given back there too.
void test_r_storage_ops::test_a_chosen_file_that_another_camera_takes_during_the_wait_is_refused()
{
    two_cameras rig(_root.string(), _from, _to);
    const auto chosen = (_from / "Chosen.nts").string();
    r_storage::r_storage_file::allocate(chosen, 65536, 4);
    r_vss::r_stream_keeper_closing closing(*rig.sk, "garage");
    started_op attach([&](r_storage_op& op) { storage_locate(rig.top, *rig.sk, rig.devices, rig.garage, chosen, op); });
    RTF_ASSERT(attach.waits());
    rig.save(_entry("shed", "assigned", chosen));
    closing.release();
    attach.join();
    RTF_ASSERT(attach.op.error && attach.op.get_status().find("records to that file") != string::npos);
    RTF_ASSERT_EQUAL(rig.devices.get_camera_by_id("garage").value().record_file_path.value(), rig.nts);
    RTF_ASSERT(rig.resized(rig.garage));
}

void test_r_storage_ops::test_of_two_changes_at_the_same_moment_one_gets_the_camera()
{
    two_cameras rig(_root.string(), _from, _to);
    for(int round = 0; round < 25; ++round)
    {
        std::atomic<bool> go {false};
        std::atomic<int> got {0}, refused {0};
        std::vector<std::thread> all;
        for(int i = 0; i < 6; ++i)
            all.emplace_back([&]() {
                while(!go)
                    std::this_thread::yield();
                try { got += rig.sk->suspend("garage", std::chrono::seconds(5), nullptr) ? 1 : 0; }
                catch(const std::exception& e) { refused += ("Error: " + string(e.what()) == ANOTHER) ? 1 : 0; }
            });
        go = true;
        for(auto& th : all)
            th.join();
        RTF_ASSERT_EQUAL(got.load(), 1);
        RTF_ASSERT_EQUAL(refused.load(), 5);
        rig.sk->resume("garage");
    }
}
