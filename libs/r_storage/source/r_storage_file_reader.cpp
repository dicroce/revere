#include "r_storage/r_storage_file_reader.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_string_utils.h"
#include "r_utils/r_blob_tree.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_file.h"
#include "r_utils/r_recording_file.h"
#include "r_utils/3rdparty/json/json.h"
#include <algorithm>
#include <memory>
#include <cstring>
#include <chrono>

using namespace r_utils;
using namespace r_storage;
using namespace std;
using namespace std::chrono;

bool r_storage::read_stream_or_warn(const char* stream_tag, int64_t start_ts, int64_t end_ts, const function<void()>& read)
{
    try
    {
        read();
        return true;
    }
    catch (const nanots_exception& e)
    {
        R_LOG_WARNING("storage query: the %s stream failed to read for %lld to %lld (%s); the reply has what was read before it",
                      stream_tag, (long long)start_ts, (long long)end_ts, e.what());
        return false;
    }
}

r_storage_file_reader::r_storage_file_reader(const string& file_name) :
    _file_name(file_name)
{
    auto nanots_file_name = recording_file(file_name);

    // Guard against a truncated / zero-length .nts before handing it to nanots.
    // nanots mmaps the header block and memcmps the "NTS\0" magic at offset 0
    // *before* it can validate the file is large enough, so a short file faults
    // (SIGBUS: "cluster_pagein past EOF") inside that read instead of failing
    // cleanly with NANOTS_EC_BAD_MAGIC. A partially-allocated file can be left
    // behind when a ring reallocation is interrupted (e.g. a crash mid
    // fallocate). Every valid nanots file is at least one FILE_HEADER_BLOCK_SIZE
    // header block, so reject anything smaller with a normal exception — which
    // callers already handle (and which can't SIGBUS the whole process).
    // Typed as not-found so callers can treat "no recording (yet)" as an
    // expected state — the web server maps it to a 404 instead of a logged 500.
    if(!r_fs::file_exists(nanots_file_name))
        R_STHROW(r_utils::r_not_found_exception, ("nanots file not found: %s", nanots_file_name.c_str()));

    auto nts_size = r_fs::file_size(nanots_file_name);
    if(nts_size < FILE_HEADER_BLOCK_SIZE)
        R_THROW(("nanots file truncated (%llu bytes < %d-byte header block): %s",
                 (unsigned long long)nts_size, (int)FILE_HEADER_BLOCK_SIZE, nanots_file_name.c_str()));

    _reader = make_unique<nanots_reader>(nanots_file_name);
}

r_storage_file_reader::~r_storage_file_reader() noexcept
{
}

// Moves on to the first key frame at or after the iterator's frame. False: there is none before end_ts.
static bool _on_to_key_frame(nanots_iterator& it, int64_t end_ts)
{
    while (it.valid() && it->timestamp < end_ts && it->flags == 0)
        ++it;
    return it.valid() && it->timestamp < end_ts;
}

