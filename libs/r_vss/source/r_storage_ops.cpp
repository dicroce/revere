
#include "r_vss/r_storage_ops.h"
#include "r_vss/r_recording_access.h"
#include "r_vss/r_storage_folder.h"
#include "r_storage/r_thumb_storage_file.h"
#include "r_vss/r_substream_recorder.h"
#include "r_vss/r_thumb_maker.h"
#include "r_vss/r_stream_keeper.h"
#include "r_vss/r_motion_engine.h"
#include "r_disco/r_devices.h"
#include "r_disco/r_record_file.h"
#include "r_storage/r_storage_file.h"
#include "r_storage/r_storage_file_reader.h"
#include "r_storage/r_ring.h"
#include "r_storage/r_md_storage_file.h"
#include "r_db/r_sqlite_conn.h"
#include "r_utils/r_file.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_recording_file.h"
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <utility>
#include <vector>
#ifdef IS_WINDOWS
#include <io.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

using namespace r_utils;
using namespace r_disco;
using namespace r_storage;
using namespace r_vss;
using namespace std;

string r_vss::storage_path(const string& top_dir, const string& file_path)
{
    // Check if it's already a full path (contains path separators)
    if(file_path.find('/') != string::npos || file_path.find('\\') != string::npos)
        return file_path;
    // Legacy format: just filename, prepend default video directory
    return top_dir + PATH_SLASH + "video" + PATH_SLASH + file_path;
}

// The motion ring (.mdb) and the analytics metadata store (.mdnts/.mdnts.db and its WAL/SHM journals). The .db of the
// same name is the recording's index, not theirs (recording_index_files).
static const char* MOTION_EXTS[] = {".mdb", ".mdnts", ".mdnts.db", ".mdnts.db-shm", ".mdnts.db-wal"};

// Each removal is independent: a missing or locked file is logged and skipped,
// never fatal.
static void _remove_if_exists(const string& path)
{
    if(path.empty() || !r_fs::file_exists(path))
        return;
    try
    {
        r_fs::remove_file(path);
        R_LOG_INFO("Deleted camera storage file: %s", path.c_str());
    }
    catch(const std::exception& e)
    {
        R_LOG_ERROR("Failed to delete %s: %s", path.c_str(), e.what());
    }
}

// The files a camera's motion history is in, those of them that aren't there: what create_motion_files may make.
static vector<string> _motion_files_not_there(const string& motion_path)
{
    vector<string> files;
    for(auto ext : MOTION_EXTS)
    {
        auto f = motion_path.substr(0, motion_path.find_last_of('.')) + ext;
        if(!r_fs::file_exists(f))
            files.push_back(f);
    }
    return files;
}

void r_vss::create_motion_files(const string& motion_path)
{
    if(r_fs::file_exists(motion_path))
        return;
    const auto folder = std::filesystem::path(motion_path).parent_path().string();
    if(const auto problem = folder_name_problem(folder); !problem.empty())
        throw std::runtime_error(problem);
    // Analytics that are there without the ring stay as they are.
    const auto analytics = motion_path.substr(0, motion_path.find_last_of('.')) + ".mdnts";
    const bool has_analytics = r_fs::file_exists(analytics);
    if(!has_analytics && r_fs::file_exists(analytics + ".db"))
        throw std::runtime_error("Some of this camera's old motion files are missing, so Revere can't make new ones here. In " + folder + " there is " + std::filesystem::path(analytics).filename().string() + ".db, but not the file it belongs to, " +
                                 std::filesystem::path(analytics).filename().string() + ". Revere doesn't write over it: bring that file back, or move " +
                                 std::filesystem::path(analytics).filename().string() + ".db to another folder.");
    const auto made = _motion_files_not_there(motion_path);
    try
    {
        // One motion flag (RING_MOTION_FLAG_SIZE, a byte) per second, 11 x 30 days of them: about 330 days, 28.5 MB.
        // The 11 dates from the first version and the file has always held this many one-byte flags (the ring counts them
        // from the file's size); spelled out, not changed, so motion history stays as long as recordings can be kept.
        r_ring::allocate(motion_path, RING_MOTION_FLAG_SIZE, 11 * 2592000);
        if(!has_analytics)
            r_md_storage_file::allocate(motion_path, 524288, 30); // 512KB blocks x 30
    }
    catch(const std::exception& e)
    {
        R_LOG_ERROR("Couldn't make motion files, %s: %s", motion_path.c_str(), e.what());
        // The next try takes a ring that is there for both being there. What was there before stays.
        for(const auto& f : made)
            _remove_if_exists(f);
        throw std::runtime_error("Revere couldn't make this camera's motion files in " + folder + ". The disk may be full, or Revere may not write there.");
    }
}

// In a file name these lead to another folder, or to a part of another file, or aren't allowed on Windows.
static bool _not_in_a_file_name(char c)
{
    return (unsigned char)c < 32 || strchr("/\\:*?\"<>|", c) != nullptr;
}

// A recording and what can't be without it: its index.
static vector<string> _with_index(const string& nts_path)
{
    auto files = r_storage::recording_index_files(nts_path);
    files.insert(files.begin(), nts_path);
    return files;
}

// Every file a camera recording to nts_path has, or will once its smaller stream, its pictures and motion detection are on:
// by the functions their makers name them with. With the strip that is being made again (r_thumb_maker).
static vector<string> _camera_files(const string& nts_path)
{
    auto files = _with_index(nts_path);
    for(const auto& more : {r_storage::camera_picture_files(nts_path), _with_index(substream_ring_path(nts_path)),
                            r_storage::thumb_file_siblings(r_thumb_maker::making_path(r_storage::thumb_file_path(nts_path)))})
        files.insert(files.end(), more.begin(), more.end());
    for(auto ext : MOTION_EXTS)
        files.push_back(nts_path.substr(0, nts_path.find_last_of('.')) + ext);
    return files;
}

// Where the ending begins that makes a new recording's name, without its .nts, that of another file of a camera's, or npos.
// "Gate.pics.nts" has its index at Gate.pics.db, and so have the pictures of a camera at "Gate.nts", as soon as it has any.
// Whatever the case of the letters: "Gate.PICS" is the same file on Windows and macOS.
static size_t _reserved_ending(const string& stem)
{
    const auto name = r_string_utils::to_lower(stem);
    for(auto dot = name.find('.'); dot != string::npos; dot = name.find('.', dot + 1))
    {
        const auto files = _camera_files(name.substr(0, dot) + ".nts");
        if(std::find(files.begin(), files.end(), name) != files.end())
            return dot;
    }
    return string::npos;
}

string r_vss::typed_recording_name(const string& typed)
{
    if(std::any_of(typed.begin(), typed.end(), _not_in_a_file_name))
        throw std::runtime_error("A file name can't have any of these in it: / \\ : * ? \" < > |. Choose another name.");
    auto stem = typed;
    if(stem.size() > 4 && r_string_utils::to_lower(stem.substr(stem.size() - 4)) == ".nts")
        stem.resize(stem.size() - 4);
    if(r_string_utils::to_lower(stem).find(".nts") != string::npos)
        throw std::runtime_error("\".nts\" can only be at the end of the file's name. Choose another name.");
    if(const auto at = _reserved_ending(stem); at != string::npos)
        throw std::runtime_error("A file name can't end in " + stem.substr(at) + ", because Revere uses that ending for a camera's other files. Choose another name.");
    return stem + ".nts";
}

// The first file that is there of those a camera recording to nts_path has: a name is a new camera's only when none is. Also
// one whose recording is gone may be another's, and a new camera would go on with it, or replace it.
static string _file_in_the_way(const string& nts_path)
{
    for(const auto& f : _camera_files(nts_path))
        if(r_fs::file_exists(f))
            return f;
    return string();
}

