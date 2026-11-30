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
    if(it != _writers.end())
        _forget(camera_id, it->second.writer);
    auto writer = make_shared<r_md_storage_file>(record_file_path);
    _writers[camera_id] = entry{record_file_path, writer};
    return writer;
}

void r_md_writers::release(const string& camera_id)
{
    lock_guard<mutex> g(_lock);
    auto it = _writers.find(camera_id);
    if(it == _writers.end())
        return;
    _forget(camera_id, it->second.writer);
    _writers.erase(it);
}

void r_md_writers::release_except(const set<string>& camera_ids)
{
    lock_guard<mutex> g(_lock);
    for(auto it = _writers.begin(); it != _writers.end();)
    {
        if(camera_ids.count(it->first) == 0)
        {
            _forget(it->first, it->second.writer);
            it = _writers.erase(it);
        }
        else
            ++it;
    }
}

bool r_md_writers::open(const string& camera_id)
{
    lock_guard<mutex> g(_lock);
    if(_writers.count(camera_id) > 0)
        return true;
    auto range = _released.equal_range(camera_id);
    for(auto it = range.first; it != range.second;)
    {
        if(it->second.expired())
            it = _released.erase(it);
        else
            return true;
    }
    return false;
}

void r_md_writers::clear()
{
    lock_guard<mutex> g(_lock);
    _writers.clear();
    _released.clear();
}

void r_md_writers::_forget(const string& camera_id, const shared_ptr<r_md_storage_file>& writer)
{
    // Called under _lock. Ones already closed go first, so this doesn't grow with every reconnect.
    for(auto it = _released.begin(); it != _released.end();)
        it = it->second.expired() ? _released.erase(it) : next(it);
    _released.emplace(camera_id, writer);
}

size_t r_md_writers::size() const
{
    lock_guard<mutex> g(_lock);
    return _writers.size();
}