vector<uint8_t> r_storage_file_reader::query(r_storage_media_type media_type, int64_t start_ts, int64_t end_ts, bool newest_gop_past_end, int64_t max_key_backup_bytes, int64_t extend_to_ts, const function<bool(int64_t)>& claim, int64_t sound_until_ts)
{
    vector<frame_data> video_frames;
    vector<frame_data> audio_frames;
    
    // What each stream's first frame has, and the frame being read.
    r_recorded_codec first_video_codec, first_audio_codec, video_codec, audio_codec;
    string video_metadata, audio_metadata;
    
    auto nanots_file_name = recording_file(_file_name);
    
    // Track where the video keyframe backup landed so audio can be aligned to it.
    int64_t video_actual_start_ts = start_ts;
    int64_t audio_end_ts = end_ts;
    bool too_large = false;
    bool no_picture = false;    // the window has video, but none of it can be decoded

    // Each stream is read in its own try: a nanots error in one costs that stream only, and is logged. With a shared
    // try, an error while reading the video skipped the audio, and the reply said has_audio false with no trace.
    if (media_type == R_STORAGE_MEDIA_TYPE_VIDEO || media_type == R_STORAGE_MEDIA_TYPE_ALL) {
        read_stream_or_warn("video", start_ts, end_ts, [&]() {
            nanots_iterator video_iterator(nanots_file_name, "video");
            auto found = video_iterator.find(start_ts);

            // The start is past the newest frame: from the newest key frame, if that frame is recent (see the header).
            if (!found && newest_gop_past_end && video_iterator.seek_end() && video_iterator.valid() &&
                video_iterator->timestamp < start_ts - NEWEST_GOP_REACH_MS)
                return;  // the newest frame is old: a camera that stopped, not one that trails the clock

            // Back up to find previous key frame
            int64_t backed_up = 0;
            const bool has_video = video_iterator.valid() && video_iterator->timestamp < end_ts;
            while (video_iterator.valid() && video_iterator->flags == 0) {
                --video_iterator;
                if (!video_iterator.valid()) {
                    // The recording itself starts between two key frames: its first frames came from a stream joined
                    // midway, or the block that held their key frame has been reused. They can't be decoded, so start at
                    // the first key frame inside the window. Without one the window has nothing to show.
                    if (has_video && !(video_iterator.find(start_ts) && _on_to_key_frame(video_iterator, end_ts))) {
                        no_picture = true;
                        return;
                    }
                    break;
                }
                backed_up += (int64_t)video_iterator->size;
                if (max_key_backup_bytes > 0 && backed_up > max_key_backup_bytes) {
                    // Too far back to load: start at the first key frame inside the window instead.
                    video_iterator.find(start_ts);
                    if (!_on_to_key_frame(video_iterator, end_ts)) {
                        too_large = true;
                        return;
                    }
                    break;
                }
            }

            if (video_iterator.valid())
                video_actual_start_ts = video_iterator->timestamp;

            bool second_key = false;
            int64_t read_bytes = 0;
            while (video_iterator.valid()) {
                // Past the end only while still short of a whole GOP (see extend_to_ts).
                if (video_iterator->timestamp >= end_ts &&
                    (second_key || video_frames.empty() || video_iterator->timestamp >= extend_to_ts ||
                     (max_key_backup_bytes > 0 && read_bytes > max_key_backup_bytes))) {
                    // A query that goes on from here begins at this key frame, and so does its sound. What is recorded
                    // up to it belongs to this one, or it would be in neither. Not across a gap in the video.
                    if (video_iterator->flags != 0 && !video_frames.empty() &&
                        video_iterator->timestamp - video_frames.back().ts <= SOUND_TO_NEXT_KEY_MS)
                        audio_end_ts = (max)(audio_end_ts, (int64_t)video_iterator->timestamp);
                    break;
                }
                read_bytes += (int64_t)video_iterator->size;
                if (video_iterator->flags != 0 && !video_frames.empty())
                    second_key = true;

                frame_data frame;
                frame.ts = video_iterator->timestamp;
                frame.stream_id = R_STORAGE_MEDIA_TYPE_VIDEO;
                frame.flags = video_iterator->flags;

                // Get frame data
                auto data_size = video_iterator->size;
                if (claim && !claim((int64_t)data_size))
                    throw r_storage_busy_exception("Too much video is being read at once.");
                frame.data.resize(data_size);
                memcpy(frame.data.data(), video_iterator->data, data_size);

                _follow_codec(video_iterator.current_metadata(), R_STORAGE_MEDIA_TYPE_VIDEO, video_metadata, video_codec, frame);
                if (first_video_codec.name.empty())
                    first_video_codec = video_codec;

                video_frames.push_back(std::move(frame));

                ++video_iterator;
            }
            if (!video_frames.empty() && video_frames.back().ts >= audio_end_ts)
                audio_end_ts = video_frames.back().ts + 1;
        });
    }
    if (too_large)
        throw r_storage_too_large_exception("The key frame before the requested time is too far back to serve.");

    // Query audio frames if needed.
    // Start audio at the same timestamp as the video keyframe so both streams
    // are aligned — without this, audio starts at start_ts while video starts
    // potentially seconds earlier, producing a black-video / audio-only gap.
    // No sound either while the video has no picture: it would start alone, ahead of the first one.
    if ((media_type == R_STORAGE_MEDIA_TYPE_AUDIO || media_type == R_STORAGE_MEDIA_TYPE_ALL) && !no_picture) {
        read_stream_or_warn("audio", start_ts, end_ts, [&]() {
            nanots_iterator audio_iterator(nanots_file_name, "audio");
            audio_iterator.find(video_actual_start_ts);
            
            while (audio_iterator.valid() && audio_iterator->timestamp < audio_end_ts) {
                frame_data frame;
                frame.ts = audio_iterator->timestamp;
                frame.stream_id = R_STORAGE_MEDIA_TYPE_AUDIO;
                frame.flags = audio_iterator->flags;
                
                // Get frame data
                auto data_size = audio_iterator->size;
                if (claim && !claim((int64_t)data_size))
                    throw r_storage_busy_exception("Too much video is being read at once.");
                frame.data.resize(data_size);
                memcpy(frame.data.data(), audio_iterator->data, data_size);
                
                _follow_codec(audio_iterator.current_metadata(), R_STORAGE_MEDIA_TYPE_AUDIO, audio_metadata, audio_codec, frame);
                if (first_audio_codec.name.empty())
                    first_audio_codec = audio_codec;

                audio_frames.push_back(std::move(frame));
                
                ++audio_iterator;
            }
        });
    }
    
    r_recorded_codec later_audio_codec;
    if (media_type == R_STORAGE_MEDIA_TYPE_ALL && !video_frames.empty() && audio_frames.empty() && sound_until_ts > audio_end_ts) {
        read_stream_or_warn("audio", audio_end_ts, sound_until_ts, [&]() {
            nanots_iterator audio_iterator(nanots_file_name, "audio");
            if (audio_iterator.find(audio_end_ts) && audio_iterator.valid() && audio_iterator->timestamp < sound_until_ts) {
                r_recorded_codec video;
                _extract_codec_info(audio_iterator.current_metadata(), video.name, video.parameters,
                                    later_audio_codec.name, later_audio_codec.parameters);
            }
        });
    }

    // Merge frames in timestamp order
    auto merged_frames = _merge_frames(video_frames, audio_frames);
    
    // Build blob tree result (same format as original)
    r_blob_tree bt;
    
    size_t fi = 0;
    for (const auto& frame : merged_frames) {
        bt["frames"][fi]["ind_block_ts"] = r_string_utils::int64_to_s(frame.ts);
        bt["frames"][fi]["data"] = frame.data;
        bt["frames"][fi]["ts"] = r_string_utils::int64_to_s(frame.ts);
        bt["frames"][fi]["key"] = (frame.flags > 0) ? string("true") : string("false");
        bt["frames"][fi]["stream_id"] = r_string_utils::uint8_to_s(frame.stream_id);
        if (!frame.codec_name.empty()) {
            bt["frames"][fi]["codec_name"] = frame.codec_name;
            bt["frames"][fi]["codec_parameters"] = frame.codec_parameters;
        }
        ++fi;
    }
    
    bt["video_codec_name"] = first_video_codec.name;
    bt["video_codec_parameters"] = first_video_codec.parameters;
    bt["audio_codec_name"] = first_audio_codec.name;
    bt["audio_codec_parameters"] = first_audio_codec.parameters;
    bt["has_audio"] = (!audio_frames.empty()) ? string("true") : string("false");
    if (!later_audio_codec.name.empty()) {
        bt["later_audio_codec_name"] = later_audio_codec.name;
        bt["later_audio_codec_parameters"] = later_audio_codec.parameters;
    }
    
    return r_blob_tree::serialize(bt, 1);
}