void r_vss::create_camera_files(const string& nts_path, int64_t block_size, int64_t blocks, double days, const string& motion_path)
{
    const auto folder = std::filesystem::path(nts_path).parent_path().string();
    if(recording_file(nts_path) != nts_path)
        throw std::runtime_error("The name of a recording's file has to end in .nts. Choose another name.");
    typed_recording_name(std::filesystem::path(nts_path).filename().string());   // for a caller that didn't ask it
    if(const auto problem = folder_name_problem(folder); !problem.empty())
        throw std::runtime_error(problem);
    if(const auto there = _file_in_the_way(nts_path); !there.empty())
        throw std::runtime_error("There is a file named " + std::filesystem::path(there).filename().string() + " in " + folder + " already. Choose another name.");

    // The recording first: it is only made where there is none, so of two cameras added at once with one name the second
    // stops here, before it touches anything of the first's.
    try
    {
        r_storage_file::allocate(nts_path, block_size, blocks);
    }
    catch(const std::exception& e)
    {
        R_LOG_ERROR("Couldn't make the recording file of a new camera, %s: %s", nts_path.c_str(), e.what());
        throw std::runtime_error("Revere couldn't make this camera's recording file (" + human_readable_file_size((double)block_size * (double)blocks) + ") in " +
                                 folder + ". Revere may not write there, or the disk can't hold a file that large. Another folder, fewer days or a simpler file name may help.");
    }
    try
    {
        if(!motion_path.empty())
            create_motion_files(motion_path);
    }
    catch(...)
    {
        for(const auto& f : _with_index(nts_path))
            _remove_if_exists(f);
        throw;
    }
    allocate_camera_pictures(nts_path, days, !motion_path.empty());
}

static string _motion_base(const string& top_dir, const r_camera& camera)
{
    auto mdb = storage_path(top_dir, camera.motion_detection_file_path.value());
    return (mdb.size() >= 4 && mdb.substr(mdb.size() - 4) == ".mdb") ? mdb.substr(0, mdb.size() - 4) : mdb;
}

// The path as one spelling of the file it names: absolute, with links resolved as far as it exists, forward slashes, and
// lower case where case doesn't tell files apart.
static string _resolved(const string& path)
{
    if(path.empty())
        return path;
    std::error_code ec;
    auto p = std::filesystem::absolute(path, ec);
    if(ec)
        p = path;
    auto whole = std::filesystem::weakly_canonical(p, ec);
    return record_file_detail::normalized((ec ? p.lexically_normal() : whole).string());
}

static string _join(const string& dir, const string& file_name)
{
    return dir + PATH_SLASH + file_name;
}

static bool _same_file(const string& a, const string& b)
{
    if(a.empty() || b.empty())
        return false;
    if(_resolved(a) == _resolved(b))
        return true;
    // Two names of one file that no spelling shows: a disk that ignores case on Linux, a hard link.
    std::error_code ec;
    return std::filesystem::equivalent(a, b, ec) && !ec;
}

namespace
{
// The files that tell whether two entries share: the others are named after these.
struct key_files
{
    string recording;
    string index;
    string ring;
    string motion;
};
}

static key_files _key_files(const string& top_dir, const r_camera& camera)
{
    key_files k;
    if(!camera.record_file_path.is_null() && !camera.record_file_path.value().empty())
    {
        // The files these are really in, which a camera with an odd name shares with another without its path showing it.
        const auto path = storage_path(top_dir, camera.record_file_path.value());
        k.recording = recording_file(path);
        // By its path's name, as its picture files are and as deleting goes by: "Garage" and "Garage.nts" have one.
        k.index = r_storage::recording_index_files(path).front();
        k.ring = recording_file(substream_ring_path(path));
    }
    if(!camera.motion_detection_file_path.is_null() && !camera.motion_detection_file_path.value().empty())
        k.motion = storage_path(top_dir, camera.motion_detection_file_path.value());
    return k;
}

// Whether the index of a recording that is really in this file (r_utils::recording_file) is, or would be, somewhere else than
// beside it: nanots names it after the first ".nts" in the path. Revere used to take folders and names with one inside.
static bool _index_elsewhere(const string& real)
{
    return !real.empty() && real.find(".nts") != real.size() - 4;
}

// Whether a recording isn't where its path says, or its index isn't: Revere used to take names without .nts at the end, too.
static bool _kept_elsewhere(const string& nts_path)
{
    const auto real = recording_file(nts_path);
    return !_same_file(real, nts_path) || _index_elsewhere(real);
}

string r_vss::recording_stays_note(const string& top_dir, const r_camera& camera)
{
    if(camera.record_file_path.is_null() || camera.record_file_path.value().empty())
        return string();
    const auto path = storage_path(top_dir, camera.record_file_path.value());
    const auto real = recording_file(path);
    if(_same_file(real, path) || !r_fs::file_exists(real))
        return string();
    return "The recording so far stays on the disk, in " + real + ", because the camera was added with a name that didn't end in .nts. Delete that file yourself if you don't need it.";
}

storage_sharing r_vss::files_shared_with(const string& top_dir, const vector<r_camera>& all, const r_camera& camera)
{
    storage_sharing shared;
    const auto mine = _key_files(top_dir, camera);
    for(const auto& c : all)
    {
        if(c.id == camera.id)
            continue;
        const bool live = c.state == "assigned";
        auto& found = live ? shared.live : shared.old;
        if(!found.is_null())
            continue;
        const auto theirs = _key_files(top_dir, c);
        if(_same_file(mine.recording, theirs.recording) || _same_file(mine.index, theirs.index) || _same_file(mine.motion, theirs.motion))
            found.set_value(c);
    }
    return shared;
}

// The entry whose recording is the file the camera's smaller stream would be kept in ("Front door" and a camera "Front
// door sub"), an added one first; null when there is none.
static r_nullable<r_camera> _ring_is_recording_of(const string& top_dir, const vector<r_camera>& all, const r_camera& camera)
{
    r_nullable<r_camera> found;
    const auto ring = _key_files(top_dir, camera).ring;
    for(const auto& c : all)
        if(c.id != camera.id && (found.is_null() || c.state == "assigned") && _same_file(ring, _key_files(top_dir, c).recording))
            found.set_value(c);
    return found;
}

// Whether the file at the ring's path isn't the camera's to move or delete.
static bool _ring_is_a_recording(const string& top_dir, const vector<r_camera>& all, const r_camera& camera)
{
    return !_ring_is_recording_of(top_dir, all, camera).is_null() || holds_other_recordings(_key_files(top_dir, camera).ring);
}

// "Garage" (192.168.1.20): two entries of one camera often have one name, so the address goes with it.
static string _entry_label(const r_camera& c)
{
    string name = !c.friendly_name.is_null() ? c.friendly_name.value() : string();
    if(name.empty() && !c.camera_name.is_null())
        name = c.camera_name.value();
    if(name.empty())
        name = c.id;
    return "\"" + name + "\"" + ((c.ipv4.is_null() || c.ipv4.value().empty()) ? string() : " (" + c.ipv4.value() + ")");
}

string r_vss::files_kept_note(const storage_sharing& shared)
{
    if(!shared.live.is_null())
        return "Its recordings are kept, because the camera " + _entry_label(shared.live.value()) + " uses the same files.";
    if(!shared.old.is_null())
        return "Its recordings are kept, because an old entry, " + _entry_label(shared.old.value()) +
               ", points at the same files. To delete them, forget that entry under Discovered first.";
    return string();
}

