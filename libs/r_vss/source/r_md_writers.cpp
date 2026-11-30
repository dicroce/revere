#include "r_vss/r_md_writers.h"

using namespace r_vss;
using namespace r_storage;
using namespace std;

shared_ptr<r_md_storage_file> r_md_writers::get(const string& camera_id, const string& record_file_path)
{
    lock_guard<mutex> g(_lock);
    auto it = _writers.find(camera_id);
    if(it != _writers.end() && it->second.record_file_path == record_file_path)
        return it->second.writer;

    // A different file, or none yet. The old writer, if any, closes once the context still holding it is gone.
    auto writer = make_shared<r_md_storage_file>(record_file_path);
    _writers[camera_id] = entry{record_file_path, writer};
    return writer;
}

void r_md_writers::release(const string& camera_id)
{
    lock_guard<mutex> g(_lock);
    _writers.erase(camera_id);
}

void r_md_writers::release_except(const set<string>& camera_ids)
{
    lock_guard<mutex> g(_lock);
    for(auto it = _writers.begin(); it != _writers.end();)
    {
        if(camera_ids.count(it->first) == 0)
            it = _writers.erase(it);
        else
            ++it;
    }
}

void r_md_writers::clear()
{
    lock_guard<mutex> g(_lock);
    _writers.clear();
}

size_t r_md_writers::size() const
{
    lock_guard<mutex> g(_lock);
    return _writers.size();
}
