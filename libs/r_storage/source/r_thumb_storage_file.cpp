#include "r_storage/r_thumb_storage_file.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_file.h"
#include <algorithm>
#include <chrono>
#include <climits>

using namespace r_utils;
using namespace r_storage;
using namespace std;

namespace
{
const char* const THUMB_STREAM = "thumb";
// nanots keeps a frame whole in one block, behind the block's and the frame's headers.
const size_t THUMB_FRAME_MAX = THUMB_BLOCK_SIZE - 4096;
}

string r_storage::thumb_file_path(const string& record_file_path)
{
    auto slash = record_file_path.find_last_of("/\\");
    auto dot = record_file_path.rfind('.');
    if(dot == string::npos || (slash != string::npos && dot < slash))
        return record_file_path + ".thumbs";
    return record_file_path.substr(0, dot) + ".thumbs";
}

vector<string> r_storage::thumb_file_siblings(const string& thumb_path)
{
    return {thumb_path, thumb_path + ".db", thumb_path + ".db-shm", thumb_path + ".db-wal"};
}

uint32_t r_storage::thumb_blocks_for_days(double days)
{
    if(!(days >= 1.0))
        days = 1.0;
    if(days > (double)THUMB_MAX_DAYS)
        days = (double)THUMB_MAX_DAYS;
    const double pictures = days * 86400.0 / (double)THUMB_INTERVAL_S;
    const double bytes = pictures * (double)THUMB_BUDGET_BYTES;
    const uint64_t blocks = (uint64_t)((bytes + (double)THUMB_BLOCK_SIZE - 1.0) / (double)THUMB_BLOCK_SIZE);
    return (uint32_t)(blocks < 2 ? 2 : blocks);
}

uint64_t r_storage::thumb_file_bytes(uint32_t blocks)
{
    // nanots keeps a 64 KiB header before its blocks.
    return 65536ULL + (uint64_t)blocks * THUMB_BLOCK_SIZE;
}

uint32_t r_storage::thumb_blocks_of_file(const string& thumb_path)
{
    if(!r_fs::file_exists(thumb_path))
        return 0;
    const uint64_t size = r_fs::file_size(thumb_path);
    return size > 65536ULL ? (uint32_t)((size - 65536ULL) / THUMB_BLOCK_SIZE) : 0;
}

bool r_storage::thumb_remove_files(const string& thumb_path)
{
    bool all = true;
    for(const auto& f : thumb_file_siblings(thumb_path))
    {
        try
        {
            if(r_fs::file_exists(f))
                r_fs::remove_file(f);
        }
        catch(const exception&)
        {
            all = false;
        }
        if(r_fs::file_exists(f))
            all = false;
    }
    return all;
}

bool r_storage::thumb_rename_files(const string& from_thumb_path, const string& to_thumb_path)
{
    const auto from = thumb_file_siblings(from_thumb_path);
    const auto to = thumb_file_siblings(to_thumb_path);
    // The catalog first and the strip itself last, stopping at the first that fails: a strip only has its name once
    // its catalog has, so whatever stops this in the middle leaves no strip under the new name with another's catalog.
    for(size_t n = from.size(); n > 0; --n)
    {
        const size_t i = n - 1;
        try
        {
            // What isn't there to rename leaves nothing of that name behind either: a catalog's journal from an older
            // strip would be read as the new one's.
            if(r_fs::file_exists(from[i]))
                r_fs::atomic_rename_file(from[i], to[i]);
            else if(r_fs::file_exists(to[i]))
                r_fs::remove_file(to[i]);
        }
        catch(const exception&)
        {
            return false;
        }
    }
    return r_fs::file_exists(to_thumb_path);
}

void r_thumb_storage_file::allocate(const string& thumb_path, uint32_t blocks)
{
    if(r_fs::file_exists(thumb_path))
        return;
    nanots_writer::allocate(thumb_path, THUMB_BLOCK_SIZE, blocks < 2 ? 2 : blocks);
}

r_thumb_storage_file::r_thumb_storage_file(const string& thumb_path) :
    _path(thumb_path)
{
    if(!r_fs::file_exists(thumb_path))
        R_THROW(("No thumbnail strip at %s.", thumb_path.c_str()));
    // Its newest picture, if it is a recent one: a strip opened again after a restart goes on after it. Only the last
    // few minutes are read, not the whole strip.
    try
    {
        const int64_t now_ms = chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
        nanots_reader reader(thumb_path);
        reader.read(THUMB_STREAM, now_ms - THUMB_OPEN_LOOKBACK_MS, NANOTS_SEC_KEY_UNSET, LLONG_MAX, INT64_MAX,
            [&](const uint8_t*, size_t, uint32_t, int64_t timestamp, int64_t, int64_t, const string&) {
                if(timestamp > _last_ts)
                    _last_ts = timestamp;
            });
    }
    catch(const nanots_exception&)
    {
        // nothing in it yet
    }
    _writer = make_unique<nanots_writer>(thumb_path, true);
    _ctx = make_unique<write_context>(_writer->create_write_context(THUMB_STREAM, ""));
}

r_thumb_storage_file::~r_thumb_storage_file() noexcept
{
}

