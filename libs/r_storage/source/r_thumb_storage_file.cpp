#include "r_storage/r_thumb_storage_file.h"
#include "r_storage/r_nanots_read.h"
#include <cstring>
#include "r_utils/r_exception.h"
#include "r_utils/r_file.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/3rdparty/json/json.h"
#include <algorithm>
#include <chrono>
#include <climits>

using namespace r_utils;
using namespace r_storage;
using namespace std;

namespace
{

// A strip file there, and at least as long as its header. nanots maps the header whole, and on Windows a file shorter
// than it (one cut short as it was made) fails the mapping after the file's handles are taken, and they are never let
// go: the file could then never be deleted, and a broken strip never made again. Such a file isn't handed to nanots.
bool _whole_enough(const string& thumb_path)
{
    return r_fs::file_exists(thumb_path) && (uint64_t)r_fs::file_size(thumb_path) >= (uint64_t)FILE_HEADER_BLOCK_SIZE;
}
const char* const THUMB_STREAM = "thumb";
// nanots keeps a frame whole in one block, behind the block's and the frame's headers.
const size_t THUMB_FRAME_MAX = THUMB_BLOCK_SIZE - 4096;
// A kept picture's header: this byte (no JPEG or WebP starts with it), the length of what follows it before the image, and
// then: why (1 byte), the source's width and height (2 bytes each, big-endian), its event's start (8 bytes, ms,
// big-endian), the length of its classes (1 byte) and the classes.
const uint8_t THUMB_RECORD_MARK = 0xA7;
const size_t THUMB_RECORD_FIXED = 14;
const size_t THUMB_CLASSES_MAX = 200;

string _stem(const string& record_file_path)
{
    auto slash = record_file_path.find_last_of("/\\");
    auto dot = record_file_path.rfind('.');
    if(dot == string::npos || (slash != string::npos && dot < slash))
        return record_file_path;
    return record_file_path.substr(0, dot);
}

uint32_t _blocks_for_bytes(double bytes)
{
    const uint64_t blocks = (uint64_t)((bytes + (double)THUMB_BLOCK_SIZE - 1.0) / (double)THUMB_BLOCK_SIZE);
    return (uint32_t)(blocks < 2 ? 2 : blocks);
}

vector<string> _split_classes(const string& classes)
{
    vector<string> out;
    size_t at = 0;
    while(at <= classes.size())
    {
        auto comma = classes.find(',', at);
        if(comma == string::npos)
            comma = classes.size();
        if(comma > at)
            out.push_back(classes.substr(at, comma - at));
        at = comma + 1;
    }
    return out;
}
}

const char* r_storage::thumb_kind_name(r_thumb_kind kind)
{
    switch(kind)
    {
        case thumb_motion: return "motion";
        case thumb_event: return "event";
        default: return "coverage";
    }
}

r_picture_format r_storage::picture_format(const uint8_t* image, size_t size)
{
    if(image == nullptr)
        return picture_unknown;
    if(size >= 2 && image[0] == 0xFF && image[1] == 0xD8)
        return picture_jpeg;
    if(size >= 12 && memcmp(image, "RIFF", 4) == 0 && memcmp(image + 8, "WEBP", 4) == 0)
        return picture_webp;
    return picture_unknown;
}

const char* r_storage::picture_mime(r_picture_format format)
{
    switch(format)
    {
        case picture_webp: return "image/webp";
        case picture_jpeg: return "image/jpeg";
        default: return "application/octet-stream";
    }
}

