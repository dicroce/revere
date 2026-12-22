#include "r_vss/r_recording_access.h"
#include "r_vss/r_storage_ops.h"
#include "r_storage/r_thumb_storage_file.h"
#include "r_utils/r_file_access.h"
#include "r_utils/r_logger.h"
#include <filesystem>
#include <system_error>

using namespace r_utils;
using namespace r_disco;
using namespace r_vss;
using namespace std;
namespace fs = std::filesystem;

namespace
{
struct folder_contents
{
    vector<string> recordings;
    bool others = false;   // there is something else in it, or it couldn't all be read
};
}

// What a disk or a desktop puts in a folder by itself.
static bool _of_the_system(const string& name)
{
    for(const char* n : {"lost+found", "System Volume Information", "$RECYCLE.BIN", "desktop.ini", "Thumbs.db", ".DS_Store",
                         ".Spotlight-V100", ".fseventsd", ".Trashes", ".TemporaryItems", ".DocumentRevisions-V100"})
        if(name == n)
            return true;
    return name.rfind(".Trash-", 0) == 0;
}

static string _in(const string& dir, const string& name)
{
    return (fs::u8path(dir) / fs::u8path(name)).u8string();
}

// Names and paths are UTF-8, as the recording files are opened, not the code page Windows is set to.
// The files named as Revere names a camera's: after a recording (.nts) or motion file (.mdb) that is there too.
static folder_contents _contents(const string& dir)
{
    folder_contents c;
    map<string, bool> names;   // whether it is a camera's
    set<string> stems;
    error_code ec;
    fs::directory_iterator it(fs::u8path(dir), ec);
    for(; !ec && it != fs::directory_iterator(); it.increment(ec))
    {
        string name, stem, ext;
        try
        {
            name = it->path().filename().u8string();
            stem = it->path().stem().u8string();
            ext = it->path().extension().u8string();
        }
        catch(const exception&)
        {
            // Windows allows names that aren't text; Revere makes none.
            c.others = true;
            continue;
        }
        if(_of_the_system(name))
            continue;
        error_code type;
        if(!it->is_regular_file(type))
        {
            c.others = true;
            continue;
        }
        names[name] = false;
        if(ext == ".nts" || ext == ".mdb")
            stems.insert(stem);
    }
    if(ec)
        c.others = true;

    auto claim = [&](const string& name) {
        auto found = names.find(name);
        if(found != names.end())
            found->second = true;
    };
    for(const auto& stem : stems)
    {
        for(const char* ext : {".nts", ".mdb", ".db", ".db-shm", ".db-wal", ".db-journal", ".mdnts", ".mdnts.db", ".mdnts.db-shm", ".mdnts.db-wal", ".mdnts.db-journal"})
            claim(stem + ext);
        for(const auto& f : r_storage::camera_picture_files(_in(dir, stem + ".nts")))
            claim(fs::u8path(f).filename().u8string());
    }
    for(const auto& [name, camera] : names)
    {
        if(camera)
            c.recordings.push_back(_in(dir, name));
        else c.others = true;
    }
    return c;
}

// The service recording in a person's own folder, as in their home folder: only they can get to it, and the files stay
// open to them.
static bool _in_a_persons_own(const string& dir)
{
    return !r_file_access::ours(dir) && !r_file_access::reachable(dir);
}

string r_vss::keep_recordings_private(const string& dir)
{
    error_code ec;
    if(dir.empty() || !fs::is_directory(fs::u8path(dir), ec))
        return string();
    if(r_file_access::on_a_network_drive(dir))
        return "These recordings are on a network drive. The computer that shares it decides who else can open them.";
    if(_in_a_persons_own(dir))
        return string();

    const auto contents = _contents(dir);
    const auto folder = r_file_access::who_else(dir);
    bool by_disk = false;
    if(folder != r_file_access::others::on_purpose)
    {
        size_t changed = 0;
        // Whether it stays open to others because this account may not change it.
        auto keep = [&](const string& path) {
            if(r_file_access::who_else(path) != r_file_access::others::by_default)
                return false;
            const auto kept = r_file_access::make_private(path);
            if(kept == r_file_access::kept::yes)
                ++changed;
            by_disk = by_disk || kept == r_file_access::kept::not_by_the_disk;
            return kept == r_file_access::kept::refused;
        };
        bool folder_refused = false;
        // The folder first: on Windows it hands its access down to the files. Never a whole drive.
        if(!contents.others && !fs::u8path(dir).relative_path().empty())
            folder_refused = keep(dir);
        for(const auto& f : contents.recordings)
            keep(f);
        if(changed > 0)
            R_LOG_INFO("Recordings in %s are now kept to the account Revere runs as.%s", dir.c_str(),
                       folder_refused ? " The folder is another account's, so each new file is closed at the next look." : "");
    }

    if(!r_file_access::reachable(dir))
        return string();
    bool open = false, shared = folder == r_file_access::others::on_purpose;
    for(const auto& f : contents.recordings)
    {
        const auto who = r_file_access::who_else(f);
        open = open || who != r_file_access::others::none;
        shared = shared || who == r_file_access::others::on_purpose;
    }
    if(open && shared)
        return "Other accounts on this computer can open these recordings, because their folder is shared. Revere leaves a shared folder as it is.";
    if(open && by_disk)
        return "Other accounts on this computer can open these recordings: the disk they are on can't keep files to one account. To keep them to yours, move them to another disk.";
    if(open)
        return "Other accounts on this computer can open these recordings. Revere may not change that, because the files belong to another account.";
    if(!contents.recordings.empty() && r_file_access::anyone_deletes_in(dir))
        return "Other accounts on this computer can delete these recordings, because everyone may change what is in their folder.";
    return string();
}

void r_vss::keep_new_recording_private(const string& path)
{
    const auto dir = fs::u8path(path).parent_path().u8string();
    if(r_file_access::on_a_network_drive(dir) || _in_a_persons_own(dir) || r_file_access::who_else(dir) == r_file_access::others::on_purpose)
        return;
    if(r_file_access::who_else(path) == r_file_access::others::by_default)
        r_file_access::make_private(path);
}

string r_vss::recording_folder(const string& top_dir, const string& file_path)
{
    return fs::u8path(storage_path(top_dir, file_path)).parent_path().u8string();
}

set<string> r_vss::recording_folders(const string& top_dir, const vector<r_camera>& cameras)
{
    set<string> dirs{(fs::u8path(top_dir) / "video").u8string()};
    for(const auto& c : cameras)
        for(const auto* f : {&c.record_file_path, &c.motion_detection_file_path})
            if(!f->is_null() && !f->value().empty())
                dirs.insert(recording_folder(top_dir, f->value()));
    return dirs;
}

void r_recording_access::tend(const set<string>& dirs)
{
    for(const auto& dir : dirs)
    {
        string found;
        try
        {
            found = keep_recordings_private(dir);
        }
        catch(const exception& e)
        {
            // One folder that can't be looked at doesn't keep the others from it, nor a move from finishing.
            R_LOG_WARNING("Couldn't look at who may open the recordings in %s: %s", dir.c_str(), e.what());
            continue;
        }
        lock_guard<mutex> g(_lock);
        auto& last = _notes[dir];
        if(last != found && !found.empty())
            R_LOG_WARNING("%s: %s", dir.c_str(), found.c_str());
        last = found;
    }
}

string r_recording_access::note(const string& dir) const
{
    lock_guard<mutex> g(_lock);
    auto it = _notes.find(dir);
    return it == _notes.end() ? string() : it->second;
}