string r_vss::files_deleted_note(const storage_sharing& shared)
{
    if(!shared.live.is_null())
        return "The camera " + _entry_label(shared.live.value()) + " uses the same files, so they can't be moved or deleted.";
    if(!shared.old.is_null())
        return "An old entry, " + _entry_label(shared.old.value()) + ", points at the same recordings. They are deleted for it too.";
    return string();
}

static bool _has_entry(const vector<r_camera>& all, const string& id)
{
    for(const auto& c : all)
        if(c.id == id)
            return true;
    return false;
}

string r_vss::free_recording_name(const string& dir, const string& wanted, const vector<r_camera>& assigned, const string& camera_id)
{
    auto stem = wanted.empty() ? string("camera") : wanted;
    std::replace_if(stem.begin(), stem.end(), _not_in_a_file_name, '_');
    for(auto at = r_string_utils::to_lower(stem).find(".nts"); at != string::npos; at = r_string_utils::to_lower(stem).find(".nts"))
        stem[at] = '_';
    for(auto at = _reserved_ending(stem); at != string::npos; at = _reserved_ending(stem))
        stem[at] = '_';
    auto taken = [&](const string& name) {
        const auto path = _join(dir, name);
        return !_file_in_the_way(path).empty() || r_disco::new_record_file_clash(assigned, path, camera_id) != nullptr;
    };
    auto name = stem + ".nts";
    for(int n = 1; taken(name); ++n)
        name = stem + "_" + std::to_string(n) + ".nts";
    return name;
}

bool r_vss::recording_file_geometry(const string& path, uint32_t& block_size, uint32_t& blocks)
{
    // From the nanots header (see nanots.h): "NTS\0", then at 8 the block size and at 12 the number of blocks.
    std::ifstream in(path, std::ios::binary);
    char hdr[16] = {0};
    if(!in.read(hdr, sizeof(hdr)) || memcmp(hdr, "NTS", 4) != 0)
        return false;
    memcpy(&block_size, hdr + 8, 4);
    memcpy(&blocks, hdr + 12, 4);
    return true;
}

substream_file_answer r_vss::substream_file_check(const string& top_dir, const vector<r_camera>& all, const r_camera& camera)
{
    if(!_has_entry(all, camera.id))
        return {false, string()};
    const auto mine = _key_files(top_dir, camera);
    const auto& ring = mine.ring;
    if(_same_file(ring, mine.recording))
    {
        string note = "This camera's smaller stream isn't recorded: because of its recording file's name, both would be kept in one file.";
        // Revere used to make that file anew for the smaller stream each time it started, and as small.
        uint32_t block_size = 0, blocks = 0;
        const bool small = recording_file_geometry(mine.recording, block_size, blocks) && !holds_other_recordings(mine.recording);
        const double set = camera.record_file_block_size.is_null() || camera.n_record_file_blocks.is_null() ? 0 :
            (double)camera.record_file_block_size.value() * (double)camera.n_record_file_blocks.value();
        if(small && set > 2.0 * block_size * blocks && !files_shared_with(top_dir, all, camera).any())
            note += " The recording file is much smaller than set, so it only keeps the last few minutes. To give it its full size again, choose Start fresh. "
                    "That deletes what this camera has recorded so far.";
        return {false, note};
    }
    if(_index_elsewhere(ring))
        return {false, "This camera's smaller stream isn't recorded: it doesn't work with \".nts\" inside the name of the folder or of the recording's file."};
    const auto name = std::filesystem::path(ring).filename().string();
    const auto owner = _ring_is_recording_of(top_dir, all, camera);
    if(!owner.is_null())
    {
        const auto whose = (owner.value().state == "assigned" ? "the recording of the camera " : "the recording of an old entry, ") + _entry_label(owner.value());
        return {false, "This camera's smaller stream isn't recorded: the file it needs, " + name + ", is " + whose +
                       ". To record both, move this camera's recordings to another folder."};
    }
    if(holds_other_recordings(ring))
        return {false, "This camera's smaller stream isn't recorded: the file it needs, " + name +
                       ", has other recordings in it. Move that file somewhere else, or move this camera's recordings to another folder."};
    if(ring_index_is_anothers(ring))
        return {false, "This camera's smaller stream isn't recorded: beside the file it needs, " + name + ", there is another recording's " +
                       std::filesystem::path(recording_index_files(ring).front()).filename().string() +
                       ". Move that file somewhere else, or move this camera's recordings to another folder."};
    return {true, string()};
}

// Every file of the camera's, but its ring only when `ring`. Only for callers that have asked who shares them.
static void _delete_files(const string& top_dir, const r_camera& camera, bool ring)
{
    if(!camera.record_file_path.is_null())
    {
        auto nts = storage_path(top_dir, camera.record_file_path.value());
        for(const auto& f : _with_index(nts))
            _remove_if_exists(f);
        // The substream's ring beside it (r_substream_recorder.h).
        if(ring)
            for(const auto& f : _with_index(substream_ring_path(nts)))
                _remove_if_exists(f);
        // Its thumbnail strip and its event pictures, with their catalogs and journals (r_storage/r_thumb_storage_file.h).
        for(const auto& f : r_storage::camera_picture_files(nts))
            _remove_if_exists(f);
    }

    if(!camera.motion_detection_file_path.is_null())
    {
        auto base = _motion_base(top_dir, camera);
        for(auto ext : MOTION_EXTS)
            _remove_if_exists(base + ext);
    }
}

string r_vss::delete_camera_files(const string& top_dir, const vector<r_camera>& all, const r_camera& camera)
{
    auto kept = _has_entry(all, camera.id) ? files_kept_note(files_shared_with(top_dir, all, camera))
                                           : string("Its recordings are kept, because Revere couldn't check whether another camera uses them.");
    if(!kept.empty())
    {
        R_LOG_WARNING("Camera %s: files not deleted. %s", camera.id.c_str(), kept.c_str());
        return kept;
    }
    _delete_files(top_dir, camera, !_ring_is_a_recording(top_dir, all, camera));
    const auto stays = recording_stays_note(top_dir, camera);
    if(!stays.empty())
        R_LOG_WARNING("Camera %s: %s", camera.id.c_str(), stays.c_str());
    return stays;
}

// Every entry, for an operation on the camera's files that no other added camera may be using: throws when one is, or
// when the list can't be read. A plain error, as a person reads its text in the dialog (an r_exception's ends with the
// stack).
static vector<r_camera> _entries_unless_shared(const string& top_dir, r_devices& devices, const r_camera& camera)
{
    auto all = devices.get_all_cameras();
    if(!_has_entry(all, camera.id))
        throw std::runtime_error("Revere couldn't check whether another camera uses these files, so nothing was changed.");
    auto shared = files_shared_with(top_dir, all, camera);
    if(!shared.live.is_null())
        throw std::runtime_error(files_deleted_note(shared));
    return all;
}

// Asked before anything is deleted or moved: the files couldn't be made in dir, or their indexes would replace other files.
static void _refuse_folder_name(const string& dir)
{
    if(const auto problem = folder_name_problem(dir); !problem.empty())
        throw std::runtime_error(problem);
}

// The same for the recording's own name: r_storage_file::allocate wouldn't make it, or in place would replace another's index.
static void _refuse_file_name(const string& real)
{
    if(_index_elsewhere(real))
        throw std::runtime_error("This camera's recording can't be started over, because of its file's name. Nothing was changed, and recording goes on as before. "
                                 "To give it a new file, remove the camera and add it again.");
}

// What storage_reset makes for the camera, where it is now: its recording and motion files and what's named after them.
static vector<string> _file_names(const string& top_dir, const r_camera& camera)
{
    vector<string> names;
    if(!camera.record_file_path.is_null())
    {
        names = _with_index(storage_path(top_dir, camera.record_file_path.value()));
        for(const auto& f : r_storage::camera_picture_files(string(names.front())))
            names.push_back(f);
    }
    if(!camera.motion_detection_file_path.is_null())
        for(auto ext : MOTION_EXTS)
            names.push_back(_motion_base(top_dir, camera) + ext);
    return names;
}