bool r_storage::webp_picture_size(const uint8_t* webp, size_t size, uint16_t& width, uint16_t& height)
{
    if(picture_format(webp, size) != picture_webp || size < 30)
        return false;
    // The first chunk says which kind it is; each keeps its size its own way (all little-endian).
    const uint8_t* c = webp + 12;
    uint32_t w = 0, h = 0;
    if(memcmp(c, "VP8 ", 4) == 0)
    {
        // Lossy: a 3 byte frame tag, the start code 9D 01 2A, then 14 bits each (the top 2 are a scale).
        if(c[11] != 0x9D || c[12] != 0x01 || c[13] != 0x2A)
            return false;
        w = (((uint32_t)c[15] << 8) | c[14]) & 0x3FFF;
        h = (((uint32_t)c[17] << 8) | c[16]) & 0x3FFF;
    }
    else if(memcmp(c, "VP8L", 4) == 0)
    {
        // Lossless: the signature 2F, then 14 bits of width - 1 and 14 of height - 1.
        if(c[8] != 0x2F)
            return false;
        const uint32_t bits = (uint32_t)c[9] | ((uint32_t)c[10] << 8) | ((uint32_t)c[11] << 16) | ((uint32_t)c[12] << 24);
        w = (bits & 0x3FFF) + 1;
        h = ((bits >> 14) & 0x3FFF) + 1;
    }
    else if(memcmp(c, "VP8X", 4) == 0)
    {
        // Extended: 4 bytes of flags, then 24 bits of width - 1 and 24 of height - 1.
        w = ((uint32_t)c[12] | ((uint32_t)c[13] << 8) | ((uint32_t)c[14] << 16)) + 1;
        h = ((uint32_t)c[15] | ((uint32_t)c[16] << 8) | ((uint32_t)c[17] << 16)) + 1;
    }
    else
        return false;
    if(w == 0 || h == 0 || w > 0xFFFF || h > 0xFFFF)
        return false;
    width = (uint16_t)w;
    height = (uint16_t)h;
    return true;
}

bool r_storage::picture_size(const uint8_t* image, size_t size, uint16_t& width, uint16_t& height)
{
    switch(picture_format(image, size))
    {
        case picture_jpeg: return jpeg_picture_size(image, size, width, height);
        case picture_webp: return webp_picture_size(image, size, width, height);
        default: return false;
    }
}

bool r_storage::jpeg_picture_size(const uint8_t* jpeg, size_t size, uint16_t& width, uint16_t& height)
{
    if(jpeg == nullptr || size < 4 || jpeg[0] != 0xFF || jpeg[1] != 0xD8)
        return false;
    size_t at = 2;
    while(at + 4 <= size)
    {
        if(jpeg[at] != 0xFF)
            return false;
        const uint8_t marker = jpeg[at + 1];
        if(marker == 0xFF)
        {
            ++at;   // fill bytes before a marker
            continue;
        }
        // Markers that stand alone, with no length.
        if(marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7))
        {
            at += 2;
            continue;
        }
        const size_t length = ((size_t)jpeg[at + 2] << 8) | jpeg[at + 3];
        if(length < 2)
            return false;
        // A start of frame (any but the three that aren't: tables and arithmetic conditioning).
        if(marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC)
        {
            if(at + 9 > size)
                return false;
            height = (uint16_t)(((uint16_t)jpeg[at + 5] << 8) | jpeg[at + 6]);
            width = (uint16_t)(((uint16_t)jpeg[at + 7] << 8) | jpeg[at + 8]);
            return width > 0 && height > 0;
        }
        // The picture's data begins: no frame header came before it.
        if(marker == 0xDA || marker == 0xD9)
            return false;
        at += 2 + length;
    }
    return false;
}

vector<uint8_t> r_storage::thumb_record_pack(const r_thumbnail& picture)
{
    const string classes = picture.classes.substr(0, THUMB_CLASSES_MAX);
    vector<uint8_t> out;
    out.reserve(2 + THUMB_RECORD_FIXED + classes.size() + picture.image.size());
    out.push_back(THUMB_RECORD_MARK);
    out.push_back((uint8_t)(THUMB_RECORD_FIXED + classes.size()));
    out.push_back((uint8_t)picture.kind);
    out.push_back((uint8_t)(picture.source_width >> 8));
    out.push_back((uint8_t)picture.source_width);
    out.push_back((uint8_t)(picture.source_height >> 8));
    out.push_back((uint8_t)picture.source_height);
    const uint64_t start = (uint64_t)picture.event_start_ms;
    for(int shift = 56; shift >= 0; shift -= 8)
        out.push_back((uint8_t)(start >> shift));
    out.push_back((uint8_t)classes.size());
    out.insert(out.end(), classes.begin(), classes.end());
    out.insert(out.end(), picture.image.begin(), picture.image.end());
    return out;
}