vector<uint8_t> r_storage_file_reader::query_key(r_storage_media_type media_type, int64_t ts)
{
    if (media_type == R_STORAGE_MEDIA_TYPE_ALL)
        R_THROW(("You cannot query a key frame from media type: ALL!"));
    
    r_blob_tree bt;
    
    string video_codec_name, video_codec_parameters;
    string audio_codec_name, audio_codec_parameters;
    
    auto nanots_file_name = recording_file(_file_name);
    vector<uint8_t> frame_data;
    try {
        string stream_tag = (media_type == R_STORAGE_MEDIA_TYPE_VIDEO) ? "video" : "audio";
        static const int64_t five_minutes_ms = 5LL * 60 * 1000;
        nanots_iterator iterator(nanots_file_name, stream_tag);
        bool found = iterator.find(ts);

        // If find() failed, ts is past the newest stored frame: start from the
        // newest frame (the loop below backs up to its key frame), as long as
        // it's within 5 minutes of ts. Seeking to the end rather than walking
        // forward from ts - 5 min keeps the reader slot (which holds off block
        // reclaim for the writer) for at most a GOP of steps.
        if (!found) {
            found = iterator.seek_end() && iterator->timestamp >= ts - five_minutes_ms;
        }

        // find() lands on the first frame at or after ts. When that frame is
        // later than ts, the frame showing at ts is the one before it: step
        // back to it, so a ts just before a key frame gets the key frame
        // before ts rather than the next one. Before the first frame there is
        // nothing earlier, so that case keeps the first frame. In a recording
        // gap the frame before can be hours older; as with the past-the-end
        // case, only step back within 5 minutes, and otherwise keep the first
        // frame after the gap.
        if (found && iterator.valid() && iterator->timestamp > ts) {
            --iterator;
            if (!iterator.valid() || iterator->timestamp < ts - five_minutes_ms)
                found = iterator.find(ts);
        }

        // Whether the recording begins at or before ts. A moment before it has no picture, however near it is.
        bool reached = false;
        if (found && iterator.valid()) {
            reached = iterator->timestamp <= ts;
            if (!reached) {
                --iterator;
                reached = iterator.valid();
                found = iterator.find(ts);
            }
        }

        // Back up to find the closest previous key frame
        while (found && iterator.valid() && iterator->flags == 0)
            --iterator;

        // None before it: the recording starts between two key frames, and its first picture is at the next one.
        if (found && !iterator.valid())
            found = reached && iterator.find(ts) && _on_to_key_frame(iterator, ts + five_minutes_ms);

        if (found && iterator.valid() && iterator->flags > 0) {
            // Get frame data
            frame_data.resize(iterator->size);
            memcpy(frame_data.data(), iterator->data, iterator->size);

            bt["frames"][0]["ts"] = r_string_utils::int64_to_s(iterator->timestamp);
            bt["frames"][0]["data"] = frame_data;

            // Extract codec info from metadata
            auto metadata = iterator.current_metadata();
            if (!metadata.empty()) {
                _extract_codec_info(metadata, video_codec_name, video_codec_parameters,
                                  audio_codec_name, audio_codec_parameters);
            }
        }
    } catch (const nanots_exception& e) {
        R_LOG_ERROR("query_key: nanots error: %s", e.what());
    } catch (const std::exception& e) {
        R_LOG_ERROR("query_key: error: %s", e.what());
    }

    if(!video_codec_name.empty())
        bt["video_codec_name"] = video_codec_name;
    if(!video_codec_parameters.empty())
        bt["video_codec_parameters"] = video_codec_parameters;
    return r_blob_tree::serialize(bt, 1);
}