// Throws when the camera's smaller stream, once its recording is in dir, would be recorded to a file that isn't this
// camera's: ensure_substream_ring() records into the one it finds there, whoever made it.
static void _refuse_anothers_ring(const string& top_dir, const r_camera& camera, const string& dir)
{
    if(!substream_wanted(camera))
        return;
    auto nts = storage_path(top_dir, camera.record_file_path.value());
    auto ring = substream_ring_path(_join(dir, std::filesystem::path(nts).filename().string()));
    ring = recording_file(ring);
    if(r_fs::file_exists(ring) && !_same_file(ring, recording_file(substream_ring_path(nts))))
        throw std::runtime_error("Destination file already exists: " + ring + "\nRemove it first or choose a different directory.");
}

// The camera's files that exist, each with its file name; its ring only when `with_ring`.
static vector<pair<string, string>> _storage_file_pairs(const string& top_dir, const r_camera& camera, bool with_ring)
{
    vector<pair<string, string>> files;

    if(!camera.record_file_path.is_null())
    {
        auto p = storage_path(top_dir, camera.record_file_path.value());
        auto recording = _with_index(p);
        // The substream's ring beside it (r_substream_recorder.h), moved with it.
        if(with_ring)
            for(const auto& f : _with_index(substream_ring_path(p)))
                recording.push_back(f);
        for(const auto& f : recording)
            if(r_fs::file_exists(f))
                files.push_back({f, std::filesystem::path(f).filename().string()});
        // Its thumbnail strip and its event pictures, and what nanots keeps beside them, moved with it.
        for(const auto& f : r_storage::camera_picture_files(p))
            if(r_fs::file_exists(f))
                files.push_back({f, std::filesystem::path(f).filename().string()});
    }

    if(!camera.motion_detection_file_path.is_null())
    {
        auto base = _motion_base(top_dir, camera);
        for(auto ext : MOTION_EXTS)
        {
            auto p = base + ext;
            if(r_fs::file_exists(p))
                files.push_back({p, std::filesystem::path(p).filename().string()});
        }
    }

    return files;
}

// Whether path is one of SQLite's sidecars (-shm, -wal, -journal): there only while the database is open, and removed
// when its last connection closes, which also writes what they held into the database itself.
static bool _sqlite_sidecar(const string& path)
{
    for(const char* end : {"-shm", "-wal", "-journal"})
    {
        auto n = strlen(end);
        if(path.size() > n && path.compare(path.size() - n, n, end) == 0)
            return true;
    }
    return false;
}

// Removes the sidecars of a database that isn't there (any more).
static void _remove_sidecars(const string& db_path)
{
    if(db_path.size() < 3 || db_path.compare(db_path.size() - 3, 3, ".db") != 0)
        return;
    for(const char* end : {"-shm", "-wal", "-journal"})
    {
        std::error_code ec;
        std::filesystem::remove(db_path + end, ec);
        if(ec)
            R_LOG_WARNING("Couldn't remove %s%s: %s", db_path.c_str(), end, ec.message().c_str());
    }
}

// Whether a database's sidecar at path has no database beside it: left there by somebody who was reading as it was moved.
static bool _stray_sidecar(const string& path)
{
    return _sqlite_sidecar(path) && !r_fs::file_exists(path.substr(0, path.find_last_of('-')));
}

static bool _has_all(const r_nullable<vector<r_storage_stretch>>& now, const vector<r_storage_stretch>& before)
{
    return !now.is_null() && std::all_of(before.begin(), before.end(), [&](const r_storage_stretch& s) {
        return std::find(now.value().begin(), now.value().end(), s) != now.value().end();
    });
}

// Waits until what was written to path is on its disk: a write the disk refuses can come out only here, and without it a
// power cut can take a copy whose original is already deleted. A filesystem that has no way to say is taken at its word.
static void _sync_to_disk(const string& path)
{
    auto f = r_file::open(path, "rb+");
#ifdef IS_WINDOWS
    if(_commit(_fileno(f)) == 0)
        return;
    // errno is the same whatever the reason; the system's own code tells a disk that has no flush from one that failed.
    unsigned long why = 0;
    _get_doserrno(&why);
    constexpr unsigned long no_such_function = 1, not_supported = 50;
    if(why == no_such_function || why == not_supported)
        return;
#else
    auto cant_say = []() { return errno == EINVAL || errno == ENOSYS || errno == ENOTSUP || errno == EOPNOTSUPP || errno == ENOTTY; };
#ifdef IS_MACOS
    // fsync on macOS doesn't reach the platter; F_FULLFSYNC does, where the filesystem has it.
    if(fcntl(::fileno(f), F_FULLFSYNC) != 0 && !cant_say())
        R_THROW(("Write error on %s", path.c_str()));
#endif
    if(fsync(::fileno(f)) == 0 || cant_say())
        return;
#endif
    R_THROW(("Write error on %s", path.c_str()));
}

// Copy src to dst in chunks, all of it and onto the disk, or throw: the caller deletes src once the camera is saved.
// progress_cb returns false to cancel.
static void _copy_file_chunked(const string& src, const string& dst, std::function<bool(uint64_t, uint64_t)> progress_cb)
{
    constexpr size_t CHUNK = 4 * 1024 * 1024; // 4 MB
    auto file_size = std::filesystem::file_size(src);

    std::ifstream in(src, std::ios::binary);
    if(!in) R_THROW(("Failed to open %s for reading", src.c_str()));
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    if(!out) R_THROW(("Failed to open %s for writing", dst.c_str()));
    keep_new_recording_private(dst);

    vector<char> buf(CHUNK);
    uint64_t copied = 0;
    while(in)
    {
        in.read(buf.data(), CHUNK);
        auto n = in.gcount();
        if(n <= 0) break;
        out.write(buf.data(), n);
        if(!out) R_THROW(("Write error on %s", dst.c_str()));
        copied += n;
        if(!progress_cb(copied, file_size))
        {
            out.close();
            std::filesystem::remove(dst);
            return; // cancelled
        }
    }

    // A read that failed ends the loop as the end of the file does. Windows doesn't set bad() for it, so the length says it too.
    if(in.bad() || copied < file_size)
        throw std::runtime_error("Revere could read only part of " + src + " (" + to_string(copied) + " of " + to_string(file_size) +
                                 " bytes), so nothing was moved. The disk it's on may be failing.");
    out.close();
    if(!out) R_THROW(("Write error on %s", dst.c_str()));
    _sync_to_disk(dst);
}