bool r_thumb_storage_file::write(int64_t ts_ms, const uint8_t* jpeg, size_t size)
{
    if(jpeg == nullptr || size == 0 || size > THUMB_FRAME_MAX)
        return false;
    lock_guard<mutex> g(_lock);
    if(ts_ms <= _last_ts)
        return false;
    try
    {
        _writer->write(*_ctx, jpeg, size, 0, ts_ms);
    }
    catch(const nanots_exception&)
    {
        // The file wouldn't take it (its times must go forward): not kept.
        return false;
    }
    _last_ts = ts_ms;
    return true;
}

int64_t r_thumb_storage_file::last_ts() const
{
    lock_guard<mutex> g(_lock);
    return _last_ts;
}

vector<r_thumbnail> r_storage::read_thumbnails(const string& thumb_path, int64_t start_ms, int64_t end_ms, int64_t every_ms, size_t max_count)
{
    vector<r_thumbnail> out;
    if(end_ms < start_ms || max_count == 0 || !r_fs::file_exists(thumb_path))
        return out;
    try
    {
        // Only where the strip has pictures: from its oldest one, to no later than now. A span asked from long before (or
        // to long after) is not walked for nothing.
        const int64_t oldest = thumb_oldest_ts(thumb_path);
        if(oldest == 0)
            return out;
        if(start_ms < oldest)
            start_ms = oldest;
        const int64_t now_ms = chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
        if(end_ms > now_ms + 86400000LL)
            end_ms = now_ms + 86400000LL;
        if(end_ms < start_ms)
            return out;

        nanots_reader reader(thumb_path);
        int64_t last_kept = LLONG_MIN;
        // A step of the span at a time: a read that has its fill stops, and doesn't walk the rest of a long span. A
        // thinned read takes longer steps, as it keeps fewer pictures of each.
        const int64_t step = max<int64_t>(THUMB_READ_STEP_MS, every_ms * 64);
        for(int64_t from = start_ms; from <= end_ms && out.size() < max_count;)
        {
            const int64_t to = (end_ms - from > step) ? from + step - 1 : end_ms;
            try
            {
                reader.read(THUMB_STREAM, from, NANOTS_SEC_KEY_UNSET, to, INT64_MAX,
                    [&](const uint8_t* data, size_t size, uint32_t, int64_t timestamp, int64_t, int64_t, const string&) {
                        if(out.size() >= max_count || timestamp < from || timestamp > to)
                            return;
                        if(every_ms > 0 && last_kept != LLONG_MIN && timestamp - last_kept < every_ms)
                            return;
                        last_kept = timestamp;
                        r_thumbnail t;
                        t.ts_ms = timestamp;
                        t.jpeg.assign(data, data + size);
                        out.push_back(std::move(t));
                    });
            }
            catch(const nanots_exception&)
            {
                // nothing in this step
            }
            if(to == end_ms)
                break;
            from = to + 1;
        }
    }
    catch(const nanots_exception&)
    {
        // no such stream yet
    }
    return out;
}

int64_t r_storage::thumb_oldest_ts(const string& thumb_path)
{
    if(!r_fs::file_exists(thumb_path))
        return 0;
    try
    {
        // From the file's own index of its blocks: nothing of the pictures is read.
        nanots_reader reader(thumb_path);
        auto segments = reader.query_contiguous_segments(THUMB_STREAM, 0, NANOTS_SEC_KEY_UNSET, LLONG_MAX, INT64_MAX);
        int64_t oldest = 0;
        for(const auto& seg : segments)
            if(seg.start_timestamp > 0 && (oldest == 0 || seg.start_timestamp < oldest))
                oldest = seg.start_timestamp;
        return oldest;
    }
    catch(const nanots_exception&)
    {
        return 0;
    }
}

vector<uint8_t> r_storage::pack_thumbnails(const vector<r_thumbnail>& pictures)
{
    size_t total = 0;
    for(const auto& p : pictures)
        total += 12 + p.jpeg.size();
    vector<uint8_t> out;
    out.reserve(total);
    for(const auto& p : pictures)
    {
        const uint64_t ts = (uint64_t)p.ts_ms;
        for(int shift = 56; shift >= 0; shift -= 8)
            out.push_back((uint8_t)(ts >> shift));
        const uint32_t n = (uint32_t)p.jpeg.size();
        for(int shift = 24; shift >= 0; shift -= 8)
            out.push_back((uint8_t)(n >> shift));
        out.insert(out.end(), p.jpeg.begin(), p.jpeg.end());
    }
    return out;
}

vector<r_thumbnail> r_storage::unpack_thumbnails(const uint8_t* data, size_t size)
{
    vector<r_thumbnail> out;
    size_t at = 0;
    while(data != nullptr && at + 12 <= size)
    {
        uint64_t ts = 0;
        for(int i = 0; i < 8; ++i)
            ts = (ts << 8) | data[at + i];
        uint32_t n = 0;
        for(int i = 0; i < 4; ++i)
            n = (n << 8) | data[at + 8 + i];
        at += 12;
        if(n > size - at)
            break;
        r_thumbnail t;
        t.ts_ms = (int64_t)ts;
        t.jpeg.assign(data + at, data + at + n);
        out.push_back(std::move(t));
        at += n;
    }
    return out;
}