vector<pair<int64_t, int64_t>> r_storage_file_reader::query_segments(int64_t start_ts, int64_t end_ts)
{
    vector<pair<int64_t, int64_t>> segments;
    
    try {
        // Use nanots_reader to query contiguous segments
        auto video_segments = _reader->query_contiguous_segments("video", start_ts, NANOTS_SEC_KEY_UNSET, end_ts, INT64_MAX);
        for (const auto& seg : video_segments) {
            segments.push_back(make_pair(seg.start_timestamp, (seg.end_timestamp==0)?duration_cast<milliseconds>(system_clock::now().time_since_epoch()).count():seg.end_timestamp));
        }
    } catch (const nanots_exception&) {
        try {
            // Fallback to audio stream if video doesn't exist
            auto audio_segments = _reader->query_contiguous_segments("audio", start_ts, NANOTS_SEC_KEY_UNSET, end_ts, INT64_MAX);
            for (const auto& seg : audio_segments) {
                segments.push_back(make_pair(seg.start_timestamp, seg.end_timestamp));
            }
        } catch (const nanots_exception&) {
            // No streams exist, return empty
        }
    }
    
    return segments;
}

vector<pair<int64_t, int64_t>> r_storage_file_reader::query_blocks(int64_t start_ts, int64_t end_ts)
{
    return query_segments(start_ts, end_ts);
}