void r_vss::move_storage_files(
    const vector<pair<string, string>>& moves,
    r_storage_op& op,
    const std::function<void()>& commit,
    const std::function<bool(const string&, const string&)>& try_rename)
{
    struct done_move { string src; string dst; bool copied; };
    vector<done_move> done;

    // Put every file back where it was. Called before the commit has happened,
    // so the originals are all still there: renames go back, copies go away.
    auto roll_back = [&]() {
        for(auto it = done.rbegin(); it != done.rend(); ++it)
        {
            std::error_code ec;
            if(it->copied)
                std::filesystem::remove(it->dst, ec);
            else if(it->src != it->dst)
                std::filesystem::rename(it->dst, it->src, ec);
            if(ec)
                R_LOG_ERROR("Storage move: couldn't put %s back as %s: %s", it->dst.c_str(), it->src.c_str(), ec.message().c_str());
        }
        done.clear();
    };

    uint64_t total_bytes = 0;
    for(auto& [src, dst] : moves)
    {
        std::error_code ec;
        auto sz = std::filesystem::file_size(src, ec);
        total_bytes += ec ? 0 : sz;
    }
    if(total_bytes == 0) total_bytes = 1;

    try
    {
        uint64_t bytes_done = 0;
        for(auto& [src, dst] : moves)
        {
            if(op.cancel_requested) R_THROW(("Cancelled"));

            // A database's sidecar listed while it was open and gone now that it's closed: nothing to move. Any other
            // file that's gone still fails the move.
            {
                std::error_code gone;
                if(_sqlite_sidecar(src) && !std::filesystem::exists(src, gone) && !gone)
                    continue;
            }

            op.set_status("Moving: " + std::filesystem::path(src).filename().string());

            std::error_code ec;
            uint64_t file_size = std::filesystem::file_size(src, ec);
            if(ec) file_size = 0;

            // A renamed index is still the same file to whoever has it open: SQLite shares one -shm between them and the new
            // path, while they look for the -wal in the old folder, and its newest entries can be lost. So it's copied.
            const bool index = _sqlite_sidecar(src) || std::filesystem::path(src).extension() == ".db";
            bool renamed = false;
            if(index && src != dst)
                renamed = false;
            else if(try_rename)
                renamed = try_rename(src, dst);
            else
            {
                std::filesystem::rename(src, dst, ec);
                renamed = !ec;
            }

            if(renamed)
                done.push_back({src, dst, false});
            else
            {
                // An index, or another filesystem: copy in chunks so progress shows and a cancel
                // stops it. The source stays until the camera has been saved.
                uint64_t bytes_done_before = bytes_done;
                try
                {
                    _copy_file_chunked(src, dst, [&](uint64_t copied, uint64_t) -> bool {
                        op.progress = (float)(bytes_done_before + copied) / (float)total_bytes;
                        return !op.cancel_requested.load();
                    });
                }
                catch(...)
                {
                    // A partial copy is not a file anyone should find later.
                    std::error_code rec;
                    if(src != dst) std::filesystem::remove(dst, rec);
                    throw;
                }
                // First, so that a cancel that came after the last chunk takes the copy away again (a cancel before that
                // already has).
                done.push_back({src, dst, true});
                if(op.cancel_requested) R_THROW(("Cancelled"));
            }

            bytes_done += file_size;
            op.progress = (float)bytes_done / (float)total_bytes;
        }

        op.set_status("Updating database...");
        commit();
    }
    catch(...)
    {
        roll_back();
        throw;
    }

    // Saved: the new copies are the camera's files now, so the originals can go.
    // A source that won't delete is left behind and logged; nothing is lost.
    for(auto& m : done)
    {
        if(!m.copied || m.src == m.dst) continue;
        std::error_code ec;
        std::filesystem::remove(m.src, ec);
        if(ec)
            R_LOG_ERROR("Storage move: moved %s, but couldn't delete the original: %s", m.src.c_str(), ec.message().c_str());
    }
}

bool r_vss::move_camera_files(const string& top_dir, r_camera camera, const string& new_dir, bool with_ring, r_storage_op& op,
                              const std::function<void(const r_camera&)>& save, const std::function<bool(const string&, const string&)>& try_rename)
{
    // What can be recorded to now has to be in the new place too.
    vector<pair<string, r_nullable<vector<r_storage_stretch>>>> recordings;
    if(!camera.record_file_path.is_null())
    {
        const auto nts = storage_path(top_dir, camera.record_file_path.value());
        recordings.push_back({nts, recorded_stretches(nts)});
        if(with_ring)
            recordings.push_back({substream_ring_path(nts), recorded_stretches(substream_ring_path(nts))});
    }

    // Listed now that the camera's files are closed: closing them removed SQLite's sidecars (-shm, -wal).
    const auto files = _storage_file_pairs(top_dir, camera, with_ring);
    if(files.empty())
        return false;

    // Where each file goes, and so where the camera will point once they're all there.
    vector<pair<string, string>> moves;
    string new_nts_path;
    string new_mdb_path;
    for(auto& [src, fn] : files)
    {
        // SQLite makes it anew, and it changes as long as somebody reads.
        if(src.size() > 4 && src.compare(src.size() - 4, 4, "-shm") == 0)
            continue;
        auto dst = _join(new_dir, fn);
        // One without its database is of no use, and SQLite could take it for the moved one's.
        if(src != dst && !r_fs::file_exists(dst))
            _remove_sidecars(dst);
        moves.push_back({src, dst});
        if(!camera.record_file_path.is_null() && src == storage_path(top_dir, camera.record_file_path.value()))
            new_nts_path = dst;
        if(!camera.motion_detection_file_path.is_null() && src == storage_path(top_dir, camera.motion_detection_file_path.value()))
            new_mdb_path = dst;
    }

    // The indexes first and the video last: these are copied and that is renamed, so if Revere ends before the video's
    // turn, the camera still has all of its recording in the old folder.
    auto turn = [](const pair<string, string>& m) {
        const auto ext = std::filesystem::path(m.first).extension().string();
        return ext == ".nts" ? 2 : ext == ".db" || _sqlite_sidecar(m.first) ? 0 : 1;
    };
    std::stable_sort(moves.begin(), moves.end(), [&](const auto& a, const auto& b) { return turn(a) < turn(b); });

    move_storage_files(moves, op, [&]() {
        for(const auto& [nts, before] : recordings)
        {
            const auto moved = _join(new_dir, std::filesystem::path(nts).filename().string());
            if(!before.is_null() && !_has_all(recorded_stretches(moved), before.value()))
                throw std::runtime_error("The recording doesn't work in the new folder, so everything was put back: " + moved);
        }
        if(!new_nts_path.empty())
            camera.record_file_path.set_value(new_nts_path);
        if(!new_mdb_path.empty())
            camera.motion_detection_file_path.set_value(new_mdb_path);
        save(camera);
    }, try_rename);

    // Somebody who was reading while the files were moved has left SQLite's sidecars in the old folder.
    for(const auto& m : moves)
        if(m.first != m.second && !r_fs::file_exists(m.first))
            _remove_sidecars(m.first);
    return true;
}

void r_vss::save_moved_camera(r_devices& devices, const r_camera& before, const r_camera& moved)
{
    if(!devices.set_camera_files(before, moved))
        throw std::runtime_error("The camera was removed or its recording was changed during the move, so everything was put back.");
}

// Ended before anything was changed. Not an error: the dialogs just close.
static void _ended_unchanged(r_storage_op& op)
{
    op.set_status("Cancelled. Recording will resume.");
    op.cancel_requested = false;
    op.done = true;
    op.running = false;
}

bool r_vss::wait_for_recording_to_end(r_storage_op& op, const function<bool(chrono::milliseconds, const function<bool()>&)>& suspend, chrono::milliseconds wait)
{
    op.set_status("Waiting for this camera's recording to finish. The change then goes on by itself. This camera isn't recording until then.");
    bool ended = false;
    {
        struct waiting
        {
            r_storage_op& op;
            explicit waiting(r_storage_op& o) : op(o) { op.waiting = true; }
            ~waiting() { op.waiting = false; }
        } now(op);
        ended = suspend(wait, [&op]() { return op.cancel_requested.load(); });
    }
    // Looked at once it no longer waits: a cancel asked for while it did counts, also in the moment the recording ended.
    if(op.cancel_requested)
    {
        _ended_unchanged(op);
        return false;
    }
    if(!ended)
        throw std::runtime_error("This camera's recording didn't finish, so its files weren't changed. Restart Revere, then try again.");
    op.set_status("");
    return true;
}