bool r_storage::thumb_record_unpack(const uint8_t* data, size_t size, int64_t ts_ms, r_thumbnail& out)
{
    if(data == nullptr || size < 2)
        return false;
    out = r_thumbnail();
    out.ts_ms = ts_ms;
    if(picture_format(data, size) != picture_unknown)
    {
        out.image.assign(data, data + size);
        return true;
    }
    if(data[0] != THUMB_RECORD_MARK)
        return false;
    const size_t header = data[1];
    if(header < THUMB_RECORD_FIXED || size <= 2 + header)
        return false;
    const uint8_t* h = data + 2;
    const size_t classes = h[13];
    if(THUMB_RECORD_FIXED + classes > header)
        return false;
    out.kind = h[0] == thumb_motion ? thumb_motion : (h[0] == thumb_event ? thumb_event : thumb_coverage);
    out.source_width = (uint16_t)(((uint16_t)h[1] << 8) | h[2]);
    out.source_height = (uint16_t)(((uint16_t)h[3] << 8) | h[4]);
    uint64_t start = 0;
    for(int i = 0; i < 8; ++i)
        start = (start << 8) | h[5 + i];
    out.event_start_ms = (int64_t)start;
    out.classes.assign((const char*)h + THUMB_RECORD_FIXED, classes);
    out.image.assign(data + 2 + header, data + size);
    return true;
}

string r_storage::thumb_file_path(const string& record_file_path)
{
    auto slash = record_file_path.find_last_of("/\\");
    auto dot = record_file_path.rfind('.');
    if(dot == string::npos || (slash != string::npos && dot < slash))
        return record_file_path + ".thumbs";
    return record_file_path.substr(0, dot) + ".thumbs";
}

string r_storage::event_pictures_file_path(const string& record_file_path)
{
    return _stem(record_file_path) + ".pics";
}

string r_storage::best_frames_file_path(const string& record_file_path)
{
    return _stem(record_file_path) + ".best";
}

double r_storage::event_picture_days(double days)
{
    if(!(days >= 1.0))
        return 1.0;
    return days > (double)THUMB_EVENT_MAX_DAYS ? (double)THUMB_EVENT_MAX_DAYS : days;
}

uint32_t r_storage::event_picture_blocks_for_days(double days, uint32_t per_day)
{
    if(per_day < THUMB_EVENT_PER_DAY_MIN)
        per_day = THUMB_EVENT_PER_DAY_MIN;
    if(per_day > THUMB_EVENT_PER_DAY_MAX)
        per_day = THUMB_EVENT_PER_DAY_MAX;
    return _blocks_for_bytes(event_picture_days(days) * (double)per_day * (double)THUMB_EVENT_BUDGET_BYTES);
}

uint32_t r_storage::event_pictures_per_day(uint32_t blocks, double days)
{
    const double pictures = (double)blocks * (double)THUMB_BLOCK_SIZE / (double)THUMB_EVENT_BUDGET_BYTES;
    return (uint32_t)(pictures / event_picture_days(days));
}

uint64_t r_storage::camera_pictures_bytes_for_days(double days, bool motion_detection)
{
    return thumb_bytes_for_days(days) + (motion_detection ? thumb_file_bytes(event_picture_blocks_for_days(days)) : 0ULL);
}

vector<string> r_storage::camera_picture_files(const string& record_file_path)
{
    auto files = thumb_file_siblings(thumb_file_path(record_file_path));
    for(const auto& f : thumb_file_siblings(event_pictures_file_path(record_file_path)))
        files.push_back(f);
    for(const auto& f : thumb_file_siblings(best_frames_file_path(record_file_path)))
        files.push_back(f);
    return files;
}

uint64_t r_storage::camera_pictures_bytes_on_disk(const string& record_file_path)
{
    return thumb_bytes_on_disk(thumb_file_path(record_file_path)) + thumb_bytes_on_disk(event_pictures_file_path(record_file_path)) +
           thumb_bytes_on_disk(best_frames_file_path(record_file_path));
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
    return _blocks_for_bytes(pictures * (double)THUMB_BUDGET_BYTES);
}

uint64_t r_storage::thumb_file_bytes(uint32_t blocks)
{
    // nanots keeps a 64 KiB header before its blocks.
    return 65536ULL + (uint64_t)blocks * THUMB_BLOCK_SIZE;
}

uint64_t r_storage::thumb_bytes_for_days(double days)
{
    return thumb_file_bytes(thumb_blocks_for_days(days));
}