vector<int64_t> r_storage_file_reader::key_frame_start_times(r_storage_media_type media_type, int64_t start_ts, int64_t end_ts)
{
    vector<int64_t> key_frame_times;
    
    if (media_type >= R_STORAGE_MEDIA_TYPE_MAX)
        R_THROW(("Invalid storage media type."));
    
    auto nanots_file_name = recording_file(_file_name);
    
    try {
        string stream_tag = (media_type == R_STORAGE_MEDIA_TYPE_VIDEO) ? "video" : "audio";
        nanots_iterator iterator(nanots_file_name, stream_tag);
        iterator.find(start_ts);
        
        while (iterator.valid() && iterator->timestamp < end_ts) {
            // Check if this is a key frame (flags > 0)
            if (iterator->flags > 0) {
                key_frame_times.push_back(iterator->timestamp);
            }
            ++iterator;
        }
    } catch (const nanots_exception&) {
        // Handle case where stream doesn't exist
    }
    
    return key_frame_times;
}

r_nullable<int64_t> r_storage_file_reader::last_ts()
{
    r_nullable<int64_t> result;

    auto nanots_file_name = recording_file(_file_name);

    auto check_stream = [&](const std::string& stream_tag) {
        try {
            nanots_iterator it(nanots_file_name, stream_tag);
            it.seek_end();
            if (it.valid()) {
                auto ts = it->timestamp;
                if (result.is_null() || ts > result.value())
                    result.set_value(ts);
            }
        } catch (const nanots_exception&) {}
    };

    check_stream("video");
    check_stream("audio");

    return result;
}

// The time of a stream's oldest frame; null when it has none.
static r_nullable<int64_t> _oldest_in_stream(const std::string& file_name, const std::string& stream_tag)
{
    r_nullable<int64_t> result;
    auto nanots_file_name = recording_file(file_name);
    try {
        nanots_iterator it(nanots_file_name, stream_tag);
        if (it.valid())
            result.set_value(it->timestamp);
    } catch (const nanots_exception&) {}
    return result;
}

r_nullable<int64_t> r_storage_file_reader::first_ts()
{
    auto video = _oldest_in_stream(_file_name, "video");
    return video.is_null() ? _oldest_in_stream(_file_name, "audio") : video;
}

r_nullable<int64_t> r_storage_file_reader::oldest_media_ts()
{
    auto video = _oldest_in_stream(_file_name, "video");
    auto audio = _oldest_in_stream(_file_name, "audio");
    if (video.is_null())
        return audio;
    return (!audio.is_null() && audio.value() < video.value()) ? audio : video;
}

vector<r_storage_file_reader::frame_data> r_storage_file_reader::_merge_frames(
    const vector<frame_data>& video_frames,
    const vector<frame_data>& audio_frames)
{
    vector<frame_data> merged;
    merged.reserve(video_frames.size() + audio_frames.size());
    
    auto video_it = video_frames.begin();
    auto audio_it = audio_frames.begin();
    
    // Merge in timestamp order
    while (video_it != video_frames.end() && audio_it != audio_frames.end()) {
        if (video_it->ts <= audio_it->ts) {
            merged.push_back(*video_it);
            ++video_it;
        } else {
            merged.push_back(*audio_it);
            ++audio_it;
        }
    }
    
    // Add remaining frames
    while (video_it != video_frames.end()) {
        merged.push_back(*video_it);
        ++video_it;
    }
    
    while (audio_it != audio_frames.end()) {
        merged.push_back(*audio_it);
        ++audio_it;
    }
    
    return merged;
}

