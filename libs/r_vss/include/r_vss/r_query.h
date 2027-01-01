#ifndef __revere_query_h
#define __revere_query_h

#include "r_vss/r_live_key_frame.h"
#include "r_utils/r_macro.h"
#include "r_utils/r_nullable.h"
#include "r_disco/r_devices.h"
#include "r_storage/r_md_storage_file_reader.h"
#include "r_storage/r_thumb_storage_file.h"
#include "r_storage/r_ring.h"
#include "r_vss/r_display_key_frame.h"
#include <vector>
#include <chrono>
#include <cstdint>
#include <string>
#include <functional>

namespace r_vss
{

struct motion_event_info
{
    std::chrono::system_clock::time_point start;
    std::chrono::system_clock::time_point end;
    uint8_t motion;
    uint8_t avg_motion;
    uint8_t stddev;
};

struct segment
{
    std::chrono::system_clock::time_point start;
    std::chrono::system_clock::time_point end;
};

struct contents
{
    std::vector<segment> segments;
    r_utils::r_nullable<std::chrono::system_clock::time_point> first_ts;
    r_utils::r_nullable<std::chrono::system_clock::time_point> last_ts;
};

struct measured_camera
{
    int64_t byte_rate;          // bytes/second measured off the live stream
    std::string video_codec;    // "h264" / "h265"
    std::vector<uint8_t> jpeg;  // small snapshot for the friendly-name dialog
};

// frame_ts, if given, gets the epoch-ms ts of the key frame decoded: the one
// r_storage_file_reader::query_key picks for ts. That isn't always at or before
// ts: before the first frame it's the first key frame.
// A key frame as a JPEG that fits w x h (a bounding box: the picture's aspect is kept).
R_API std::vector<uint8_t> encode_key_frame_jpg(const std::string& codec_name, const std::string& codec_parameters, const std::vector<uint8_t>& data, uint16_t w, uint16_t h);
// And as a WebP (quality and effort as yuv420_to_webp's).
R_API std::vector<uint8_t> encode_key_frame_webp(const std::string& codec_name, const std::string& codec_parameters, const std::vector<uint8_t>& data, uint16_t w, uint16_t h, int quality = -1, int effort = -1);
// A planar YUV 4:2:0 picture (w and h even) as a WebP: the encoder every WebP here comes from. Empty when it can't
// be made. `quality` is 0 to 100 and `effort` 0 (fastest) to 6 (smallest); under 0, the encoder's own (75 and 4). A
// still has no bit rate: its size follows from the quality and the picture.
R_API std::vector<uint8_t> yuv420_to_webp(const uint8_t* yuv, size_t bytes, uint16_t w, uint16_t h, int quality = -1, int effort = -1);

// The same for a key frame held in memory (a substream's newest), cached like query_get_jpg's by the camera, the
// frame's ts and the box.
R_API std::vector<uint8_t> jpg_from_live_key_frame(const std::string& camera_id, const r_live_key_frame& key_frame, uint16_t w, uint16_t h);

// A snapshot asked for at a time is answered from the camera's event pictures (r_storage/r_thumb_storage_file.h) when
// one was taken within this of it: the same moment, with no key frame read or decoded. A box the kept picture can't
// answer gets that picture's own key frame decoded, so a time is answered with the same frame at every size. A time
// that is a strip picture's own is answered with its own key frame, whatever is kept near it.
constexpr int64_t KEPT_PICTURE_NEAR_MS = 2000;

// Whether a kept picture of picture_w x picture_h, made from a frame of source_w x source_h (0: not known), is all a
// snapshot in the (w,h) box asks for: the box fits inside it, or the picture is as big as its source.
R_API bool kept_picture_fits(uint16_t picture_w, uint16_t picture_h, uint16_t source_w, uint16_t source_h, uint16_t w, uint16_t h);

// A kept picture (a WebP, or a JPEG from an older file) as the snapshot for the (w,h) box, as a decoded key frame
// would be sized: itself when it is that size and of the kind wanted (a WebP with `webp`, else a JPEG), else decoded,
// scaled down and encoded again. Empty when it can't be made.
R_API std::vector<uint8_t> kept_picture_as(const std::vector<uint8_t>& image, uint16_t w, uint16_t h, bool webp);

R_API std::vector<uint8_t> query_get_jpg(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point ts, uint16_t w, uint16_t h, int64_t* frame_ts = nullptr);

// frame_ts as for query_get_jpg.
R_API std::vector<uint8_t> query_get_webp(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point ts, uint16_t w, uint16_t h, int64_t* frame_ts = nullptr);

R_API std::chrono::hours query_get_retention_hours(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id);

struct recap_result
{
    std::vector<uint8_t> mp4;
    size_t frames {0};
    int fps {0};
    bool decode_all {false};
};

// A short, sped-up MP4 of camera_id's recording from start to end (at most an hour): a
// faststart H.264 file, RECAP_WIDTH x RECAP_HEIGHT, its frames picked by plan_recap (r_recap.h).
// Throws r_not_found_exception when there's no recording to make it from.
R_API recap_result query_get_recap(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end);

R_API std::vector<uint8_t> query_get_key_frame(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point ts);

// A key frame decoded the way YOLO takes it: RGB24, scaled to fit size x size
// with its aspect kept, centred on black (the motion engine's letterbox).
struct r_letterboxed_frame
{
    int64_t ts {0};             // the key frame's time
    std::vector<uint8_t> rgb;   // size * size * 3
    uint16_t size {640};
    // The same decoded picture at a larger size, when one was asked for (large_edge): YUVJ420P, large_w x large_h,
    // its aspect kept and never bigger than the frame itself. Null when none was asked for or it couldn't be made.
    std::shared_ptr<std::vector<uint8_t>> large;
    uint16_t large_w {0};
    uint16_t large_h {0};
};

// Throws if the frame doesn't decode. With large_edge, the one decode also gives the picture at up to that many
// pixels on its longer side (r_letterboxed_frame::large): a second scaling of the decoded frame, not a second decode.
// The letterbox is the same picture with or without it.
R_API r_letterboxed_frame decode_letterboxed_key_frame(const std::string& video_codec_name, const std::string& video_codec_parameters, const std::vector<uint8_t>& frame, uint16_t size = 640, uint16_t large_edge = 0);

// The stored key frame at or before ts, letterboxed.
R_API r_letterboxed_frame query_get_letterboxed_key_frame(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point ts, uint16_t size = 640, uint16_t large_edge = 0);

// A YUVJ420P picture (r_letterboxed_frame::large) as a JPEG; empty when it can't be made.
R_API std::vector<uint8_t> yuvj420p_to_jpg(const uint8_t* yuv, size_t bytes, uint16_t w, uint16_t h);

// A snapshot asked for at a time is answered from the camera's best frames (r_best_frames.h) when one was kept within
// this of it: the frame object detection looked at, at full size. Narrower than KEPT_PICTURE_NEAR_MS: a best frame is
// asked for by the time of what was found in it.
constexpr int64_t BEST_FRAME_NEAR_MS = 500;

// The best frames kept of the camera between start and end (an event's span), oldest first, without their pictures:
// each one's time, what was found in it and when its event started. Empty for a camera that keeps none. At most
// BEST_FRAME_LIST_MAX.
constexpr size_t BEST_FRAME_LIST_MAX = 64;
R_API std::vector<r_storage::r_thumbnail> query_get_best_frames(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end);

R_API std::vector<uint8_t> query_get_bgr24_frame(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point ts, uint16_t w, uint16_t h);

R_API std::vector<uint8_t> query_get_rgb24_frame(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point ts, uint16_t w, uint16_t h);

// The camera's video (and audio) between start and end, as a blob tree. substream: from the camera's substream ring
// instead (r_substream_recorder.h), video only; not found when the camera has none. newest_gop_past_end: a start past
// the newest frame answers with the newest GOP instead of nothing (r_storage_file_reader::query). sound_until_ms: with
// the codec of sound that begins later, but before then (the same).
R_API std::vector<uint8_t> query_get_video(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end, bool substream = false, bool newest_gop_past_end = false, int64_t max_key_backup_bytes = 0, int64_t extend_to_ms = 0, const std::function<bool(int64_t)>& claim = {}, int64_t sound_until_ms = 0);

R_API contents query_get_contents(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end);

R_API r_utils::r_nullable<std::chrono::system_clock::time_point> query_get_first_ts(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id);

// Frees the camera's audio blocks lying wholly in [start, end], leaving its video.
R_API void query_remove_audio_blocks(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end);

// The time of the oldest frame stored in either stream, which can be audio from before query_get_first_ts()'s first
// video: where pruning starts.
R_API r_utils::r_nullable<std::chrono::system_clock::time_point> query_get_oldest_media_ts(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id);

// The time of the newest frame recorded for the camera; null when nothing is.
R_API r_utils::r_nullable<std::chrono::system_clock::time_point> query_get_last_ts(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id);

R_API std::vector<r_disco::r_camera> query_get_cameras(r_disco::r_devices& devices);

// The motion events in a camera's motion ring between start and end: runs of at least 2 s of motion flags. A window
// that starts before what the ring holds (r_ring::oldest()) reads from there: it used to come back empty.
R_API std::vector<motion_event_info> motion_events_in_ring(r_storage::r_ring& ring, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end);

struct known_motion
{
    std::vector<motion_event_info> events;
    // Nothing is known about the time before this: the camera's motion file was made then, or goes back no further.
    std::chrono::system_clock::time_point since;
};

// For whoever deletes what has no motion, and so has to know that there was none: it throws when that can't be read,
// or when the file doesn't say since when it has been there.
R_API known_motion query_get_known_motion(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end);

// The same for showing: what can't be read is logged, and is no events.
R_API std::vector<motion_event_info> query_get_motion_events(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end);

R_API std::vector<segment> query_get_blocks(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start = {}, std::chrono::system_clock::time_point end = {});

R_API void query_remove_blocks(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end);

R_API std::vector<r_storage::r_metadata_entry> query_get_analytics(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end, const r_utils::r_nullable<std::string>& stream_tag = r_utils::r_nullable<std::string>());

// How far before a window the events still going at its start are looked for. An event is stored once, under the time
// of its first detection. Events are ended at 5 minutes (r_motion_engine's DEFAULT_MAX_EVENT_MS) and a camera's own at
// 15 (r_camera_events_base's MAX_EVENT_MS); an hour also finds one stored before events were cut, up to that length.
constexpr int64_t ANALYTICS_REACH_BACK_MS = 60 * 60 * 1000;

// When a stored analytics entry's event ended (its analytics.motion_end_time), in ms since the epoch. INT64_MIN for
// an entry without one, or one that can't be read: a doorbell's ring, say, which is a moment and not a stretch.
R_API int64_t analytics_entry_end_ms(const std::string& json_data);

// The entries of a metadata file (.mdnts) stored in the hour before start_ms whose event is still going at start_ms:
// it ends after it. Empty for a file that isn't there. A window's own read (r_md_storage_file_reader's query_all)
// takes entries by when they were stored, so an event that began before the window was never in its answer, however
// long it went on: scrolled into the middle of it, a timeline drew nothing.
R_API std::vector<r_storage::r_metadata_entry> analytics_still_going(const std::string& mdnts_path, int64_t start_ms, const r_utils::r_nullable<std::string>& stream_tag = r_utils::r_nullable<std::string>());

// query_get_analytics, with the events still going at the window's start (analytics_still_going) before the window's
// own. What /analytics answers with.
R_API std::vector<r_storage::r_metadata_entry> query_get_analytics_reaching(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end, const r_utils::r_nullable<std::string>& stream_tag = r_utils::r_nullable<std::string>());

// The camera's thumbnail strip between two times (r_storage/r_thumb_storage_file.h), oldest first: at most one picture
// per every_ms (0 for all) and at most r_storage::THUMB_READ_MAX. Never a picture from before the recording's oldest
// frame. `strip_from_ms` is where the strip's pictures begin (the later of the strip's oldest picture and the
// recording's oldest frame), or 0 for a camera with no strip: a recording has video from before its strip was kept,
// and an empty answer for a time before this means "no strip then", not "nothing recorded".
// `more`: the span holds more pictures than one answer's THUMB_READ_MAX; these are its oldest, and the rest are asked
// for from after the last of these (or with a wider every_ms).
// With `event_pictures` the camera's event pictures are read in place of its strip, by the same rules: the frames its
// motion and object detection decoded, each with why it was kept.
struct thumbnails
{
    std::vector<r_storage::r_thumbnail> pictures;
    int64_t strip_from_ms {0};
    bool more {false};
};
R_API thumbnails query_get_thumbnails(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end, int64_t every_ms, bool event_pictures = false);

// Streams the (already-interrogated) camera's RTSP for a few seconds to measure
// its bitrate and grab a snapshot. The camera must already have rtsp_url and
// codec params populated (i.e. r_agent::interrogate_camera has run). Blocks for
// ~15s — callers run it off the request thread.
R_API measured_camera query_measure_camera(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, const r_utils::r_nullable<std::string>& username, const r_utils::r_nullable<std::string>& password, uint16_t w, uint16_t h);

// Allocates the recording (and, if requested, motion) storage files for a
// camera, writes its credentials/friendly-name/retention config, and flips it
// from "discovered" to "assigned" so the stream keeper begins recording. The
// camera must already be interrogated. byte_rate sizes the ring buffer.
R_API void query_configure_camera(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, const r_utils::r_nullable<std::string>& username, const r_utils::r_nullable<std::string>& password, const std::string& friendly_name, bool do_motion_detection, double retention_days, int64_t byte_rate);

// Stops recording a camera (unassigns it back to "discovered"). When
// delete_files is true, also waits for the stream keeper to release file
// handles and then deletes the camera's storage files (.nts and the motion
// .mdb/.db/.mdnts/.mdnts.db[-shm/-wal] set). Mirrors the desktop Remove dialog.
// Returns why files asked to be deleted were kept (delete_camera_files), or "".
R_API std::string query_remove_camera(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, bool delete_files);

// Updates an assigned camera's recording settings (motion detection, motion
// pruning, minimum continuous retention hours) and persists them. When motion
// detection is enabled it ensures the camera's motion (.mdb/.mdnts) files exist,
// allocating them if missing. Mirrors the desktop Camera Properties dialog. The
// caller must bounce() the camera afterward for the change to take effect live.
// motion_tier: "auto", "1", "2" or "3" (see r_tier_controller); null leaves it as it is.
// motion_tier and kind ("camera" or "doorbell", r_disco::r_camera::kind) change only when given; anything else is a 400.
R_API void query_update_camera_properties(const std::string& top_dir, r_disco::r_devices& devices, const std::string& camera_id, bool do_motion_detection, bool do_motion_pruning, int min_continuous_recording_hours, const r_utils::r_nullable<std::string>& motion_tier = r_utils::r_nullable<std::string>(), const r_utils::r_nullable<std::string>& kind = r_utils::r_nullable<std::string>(), const r_utils::r_nullable<std::string>& press_source = r_utils::r_nullable<std::string>(), const r_utils::r_nullable<std::string>& record_from = r_utils::r_nullable<std::string>());

// The reason in an exception's what(), for text that leaves the recorder (an HTTP error body, which a clip's
// error then shows the user): its first line (the rest is the stack) without the build paths in it. A nanots
// exception begins "/Users/<name>/.../nanots.cpp:1835: <message>": the "file:line:" is dropped; any other path
// is cut to its last part.
R_API std::string r_failure_reason(const std::string& what);

// Transcoded video that mostly didn't decode (a GPU fault, say): fewer than half its video frames decoded, of at
// least TRANSCODE_CHECK_MIN_FRAMES. Its gaps are filled with the last picture decoded, so the result plays as a
// frozen picture and looks fine: it's refused instead, so the clip fails rather than ships broken.
constexpr size_t TRANSCODE_CHECK_MIN_FRAMES = 10;
R_API bool transcode_mostly_failed(size_t video_frames_in, size_t pictures_decoded);

}

#endif