uint64_t r_storage::thumb_bytes_on_disk(const string& thumb_path)
{
    uint64_t bytes = 0;
    for(const auto& f : thumb_file_siblings(thumb_path))
    {
        if(r_fs::file_exists(f))
            bytes += r_fs::file_size(f);
    }
    return bytes;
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
    // nanots names the catalog after the first ".nts" in the path: with one it would replace another file's.
    if(thumb_path.find(".nts") != string::npos)
        R_THROW(("Revere can't keep pictures at %s: \".nts\" may not be in its path.", thumb_path.c_str()));
    nanots_writer::allocate(thumb_path, THUMB_BLOCK_SIZE, blocks < 2 ? 2 : blocks);
}

r_thumb_storage_file::r_thumb_storage_file(const string& thumb_path) :
    _path(thumb_path)
{
    if(!r_fs::file_exists(thumb_path))
        R_THROW(("No thumbnail strip at %s.", thumb_path.c_str()));
    if(!_whole_enough(thumb_path))
        R_THROW(("The thumbnail strip at %s is shorter than its header.", thumb_path.c_str()));
    // Its newest picture, if it is a recent one: a strip opened again after a restart goes on after it. Only the last
    // few minutes are read, not the whole strip.
    try
    {
        const int64_t now_ms = chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count();
        nanots_reader reader(thumb_path);
        read_in_time_order(reader, THUMB_STREAM, now_ms - THUMB_OPEN_LOOKBACK_MS, LLONG_MAX,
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

bool r_thumb_storage_file::write(int64_t ts_ms, const uint8_t* image, size_t size, string* why)
{
    if(image == nullptr || size == 0)
    {
        if(why)
            *why = "the picture is empty";
        return false;
    }
    r_thumbnail picture;
    picture.ts_ms = ts_ms;
    picture.image.assign(image, image + size);
    return write(picture, why);
}

bool r_thumb_storage_file::write(const r_thumbnail& picture, string* why)
{
    if(picture.image.empty())
    {
        if(why)
            *why = "the picture is empty";
        return false;
    }
    const auto record = thumb_record_pack(picture);
    if(record.size() > THUMB_FRAME_MAX)
    {
        if(why)
            *why = r_string_utils::format("the picture is too big (%zu bytes)", record.size());
        return false;
    }
    lock_guard<mutex> g(_lock);
    if(picture.ts_ms <= _last_ts)
    {
        if(why)
            *why = r_string_utils::format("it is no newer than the strip's newest picture (%lld ms, newest %lld ms)",
                                          (long long)picture.ts_ms, (long long)_last_ts);
        return false;
    }
    try
    {
        _writer->write(*_ctx, record.data(), record.size(), 0, picture.ts_ms);
    }
    catch(const nanots_exception& e)
    {
        // The file wouldn't take it (its times must go forward, or it had no block to write into): not kept.
        if(why)
            *why = r_string_utils::format("the strip file refused it (%s)", e.what());
        return false;
    }
    _last_ts = picture.ts_ms;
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
    if(end_ms < start_ms || max_count == 0 || !_whole_enough(thumb_path))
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
                // A segment at a time: a step reaching across a restart, or a stream started again, has all of each
                // one's pictures (r_nanots_read.h).
                read_in_time_order(reader, THUMB_STREAM, from, to,
                    [&](const uint8_t* data, size_t size, uint32_t, int64_t timestamp, int64_t, int64_t, const string&) {
                        if(out.size() >= max_count)
                            return;
                        // Oldest first, each time once: of segments that overlap in time (a camera's clock set back),
                        // a picture no newer than the last kept is left out.
                        if(last_kept != LLONG_MIN && timestamp <= last_kept)
                            return;
                        if(every_ms > 0 && last_kept != LLONG_MIN && timestamp - last_kept < every_ms)
                            return;
                        r_thumbnail t;
                        if(!thumb_record_unpack(data, size, timestamp, t))
                            return;
                        last_kept = timestamp;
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
    if(!_whole_enough(thumb_path))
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

bool r_storage::nearest_thumbnail(const string& thumb_path, int64_t ts_ms, int64_t within_ms, r_thumbnail& out)
{
    if(within_ms < 0 || !_whole_enough(thumb_path))
        return false;
    bool found = false;
    int64_t best = 0;
    try
    {
        nanots_reader reader(thumb_path);
        read_in_time_order(reader, THUMB_STREAM, ts_ms - within_ms, ts_ms + within_ms,
            [&](const uint8_t* data, size_t size, uint32_t, int64_t timestamp, int64_t, int64_t, const string&) {
                const int64_t off = timestamp > ts_ms ? timestamp - ts_ms : ts_ms - timestamp;
                if(off > within_ms || (found && off >= best))
                    return;
                r_thumbnail t;
                if(!thumb_record_unpack(data, size, timestamp, t))
                    return;
                out = std::move(t);
                best = off;
                found = true;
            });
    }
    catch(const nanots_exception&)
    {
        // nothing there
    }
    return found;
}

string r_storage::thumbnail_about(const r_thumbnail& picture)
{
    nlohmann::json j;
    j["why"] = thumb_kind_name(picture.kind);
    uint16_t w = 0, h = 0;
    if(picture_size(picture.image.data(), picture.image.size(), w, h))
    {
        j["w"] = w;
        j["h"] = h;
    }
    if(picture.source_width > 0 && picture.source_height > 0)
    {
        j["source_w"] = picture.source_width;
        j["source_h"] = picture.source_height;
    }
    if(picture.kind != thumb_coverage)
    {
        if(picture.event_start_ms > 0)
            j["event_start"] = picture.event_start_ms;
        auto classes = _split_classes(picture.classes);
        if(!classes.empty())
            j["classes"] = classes;
    }
    return j.dump();
}

vector<uint8_t> r_storage::pack_thumbnails(const vector<r_thumbnail>& pictures)
{
    vector<uint8_t> out;
    size_t total = 0;
    for(const auto& p : pictures)
        total += 14 + 128 + p.image.size();
    out.reserve(total);
    for(const auto& p : pictures)
    {
        const uint64_t ts = (uint64_t)p.ts_ms;
        for(int shift = 56; shift >= 0; shift -= 8)
            out.push_back((uint8_t)(ts >> shift));
        const string about = thumbnail_about(p).substr(0, 65535);
        out.push_back((uint8_t)(about.size() >> 8));
        out.push_back((uint8_t)about.size());
        out.insert(out.end(), about.begin(), about.end());
        const uint32_t n = (uint32_t)p.image.size();
        for(int shift = 24; shift >= 0; shift -= 8)
            out.push_back((uint8_t)(n >> shift));
        out.insert(out.end(), p.image.begin(), p.image.end());
    }
    return out;
}

vector<r_thumbnail> r_storage::unpack_thumbnails(const uint8_t* data, size_t size)
{
    vector<r_thumbnail> out;
    size_t at = 0;
    while(data != nullptr && at + 10 <= size)
    {
        uint64_t ts = 0;
        for(int i = 0; i < 8; ++i)
            ts = (ts << 8) | data[at + i];
        const size_t about_size = ((size_t)data[at + 8] << 8) | data[at + 9];
        at += 10;
        if(about_size > size - at || size - at - about_size < 4)
            break;
        const string about((const char*)data + at, about_size);
        at += about_size;
        uint32_t n = 0;
        for(int i = 0; i < 4; ++i)
            n = (n << 8) | data[at + i];
        at += 4;
        if(n > size - at)
            break;
        r_thumbnail t;
        t.ts_ms = (int64_t)ts;
        t.image.assign(data + at, data + at + n);
        try
        {
            auto j = nlohmann::json::parse(about, nullptr, false);
            if(j.is_object())
            {
                const string why = j.value("why", string());
                t.kind = why == "motion" ? thumb_motion : (why == "event" ? thumb_event : thumb_coverage);
                t.source_width = j.value("source_w", (uint16_t)0);
                t.source_height = j.value("source_h", (uint16_t)0);
                t.event_start_ms = j.value("event_start", (int64_t)0);
                if(j.contains("classes") && j["classes"].is_array())
                {
                    for(const auto& c : j["classes"])
                    {
                        if(!c.is_string())
                            continue;
                        if(!t.classes.empty())
                            t.classes += ",";
                        t.classes += c.get<string>();
                    }
                }
            }
        }
        catch(const nlohmann::json::exception&)
        {
            // What is known of it is in a shape this build doesn't read: the picture is still good.
        }
        out.push_back(std::move(t));
        at += n;
    }
    return out;
}
