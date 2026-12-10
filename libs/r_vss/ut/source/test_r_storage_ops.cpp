#include "test_r_storage_ops.h"
#include "r_vss/r_storage_ops.h"
#include "r_vss/r_substream_recorder.h"
#include "r_storage/r_thumb_storage_file.h"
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
    delete_camera_files(_root.string(), camera);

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

    delete_camera_files(_root.string(), camera);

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