// wait_for_recording_to_end() with this keeper: true with the camera suspended. `suspended` says so from that moment on:
// whoever catches an error then resumes it, or no other operation could have the camera. The wait can take minutes, so this one
// goes on with the camera as it's saved by then: what was changed meanwhile isn't undone when it saves the camera. What it
// asked before the wait, it asks again after it: a file or another camera may be in the way by then.
static bool _suspend(r_stream_keeper& stream_keeper, r_devices& devices, r_camera& camera, r_storage_op& op, bool& suspended)
{
    bool go_on = wait_for_recording_to_end(op, [&](chrono::milliseconds wait, const function<bool()>& give_up) {
        return suspended = stream_keeper.suspend(camera.id, wait, give_up);
    });
    if(go_on)
    {
        auto now = devices.get_camera_by_id(camera.id);
        // Removed meanwhile: saving it would bring it back, with new files.
        go_on = !now.is_null() && now.value().state == camera.state;
        if(go_on)
            camera = now.value();
        else _ended_unchanged(op);
    }
    if(!go_on && suspended)
        stream_keeper.resume(camera.id);
    return go_on;
}

void r_vss::storage_move(const string& top_dir, r_stream_keeper& stream_keeper, r_devices& devices, r_camera camera, const string& new_dir, r_storage_op& op)
{
    bool suspended = false;
    try
    {
        // Conflicts, before anything is touched.
        bool with_ring = false;
        auto check = [&]() {
            if(!camera.record_file_path.is_null() && _kept_elsewhere(storage_path(top_dir, camera.record_file_path.value())))
                throw std::runtime_error("This camera's recordings can't be moved, because of the name of their file or folder. Nothing was changed, and recording goes on as before.");
            _refuse_folder_name(new_dir);
            with_ring = !_ring_is_a_recording(top_dir, _entries_unless_shared(top_dir, devices, camera), camera);
            for(auto& [src, fn] : _storage_file_pairs(top_dir, camera, with_ring))
            {
                auto dst = _join(new_dir, fn);
                if(std::filesystem::exists(dst) && src != dst && !_stray_sidecar(dst))
                    R_THROW(("Destination file already exists: %s\nRemove it first or choose a different directory.", dst.c_str()));
            }
            // Its smaller stream may have no file yet to be in that list.
            _refuse_anothers_ring(top_dir, camera, new_dir);
        };
        stream_keeper.refuse_suspended(camera.id);   // first: what the other one has moved so far would be in the way
        check();

        // Before the first file is there; and again once they all are, for what a person is told about the folder.
        stream_keeper.keep_folder_private(new_dir);

        if(!_suspend(stream_keeper, devices, camera, op, suspended))
            return;
        check();

        if(!move_camera_files(top_dir, camera, new_dir, with_ring, op, [&](const r_camera& moved) { save_moved_camera(devices, camera, moved); }))
        {
            op.set_status("No storage files found.");
            op.progress = 1.f;
            op.done = true;
            op.running = false;
            stream_keeper.resume(camera.id);
            return;
        }

        stream_keeper.keep_folder_private(new_dir);
        R_LOG_INFO("Moved the recordings of camera %s from %s to %s.", camera.id.c_str(),
                   camera.record_file_path.is_null() ? "?" : std::filesystem::path(storage_path(top_dir, camera.record_file_path.value())).parent_path().string().c_str(), new_dir.c_str());
        op.set_status("Move complete. Recording will resume.");
        op.progress = 1.f;
        op.done = true;
        op.running = false;
        stream_keeper.resume(camera.id);
    }
    catch(const std::exception& e)
    {
        // move_storage_files has put back every file it moved (logging any it
        // couldn't), so the camera's saved paths still name its files.
        if(op.cancel_requested)
        {
            op.set_status("Move cancelled. Recording will resume.");
            op.cancel_requested = false;
        }
        else
        {
            op.set_status(string("Error: ") + e.what());
            op.error = true;
        }
        op.done = true;
        op.running = false;
        if(suspended)
            stream_keeper.resume(camera.id);
    }
}

static bool _allocate_picture_file(const string& nts_path, const string& path, uint32_t blocks, const char* what) noexcept
{
    try
    {
        if(nts_path.empty() || blocks == 0)
            return false;
        r_thumb_storage_file::allocate(path, blocks);
        return true;
    }
    catch(const std::exception& e)
    {
        R_LOG_WARNING("%s: none made with %s: %s", what, nts_path.c_str(), e.what());
    }
    catch(...)
    {
        R_LOG_WARNING("%s: none made with %s", what, nts_path.c_str());
    }
    return false;
}

namespace
{
// Whether the index is more than the one page an empty one has, in the file or still in its -wal. Told by the sizes alone, so
// for an index that may be in use: r_db has a SQLite of its own beside nanots's, and the two don't see each other's locks. On
// Linux and macOS SQLite's locks are the process's, so the second to open a database takes itself for the first and empties the
// shared memory (-shm) that the other one is reading, and deletes it and the -wal when it closes.
bool _more_than_empty(const string& db_path) noexcept
{
    std::error_code no_db, no_wal;
    const auto db = std::filesystem::file_size(db_path, no_db);
    const auto wal = std::filesystem::file_size(db_path + "-wal", no_wal);
    return !no_db && (db > 4096 || (!no_wal && wal > 0));
}

// Whether the index has any tables: opening a recording whose index is gone makes an empty one. Not for an index that anything
// else may have open (_more_than_empty).
bool _has_tables(const string& db_path)
{
    if(!r_fs::file_exists(db_path))
        return false;
    r_db::r_sqlite_conn db(db_path, true, false);   // closed as a writer: a reader leaves SQLite's sidecars behind
    return !db.exec("SELECT name FROM sqlite_master LIMIT 1;").empty();
}

int64_t _index_number(const string& db_path, const string& what)
{
    r_db::r_sqlite_conn db(db_path, true, false);
    const auto n = r_db::to_scalar(db.exec("SELECT " + what + " AS n FROM segment_blocks;"));
    return n.is_null() ? 0 : r_string_utils::s_to_int64(n.value());
}

// Whether the index beside the recording is that recording's: its newest picture is found with it. Each frame is marked
// with the block it was written to, which the index has to name.
bool _index_fits(const string& nts_path) noexcept
{
    try
    {
        r_storage_file_reader reader(nts_path);
        const auto newest = reader.last_ts();
        return !newest.is_null() && !reader.query_key(R_STORAGE_MEDIA_TYPE_VIDEO, newest.value()).empty();
    }
    catch(const std::exception&) {}
    return false;
}

void _remove_quietly(const vector<string>& files)
{
    for(const auto& f : files)
    {
        std::error_code ec;
        std::filesystem::remove(f, ec);
    }
}

bool _bring_back_index(const string& nts_path, const vector<string>& folders)
{
    namespace fs = std::filesystem;
    const auto files = r_storage::recording_index_files(nts_path);
    const auto& index = files.front();
    if(!r_fs::file_exists(nts_path) || _more_than_empty(index) || _has_tables(index))
        return false;

    // Those left behind, the one written to last first. One with a recording beside it is that recording's.
    vector<pair<int64_t, string>> found;
    for(const auto& folder : folders)
    {
        const auto old_nts = _join(folder, fs::path(nts_path).filename().string());
        const auto old_index = r_storage::recording_index_files(old_nts).front();
        try
        {
            if(!_same_file(old_index, index) && !r_fs::file_exists(old_nts) && _has_tables(old_index))
                found.push_back({_index_number(old_index, "MAX(id)"), old_index});
        }
        catch(const std::exception& e) { R_LOG_WARNING("Couldn't read %s: %s", old_index.c_str(), e.what()); }
    }
    std::sort(found.rbegin(), found.rend());

    for(const auto& f : found)
    {
        const auto& old_index = f.second;
        const auto old_files = r_storage::recording_index_files(_join(fs::path(old_index).parent_path().string(), fs::path(nts_path).filename().string()));
        // Copied whole under another name first: a copy cut short is never taken for an index.
        const auto part = index + ".part";
        std::error_code ec;
        if(r_fs::file_exists(old_files[2]))
            r_db::r_sqlite_conn(old_index, true, true).exec("PRAGMA wal_checkpoint(TRUNCATE);");
        fs::copy_file(old_index, part, fs::copy_options::overwrite_existing, ec);
        if(ec)
        {
            R_LOG_WARNING("Couldn't bring back %s: %s", old_index.c_str(), ec.message().c_str());
            _remove_quietly({part});
            continue;
        }
        _remove_quietly(files);
        fs::rename(part, index, ec);
        if(!ec && _index_fits(nts_path) && !recorded_stretches(nts_path).is_null())
        {
            R_LOG_INFO("Brought back the index of %s from %s, where a move had left it.", nts_path.c_str(), old_index.c_str());
            _remove_quietly(old_files);
            return true;
        }
        _remove_quietly(files);
        _remove_quietly({part});
    }
    R_LOG_WARNING("%s is missing, so %s can't be recorded to or played. If these recordings were moved here, close Revere, copy %s from the old folder to this one, and start Revere again.",
                  index.c_str(), fs::path(nts_path).filename().string().c_str(), fs::path(index).filename().string().c_str());
    return false;
}
}