int64_t r_storage_file_reader::_find_closest_key_frame(r_storage_media_type media_type, int64_t ts)
{
    string stream_tag = (media_type == R_STORAGE_MEDIA_TYPE_VIDEO) ? "video" : "audio";
    
    auto nanots_file_name = recording_file(_file_name);
    
    try {
        nanots_iterator iterator(nanots_file_name, stream_tag);
        iterator.find(ts);
        
        // Back up to find the closest previous key frame
        while (iterator.valid() && iterator->flags == 0) {
            --iterator;
            if (!iterator.valid()) break;
        }
        
        if (iterator.valid() && iterator->flags > 0) {
            return iterator->timestamp;
        }
    } catch (const nanots_exception&) {
        // Stream doesn't exist or no key frame found
    }
    
    return ts;  // Return the original timestamp as fallback
}

bool r_storage::r_next_codec(r_blob_tree& node, r_storage_media_type media_type, r_recorded_codec& now)
{
    // An answer names both streams' codecs, a frame its own.
    const bool frame = node.has_key("stream_id");
    if (frame && node["stream_id"].get_value<int>() != (int)media_type)
        return false;
    const string prefix = frame ? "" : (media_type == R_STORAGE_MEDIA_TYPE_VIDEO) ? "video_" : "audio_";
    if (!node.has_key(prefix + "codec_name") || !node.has_key(prefix + "codec_parameters"))
        return false;

    r_recorded_codec next {node[prefix + "codec_name"].get_string(), node[prefix + "codec_parameters"].get_string()};
    if (next.name.empty() || (next.name == now.name && next.parameters == now.parameters))
        return false;
    now = next;
    return true;
}

r_recorded_codec r_storage::r_sound_of_clip(r_blob_tree& answer)
{
    r_recorded_codec sound;
    if (answer.has_key("has_audio") && answer["has_audio"].get_string() == "true") {
        r_next_codec(answer, R_STORAGE_MEDIA_TYPE_AUDIO, sound);
    } else if (answer.has_key("later_audio_codec_name") && answer.has_key("later_audio_codec_parameters")) {
        sound = {answer["later_audio_codec_name"].get_string(), answer["later_audio_codec_parameters"].get_string()};
    }
    return sound;
}

void r_storage_file_reader::_follow_codec(const string& metadata, r_storage_media_type media_type, string& last_metadata,
                                          r_recorded_codec& now, frame_data& frame)
{
    if (metadata.empty() || metadata == last_metadata)
        return;
    last_metadata = metadata;

    r_recorded_codec video, audio;
    _extract_codec_info(metadata, video.name, video.parameters, audio.name, audio.parameters);
    const auto& next = (media_type == R_STORAGE_MEDIA_TYPE_VIDEO) ? video : audio;
    if (next.name.empty() || (next.name == now.name && next.parameters == now.parameters))
        return;
    if (!now.name.empty()) {
        frame.codec_name = next.name;
        frame.codec_parameters = next.parameters;
    }
    now = next;
}

void r_storage_file_reader::_extract_codec_info(const string& metadata,
                                                string& video_codec_name, string& video_codec_parameters,
                                                string& audio_codec_name, string& audio_codec_parameters)
{
    try {
        auto json_data = nlohmann::json::parse(metadata);
        
        if (json_data.contains("video_codec_name")) {
            video_codec_name = json_data["video_codec_name"].get<string>();
        }
        if (json_data.contains("video_codec_parameters")) {
            video_codec_parameters = json_data["video_codec_parameters"].get<string>();
        }
        if (json_data.contains("audio_codec_name")) {
            audio_codec_name = json_data["audio_codec_name"].get<string>();
        }
        if (json_data.contains("audio_codec_parameters")) {
            audio_codec_parameters = json_data["audio_codec_parameters"].get<string>();
        }
    } catch (const nlohmann::json::exception&) {
        // Failed to parse metadata, leave codec info empty
    }
}