#include "r_storage/r_thumb_storage_file.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_file.h"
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

uint32_t r_storage::thumb_max_blocks(int64_t days)
{
    if(days < 1)
        days = 1;
    const int64_t pictures = days * 86400 / THUMB_INTERVAL_S;
    const int64_t bytes = pictures * (int64_t)THUMB_BUDGET_BYTES;
    const int64_t blocks = (bytes + THUMB_BLOCK_SIZE - 1) / THUMB_BLOCK_SIZE;
    return (uint32_t)(blocks < 2 ? 2 : blocks);
}

void r_thumb_storage_file::create(const string& thumb_path)
{
    if(r_fs::file_exists(thumb_path))
        return;
    nanots_writer::allocate_growable(thumb_path, THUMB_BLOCK_SIZE, thumb_max_blocks());
}

void r_thumb_storage_file::free_before(const string& thumb_path, int64_t ts_ms)
{
    if(ts_ms <= 0 || !r_fs::file_exists(thumb_path))
        return;
    nanots_writer::free_blocks(thumb_path, THUMB_STREAM, 0, NANOTS_SEC_KEY_UNSET, ts_ms - 1, INT64_MAX);
}

r_thumb_storage_file::r_thumb_storage_file(const string& thumb_path) :
    _path(thumb_path)
{
    create(thumb_path);
    // What it already holds: a strip opened again goes on after its newest picture.
    try
    {
        nanots_reader reader(thumb_path);
        reader.read(THUMB_STREAM, 0, NANOTS_SEC_KEY_UNSET, LLONG_MAX, INT64_MAX,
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
    _writer->write(*_ctx, jpeg, size, 0, ts_ms);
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
        nanots_reader reader(thumb_path);
        int64_t last_kept = LLONG_MIN;
        reader.read(THUMB_STREAM, start_ms, NANOTS_SEC_KEY_UNSET, end_ms, INT64_MAX,
            [&](const uint8_t* data, size_t size, uint32_t, int64_t timestamp, int64_t, int64_t, const string&) {
                if(out.size() >= max_count || timestamp < start_ms || timestamp > end_ms)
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
        // no such stream yet, or nothing in the span
    }
    return out;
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