bool r_vss::ring_index_is_anothers(const string& ring_path)
{
    const auto ring = recording_file(ring_path);
    const auto index = r_storage::recording_index_files(ring).front();
    try
    {
        if(r_fs::file_exists(ring) || !_has_tables(index))
            return false;
        // nanots lists every block of the recording it belongs to.
        r_db::r_sqlite_conn db(index, true, false);
        const auto n = r_db::to_scalar(db.exec("SELECT COUNT(*) AS n FROM blocks;"));
        return n.is_null() || r_string_utils::s_to_int64(n.value()) != (int64_t)SUBSTREAM_RING_BLOCKS;
    }
    catch(const std::exception& e) { R_LOG_WARNING("Couldn't read %s: %s", index.c_str(), e.what()); }
    return true;
}

r_nullable<vector<r_storage_stretch>> r_vss::recorded_stretches(const string& nts_path)
{
    try
    {
        // Read with nanots, as by everything else that may be reading this recording now (_more_than_empty).
        if(!r_fs::file_exists(nts_path) || !_more_than_empty(r_storage::recording_index_files(nts_path).front()))
            return r_nullable<vector<r_storage_stretch>>();
        r_storage_file opened(nts_path);   // closed last, as a writer: a reader leaves SQLite's sidecars behind
        return r_nullable<vector<r_storage_stretch>>(r_storage_file_reader(nts_path).all_stretches());
    }
    catch(const std::exception& e)
    {
        R_LOG_WARNING("%s can't be recorded to: %s", nts_path.c_str(), e.what());
    }
    return r_nullable<vector<r_storage_stretch>>();
}

size_t r_vss::bring_back_indexes(const string& top_dir, const vector<r_camera>& all) noexcept
{
    size_t n = 0;
    try
    {
        vector<string> folders{top_dir + PATH_SLASH + "video"};
        for(const auto& c : all)
            for(const auto* f : {&c.record_file_path, &c.motion_detection_file_path})
                if(!f->is_null() && !f->value().empty())
                    folders.push_back(std::filesystem::path(storage_path(top_dir, f->value())).parent_path().string());
        std::sort(folders.begin(), folders.end());
        folders.erase(std::unique(folders.begin(), folders.end()), folders.end());

        for(const auto& c : all)
        {
            if(c.state != "assigned" || c.record_file_path.is_null() || c.record_file_path.value().empty())
                continue;
            const auto nts = storage_path(top_dir, c.record_file_path.value());
            for(const auto& f : {nts, substream_ring_path(nts)})
            {
                try { n += _bring_back_index(f, folders) ? 1 : 0; }
                catch(const std::exception& e) { R_LOG_WARNING("Couldn't look for the index of %s: %s", f.c_str(), e.what()); }
            }
        }
    }
    catch(const std::exception& e) { R_LOG_WARNING("Couldn't look for the recordings' indexes: %s", e.what()); }
    return n;
}

bool r_vss::allocate_camera_strip(const string& nts_path, uint32_t blocks) noexcept
{
    return _allocate_picture_file(nts_path, thumb_file_path(nts_path), blocks, "thumbnail strips");
}

bool r_vss::allocate_camera_event_pictures(const string& nts_path, uint32_t blocks) noexcept
{
    return _allocate_picture_file(nts_path, event_pictures_file_path(nts_path), blocks, "event pictures");
}

bool r_vss::allocate_camera_pictures(const string& nts_path, double days, bool motion_detection) noexcept
{
    const bool strip = allocate_camera_strip(nts_path, thumb_blocks_for_days(days));
    const bool events = !motion_detection || allocate_camera_event_pictures(nts_path, event_picture_blocks_for_days(days));
    return strip && events;
}

void r_vss::storage_reset(const string& top_dir, r_stream_keeper& stream_keeper, r_devices& devices, r_camera camera, const string& new_dir, r_storage_op& op)
{
    bool suspended = false;
    try
    {
        vector<r_camera> all;
        string target_dir;
        bool same_place = false;
        auto check = [&]() {
            all = _entries_unless_shared(top_dir, devices, camera);

            // Compute target directory
            target_dir = new_dir;
            if(target_dir.empty() && !camera.record_file_path.is_null())
                target_dir = std::filesystem::path(storage_path(top_dir, camera.record_file_path.value())).parent_path().string();
            if(target_dir.empty())
            {
                target_dir = top_dir + PATH_SLASH + "video";
                r_fs::mkdir_p(target_dir);
            }

            // Making a recording file empties one that is there, so a name in the new folder that isn't this camera's own
            // stops it before anything is deleted.
            for(const auto& f : _file_names(top_dir, camera))
            {
                auto dst = _join(target_dir, std::filesystem::path(f).filename().string());
                if(r_fs::file_exists(dst) && !_same_file(dst, f))
                    throw std::runtime_error("Destination file already exists: " + dst + "\nRemove it first or choose a different directory.");
            }
            // The file the recording will really be in, when its name doesn't end in .nts.
            const auto own_recording = _key_files(top_dir, camera).recording;
            const auto new_recording = own_recording.empty() ? string() :
                recording_file(_join(target_dir, std::filesystem::path(storage_path(top_dir, camera.record_file_path.value())).filename().string()));
            same_place = _same_file(new_recording, own_recording);
            _refuse_folder_name(target_dir);
            _refuse_file_name(new_recording);
            if(!new_recording.empty() && !same_place)
                for(const auto& f : _with_index(new_recording))
                    if(r_fs::file_exists(f))
                        throw std::runtime_error("Destination file already exists: " + f + "\nRemove it first or choose a different directory.");
            _refuse_anothers_ring(top_dir, camera, target_dir);
        };
        stream_keeper.refuse_suspended(camera.id);
        check();

        if(!_suspend(stream_keeper, devices, camera, op, suspended))
            return;
        check();

        // The strip and the event pictures it has are made again at the same sizes, as the recording is.
        uint32_t strip_blocks = 0;
        uint32_t event_blocks = 0;
        if(!camera.record_file_path.is_null())
        {
            strip_blocks = thumb_blocks_of_file(thumb_file_path(storage_path(top_dir, camera.record_file_path.value())));
            event_blocks = thumb_blocks_of_file(event_pictures_file_path(storage_path(top_dir, camera.record_file_path.value())));
        }

        op.set_status("Deleting old storage files...");
        _delete_files(top_dir, camera, !_ring_is_a_recording(top_dir, all, camera));
        const auto stays = same_place ? string() : recording_stays_note(top_dir, camera);
        op.progress = 0.3f;

        string new_nts_path;
        string new_mdb_path;

        if(!camera.record_file_path.is_null())
            new_nts_path = _join(target_dir, std::filesystem::path(storage_path(top_dir, camera.record_file_path.value())).filename().string());
        if(!camera.motion_detection_file_path.is_null())
            new_mdb_path = _join(target_dir, std::filesystem::path(storage_path(top_dir, camera.motion_detection_file_path.value())).filename().string());

        op.set_status("Allocating new storage files...");

        if(!new_nts_path.empty() && !camera.n_record_file_blocks.is_null() && !camera.record_file_block_size.is_null())
        {
            r_storage_file::allocate(new_nts_path, camera.record_file_block_size.value(), camera.n_record_file_blocks.value(), same_place);
            if(strip_blocks > 0)
                allocate_camera_strip(new_nts_path, strip_blocks);
            if(event_blocks > 0)
                allocate_camera_event_pictures(new_nts_path, event_blocks);
        }
        op.progress = 0.7f;

        if(!new_mdb_path.empty())
            create_motion_files(new_mdb_path);
        op.progress = 0.9f;

        op.set_status("Updating database...");
        if(!new_nts_path.empty())
            camera.record_file_path.set_value(new_nts_path);
        if(!new_mdb_path.empty())
            camera.motion_detection_file_path.set_value(new_mdb_path);
        devices.save_camera(camera);

        stream_keeper.keep_folder_private(target_dir);

        op.set_status(stays.empty() ? "Reset complete. Recording will resume." : "Reset complete. Recording will resume. " + stays);
        op.progress = 1.f;
        op.done = true;
        op.running = false;
        stream_keeper.resume(camera.id);
    }
    catch(const std::exception& e)
    {
        op.set_status(string("Error: ") + e.what());
        op.error = true;
        op.running = false;
        if(suspended)
            stream_keeper.resume(camera.id);
    }
}

