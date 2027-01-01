#include "r_storage/r_md_storage_file.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_file.h"
#include <memory>
#include <stdexcept>

using namespace r_utils;
using namespace r_storage;
using namespace std;

r_md_storage_file::r_md_storage_file(const string& file_name) :
    _file_name(file_name)
{
    // Use .mdnts extension for metadata nanots files
    auto base_name = file_name.substr(0, (file_name.find_last_of('.')));
    auto nanots_file_name = base_name + ".mdnts";

    _writer = make_unique<nanots_writer>(nanots_file_name, true);
}

r_md_storage_file::~r_md_storage_file() noexcept
{
}

void r_md_storage_file::write_metadata(const string& stream_tag, const string& json_data, int64_t timestamp_ms)
{
    if(stream_tag.empty())
        R_THROW(("Stream tag cannot be empty"));
    
    if(json_data.empty())
        R_THROW(("JSON data cannot be empty"));

    lock_guard<mutex> g(_lock);
    auto& ctx = _get_or_create_context(stream_tag);

    // nanots requires strictly increasing ts per stream. Motion events can
    // legitimately repeat a timestamp (same-second events), which made writes
    // throw ("not strictly greater...") and drop the metadata; clamp this
    // frame only, same policy as r_storage_file::write_frame.
    auto& last = _last_ts[stream_tag];
    if(last != 0 && timestamp_ms <= last)
        timestamp_ms = last + 1;
    last = timestamp_ms;

    // Write the JSON data as a blob with the timestamp
    // Note: nanots expects data as uint8_t*, so we cast the string data
    _writer->write(ctx,
                   reinterpret_cast<const uint8_t*>(json_data.data()), 
                   json_data.size(), 
                   0, // nanots flags, set to 0 for metadata
                   timestamp_ms); // flags = 0 for metadata
}

write_context& r_md_storage_file::_get_or_create_context(const string& stream_tag)
{
    auto it = _write_contexts.find(stream_tag);
    if(it != _write_contexts.end())
        return *it->second;
    
    // Create a new write context for this stream
    // The stream tag is used as the stream name in nanots
    // Empty metadata string since we don't need codec info for JSON
    auto wc = make_unique<write_context>(_writer->create_write_context(stream_tag, ""));
    auto& ref = *wc;
    _write_contexts[stream_tag] = move(wc);
    
    return ref;
}

void r_md_storage_file::allocate(const string& file_name, size_t block_size, size_t num_blocks)
{
    auto base_name = file_name.substr(0, (file_name.find_last_of('.')));
    auto nanots_file_name = base_name + ".mdnts";

    for(const auto& f : {nanots_file_name, nanots_file_name + ".db"})
        if(r_fs::file_exists(f))
            throw runtime_error("There is " + f + " already, and Revere doesn't write over it.");
    // nanots names the index after the first ".nts" in the path: with one in a folder's name it would replace another file.
    if(nanots_file_name.find(".nts") != string::npos)
        throw runtime_error("Revere can't keep analytics at " + nanots_file_name + ": \".nts\" may not be in its path.");

    nanots_writer::allocate(nanots_file_name, static_cast<uint32_t>(block_size), static_cast<uint32_t>(num_blocks));
}