// Validates the file the way the recorder would (missing / truncated / bad
// magic all throw), takes block geometry from its header so retention math and
// any later reset use the real ring size, reuses a sibling .mdb if one exists
// (creates one otherwise when motion detection is on), then repoints the
// camera.
void r_vss::storage_locate(const string& top_dir, r_stream_keeper& stream_keeper, r_devices& devices, r_camera camera, const string& nts_path, r_storage_op& op)
{
    bool suspended = false;
    try
    {
        auto check = [&]() {
            for(const auto& c : devices.get_assigned_cameras())
            {
                if(c.id == camera.id)
                    continue;
                const auto theirs = _key_files(top_dir, c);
                if(_same_file(recording_file(nts_path), theirs.recording))
                    throw std::runtime_error("The camera " + _entry_label(c) + " records to that file. Choose this camera's own.");
                if(substream_on(c) && _same_file(recording_file(nts_path), theirs.ring))
                    throw std::runtime_error("The camera " + _entry_label(c) + " keeps its smaller stream in that file. Choose this camera's own.");
            }
        };
        stream_keeper.refuse_suspended(camera.id);
        check();

        if(!_suspend(stream_keeper, devices, camera, op, suspended))
            return;
        check();

        op.set_status("Checking recording file...");
        {
            // Throws r_not_found / generic on missing, truncated or non-nanots files.
            r_storage_file_reader reader(nts_path);
            (void)reader.last_ts();
        }
        op.progress = 0.4f;

        uint32_t block_size = 0, n_blocks = 0;
        if(!recording_file_geometry(nts_path, block_size, n_blocks) || block_size == 0)
            R_THROW(("%s does not look like a nanots recording file.", nts_path.c_str()));
        op.progress = 0.6f;

        auto dot = nts_path.find_last_of('.');
        auto mdb_path = (dot == string::npos) ? nts_path + ".mdb" : nts_path.substr(0, dot) + ".mdb";
        bool do_motion = !camera.do_motion_detection.is_null() && camera.do_motion_detection.value();
        if(do_motion && !r_fs::file_exists(mdb_path))
        {
            op.set_status("Creating motion files...");
            create_motion_files(mdb_path);
        }
        op.progress = 0.8f;

        op.set_status("Updating database...");
        camera.record_file_path.set_value(nts_path);
        camera.record_file_block_size.set_value(block_size);
        if(n_blocks > 0)
            camera.n_record_file_blocks.set_value(n_blocks);
        if(do_motion)
            camera.motion_detection_file_path.set_value(mdb_path);
        devices.save_camera(camera);

        op.set_status("Recording file attached. Recording will resume.");
        op.progress = 1.f;
        op.done = true;
        op.running = false;
        stream_keeper.resume(camera.id);
    }
    catch(const std::exception& e)
    {
        op.set_status(string("Error: ") + e.what());
        op.error = true;
        op.running = false;
        if(suspended)
            stream_keeper.resume(camera.id);
    }
}

void r_vss::storage_change_retention(const string& top_dir, r_stream_keeper& stream_keeper, r_devices& devices, r_camera camera, int64_t new_num_blocks, int64_t new_block_size, double retention_days, r_storage_op& op)
{
    bool suspended = false;
    try
    {
        if(new_num_blocks <= 0 || new_block_size <= 0)
            R_THROW(("Invalid retention size."));

        vector<r_camera> all;
        auto check = [&]() {
            all = _entries_unless_shared(top_dir, devices, camera);
            for(const auto& path : {camera.record_file_path, camera.motion_detection_file_path})
                if(!path.is_null())
                    _refuse_folder_name(std::filesystem::path(storage_path(top_dir, path.value())).parent_path().string());
            if(!camera.record_file_path.is_null())
                _refuse_file_name(recording_file(storage_path(top_dir, camera.record_file_path.value())));
        };
        stream_keeper.refuse_suspended(camera.id);
        check();

        if(!_suspend(stream_keeper, devices, camera, op, suspended))
            return;
        check();

        op.set_status("Deleting old recordings...");
        _delete_files(top_dir, camera, !_ring_is_a_recording(top_dir, all, camera));
        op.progress = 0.3f;

        string nts_path;
        string mdb_path;
        if(!camera.record_file_path.is_null())
            nts_path = storage_path(top_dir, camera.record_file_path.value());
        if(!camera.motion_detection_file_path.is_null())
            mdb_path = storage_path(top_dir, camera.motion_detection_file_path.value());

        op.set_status("Allocating new storage file...");
        if(!nts_path.empty())
        {
            r_storage_file::allocate(nts_path, new_block_size, new_num_blocks, true);   // the camera's own, no other's: asked above
            // Its picture files for the same days: the size the dialog showed was all of them together.
            allocate_camera_pictures(nts_path, retention_days, !camera.do_motion_detection.is_null() && camera.do_motion_detection.value());
        }
        op.progress = 0.7f;

        if(!mdb_path.empty())
            create_motion_files(mdb_path);
        op.progress = 0.9f;

        op.set_status("Updating database...");
        camera.n_record_file_blocks.set_value(new_num_blocks);
        camera.record_file_block_size.set_value(new_block_size);
        devices.save_camera(camera);

        op.set_status("Retention updated. Recording will resume.");
        op.progress = 1.f;
        op.done = true;
        op.running = false;
        stream_keeper.resume(camera.id);
    }
    catch(const std::exception& e)
    {
        op.set_status(string("Error: ") + e.what());
        op.error = true;
        op.running = false;
        if(suspended)
            stream_keeper.resume(camera.id);
    }
}
