#include "r_vss/r_transcode_session.h"
#include "r_vss/r_query.h"
#include "r_av/r_muxer.h"
#include "r_pipeline/r_stream_info.h"
#include "r_storage/r_storage_file.h"
#include "r_utils/r_logger.h"
#include "r_utils/r_string_utils.h"
#include <algorithm>
#include <deque>
#include <set>

using namespace r_utils;
using namespace r_storage;
using namespace r_av;
using namespace r_vss;
using namespace std;

// How many pictures a B-frame can move past another (H.264 and H.265 streams from cameras use 1 or 2).
static const size_t MAX_REORDERED = 4;

// Sound this late is a gap in the recording, not jitter in when packets came.
static const int64_t AUDIO_GAP_MS = 200;

// Scan an Annex-B H.264 bitstream and return the first NAL unit of the given type,
// prefixed with a 4-byte start code (00 00 00 01). Returns empty if not found.
vector<uint8_t> r_vss::extract_annexb_nalu(const uint8_t* data, size_t size, uint8_t target_type)
{
    if(!data || size < 4) return {};

    // Collect (nal_data_start, nal_data_end) pairs by scanning for 00 00 01 patterns.
    vector<pair<size_t,size_t>> nals;
    size_t i = 0;
    while(i + 2 < size)
    {
        if(data[i] == 0 && data[i+1] == 0 && data[i+2] == 1)
        {
            size_t nal_start = i + 3;
            if(!nals.empty())
            {
                // Close previous NAL, trimming any trailing zero bytes (part of next start code).
                size_t nal_end = i;
                while(nal_end > nals.back().first && data[nal_end - 1] == 0)
                    --nal_end;
                nals.back().second = nal_end;
            }
            nals.push_back({nal_start, size});
            i = nal_start;
        }
        else ++i;
    }

    for(size_t n = 0; n < nals.size(); ++n)
    {
        size_t ns = nals[n].first;
        size_t ne = nals[n].second;
        if(ns < ne && ns < size && (data[ns] & 0x1F) == target_type)
        {
            vector<uint8_t> result;
            result.push_back(0); result.push_back(0); result.push_back(0); result.push_back(1);
            result.insert(result.end(), data + ns, data + ne);
            return result;
        }
    }
    return {};
}

unique_ptr<r_video_encoder> r_transcode_session::open_encoder() const
{
    auto codec_id = r_av::encoding_to_av_codec_id(output_codec_name);
    bool is_h265 = (output_codec_name == "h265" || output_codec_name == "hevc");
    return make_unique<r_video_encoder>(
        codec_id,
        bitrate,
        output_width,
        output_height,
        AVRational{(int)framerate_num, (int)framerate_den},
        AV_PIX_FMT_YUV420P,
        0,
        (uint16_t)framerate_num,
        is_h265 ? AV_PROFILE_HEVC_MAIN : AV_PROFILE_H264_MAIN,
        is_h265 ? 120 : 41,
        "",
        encoder_tune,
        r_find_best_hw_accel_encoder(codec_id)
    );
}

void r_transcode_session::open_video_decoder()
{
    decoder.reset();
    auto codec_id = r_av::encoding_to_av_codec_id(video_codec.name);
    auto extradata = r_pipeline::get_video_codec_extradata(video_codec.name, video_codec.parameters);
    auto next = make_unique<r_video_decoder>(codec_id, r_av::r_find_best_hw_accel(codec_id));
    if(!extradata.empty())
        next->set_extradata(extradata);
    decoder = std::move(next);
}

void r_transcode_session::open_audio_decoder()
{
    audio_decoder.reset();
    auto codec_id = r_av::encoding_to_av_codec_id(audio_codec.name);

    // Parse sample rate and channel count from stored codec parameters.
    r_nullable<int> source_rate, source_channels;
    for(auto& part : r_string_utils::split(audio_codec.parameters, ","))
    {
        auto kv = r_string_utils::split(part, "=");
        if(kv.size() != 2) continue;
        if(r_string_utils::strip(kv[0]) == "sc_audio_rate")
            source_rate.set_value(r_string_utils::s_to_int(kv[1]));
        if(r_string_utils::strip(kv[0]) == "sc_audio_channels")
            source_channels.set_value(r_string_utils::s_to_int(kv[1]));
    }
    if(source_channels.is_null()) source_channels.set_value(1);
    const bool pcm = codec_id == AV_CODEC_ID_PCM_MULAW || codec_id == AV_CODEC_ID_PCM_ALAW;
    if(source_rate.is_null() && pcm)
        source_rate.set_value(8000);

    // What comes out is settled by the first sound: the caller's target if there is one, otherwise that sound's own.
    if(!audio_initialized)
    {
        if(source_rate.is_null() && target_audio_sample_rate == 0)
            R_THROW(("Cannot determine audio sample rate for transcoding."));
        audio_channels    = (target_audio_channels != 0) ? target_audio_channels : source_channels.value();
        audio_sample_rate = (target_audio_sample_rate != 0) ? target_audio_sample_rate : source_rate.value();
    }

    auto next = make_unique<r_audio_decoder>(codec_id);
    auto input_asc = r_pipeline::get_audio_codec_extradata(audio_codec.parameters);
    if(!input_asc.empty())
        next->set_extradata(input_asc);
    // PCM codecs have no extradata; sample_rate and channels must be set explicitly.
    if(pcm)
        next->set_pcm_params(source_rate.value(), source_channels.value());
    audio_decoder = std::move(next);
}

void r_transcode_session::leave_sound_out(const exception& why)
{
    audio_decoder.reset();
    sound_left_out = true;
    R_LOG_WARNING("[TRANSCODE] Without the recording's sound (%s) from here on: %s", audio_codec.name.c_str(), why.what());
}

void r_transcode_session::change_sound()
{
    try { open_audio_decoder(); }
    catch(const exception& ex) { leave_sound_out(ex); }
}

r_blob_tree r_transcode_session::transcode(r_blob_tree& in_bt, int64_t start_ms, const function<void()>& check)
{
    if(as_recorded && partway)
    {
        // This window's own key frame is where decoding can begin again.
        decoder.reset();
        newest_in = -1;
    }
    partway = true;
    auto out = _transcode(in_bt, start_ms, check, !as_recorded);
    partway = false;
    return out;
}

r_blob_tree r_transcode_session::finish()
{
    r_blob_tree nothing;   // an answer without frames
    nothing["has_audio"] = string("false");
    if(!codec_initialized)
        return nothing;
    return _transcode(nothing, begins_ms, []() {}, true);
}

// last: nothing comes after this window that these decoders and this encoder have to go on with.
r_blob_tree r_transcode_session::_transcode(r_blob_tree& in_bt, int64_t start_ms, const function<void()>& check, bool last)
{
    bool has_audio = in_bt.has_key("has_audio") && (in_bt["has_audio"].get_string() == "true");

    // Lazy-initialize decoder and encoder on the first transcode call.
    if(!codec_initialized)
    {
        if(!in_bt.has_key("video_codec_name"))
            R_THROW(("Blob tree missing video_codec_name."));
        if(!in_bt.has_key("video_codec_parameters"))
            R_THROW(("Blob tree missing video_codec_parameters."));

        r_next_codec(in_bt, R_STORAGE_MEDIA_TYPE_VIDEO, video_codec);
        open_video_decoder();

        encoder = open_encoder();
        encoder_header = encoder->get_extradata();
        R_LOG_INFO("[TRANSCODE] Encoding with %s", encoder->name());

        float fr = (float)framerate_num / (float)framerate_den;
        try
        {
            output_video_codec_params = r_pipeline::build_video_codec_params(
                output_codec_name, encoder->get_extradata(), fr
            );
        }
        catch(const std::exception& ex)
        {
            R_LOG_WARNING("Could not build codec params at encoder init (will retry after first frame): %s", ex.what());
        }

        // Initialize audio transcoding if the input stream has audio.
        if(has_audio && in_bt.has_key("audio_codec_name") && in_bt.has_key("audio_codec_parameters"))
        {
            try
            {
                r_next_codec(in_bt, R_STORAGE_MEDIA_TYPE_AUDIO, audio_codec);
                open_audio_decoder();

                // Always transcode to AAC; bitrate scales with channel count.
                uint32_t audio_bitrate = (uint32_t)(64000 * audio_channels);
                audio_encoder = make_unique<r_audio_encoder>(
                    AV_CODEC_ID_AAC,
                    audio_bitrate,
                    audio_sample_rate,
                    audio_channels,
                    AV_SAMPLE_FMT_FLTP
                );

                audio_channel_buffers.assign(audio_channels, {});
                output_audio_codec_params = r_pipeline::build_audio_codec_params(
                    audio_encoder->get_extradata(),
                    audio_sample_rate,
                    audio_channels
                );

                audio_initialized = true;
                R_LOG_INFO("[TRANSCODE] Audio initialized: %s -> aac, rate=%d, channels=%d, frame_size=%d",
                           audio_codec.name.c_str(), audio_sample_rate,
                           audio_channels, audio_encoder->get_frame_size());
            }
            catch(const exception& ex) { leave_sound_out(ex); }
        }

        codec_initialized = true;
    }

    // Build the output blobtree with transcoded video and transcoded audio.
    r_blob_tree out_bt;
    out_bt["video_codec_name"]       = output_codec_name;
    out_bt["video_codec_parameters"] = output_video_codec_params;

    size_t n_frames     = in_bt.has_key("frames") ? in_bt["frames"].size() : 0;

    if(!as_recorded)
        out_frames.clear();
    auto add_frame = [&](r_storage_media_type type, int64_t ts, bool key, const r_packet_info& pi)
    {
        out_frames.push_back({type, ts, key, vector<uint8_t>(pi.data, pi.data + pi.size)});
    };

    // At its own time, counted in samples: the encoder returns the packet before the one it was just given. Its first is from
    // before the sound begins (the encoder's own delay), and is left out.
    auto add_sound = [&]()
    {
        auto pi = audio_encoder->get();
        if(pi.pts >= 0)
        {
            add_frame(R_STORAGE_MEDIA_TYPE_AUDIO, audio_first_ts + pi.pts * 1000LL / audio_sample_rate, true, pi);
            sound_given = true;
        }
    };

    // One AAC frame for every frame_size samples there are.
    auto encode_sound = [&]()
    {
        const int frame_size = audio_encoder->get_frame_size();
        while((int)audio_channel_buffers[0].size() >= frame_size)
        {
            // Pack FLTP buffer: [ch0 frame_size floats, ch1 frame_size floats, ...]
            vector<uint8_t> enc_buf(audio_channels * frame_size * sizeof(float));
            float* dst = reinterpret_cast<float*>(enc_buf.data());
            for(int ch = 0; ch < audio_channels; ++ch)
            {
                auto& chbuf = audio_channel_buffers[ch];
                memcpy(dst + ch * frame_size, chbuf.data(), frame_size * sizeof(float));
                chbuf.erase(chbuf.begin(), chbuf.begin() + frame_size);
            }

            audio_encoder->attach_buffer(enc_buf.data(), enc_buf.size(), audio_pts);
            audio_pts += frame_size;

            if(audio_encoder->encode() == R_CODEC_STATE_HAS_OUTPUT)
                add_sound();
        }
    };

    // The samples that don't make a frame yet, filled up with silence.
    auto fill_up_sound = [&]()
    {
        for(auto& samples : audio_channel_buffers)
            samples.resize(audio_encoder->get_frame_size(), 0.f);
        encode_sound();
    };

    // The rest of it.
    auto finish_sound = [&]()
    {
        if(audio_channel_buffers[0].empty() && audio_pts == 0)
            return;
        fill_up_sound();
        while(audio_encoder->flush() == R_CODEC_STATE_HAS_OUTPUT)
            add_sound();
    };

    // The time of a picture in the encoder's timebase units.
    auto picture_ts = [&](int64_t pts) { return first_ts + pts * 1000LL * (int64_t)framerate_den / (int64_t)framerate_num; };

    // Adds what the encoder gave: at its own time, since one that holds pictures back returns an earlier one than it was
    // just given.
    auto add_picture = [&]()
    {
        ++encoder_packets;
        auto pi = encoder->get();
        auto recorded = recorded_ts.find(pi.pts);
        add_frame(R_STORAGE_MEDIA_TYPE_VIDEO, recorded != recorded_ts.end() ? recorded->second : picture_ts(pi.pts), pi.key, pi);
        if(recorded != recorded_ts.end())
            recorded_ts.erase(recorded);
    };

    // Every packet is added, since those after it are built on it.
    auto encode_picture = [&](const vector<uint8_t>& yuv, int64_t pts)
    {
        ++encoder_pictures;
        encoder->attach_buffer(yuv.data(), yuv.size(), pts);
        while(encoder->encode() == R_CODEC_STATE_HAS_OUTPUT)
            add_picture();
    };

    // Pictures come out of the decoder in the order they are shown, each with the time it was recorded at. With B-frames
    // those times are out of order, so a few pictures wait and the times are given out in order.
    if(!as_recorded)
    {
        waiting.clear();
        waiting_times.clear();
        video_in = video_decoded = 0;
    }
    else if(begins_ms == -1)
        begins_ms = start_ms;
    const auto wanted_from = as_recorded ? begins_ms : start_ms;

    auto encode_next = [&]()
    {
        auto decoded = waiting.front();
        waiting.pop_front();
        const auto ts = *waiting_times.begin();
        waiting_times.erase(waiting_times.begin());

        // Record the first frame's timestamp so we can compute relative positions.
        if(first_ts == -1)
            first_ts = ts;

        if(as_recorded)
        {
            if(ts <= newest_ts)   // decoded again after a window that failed
                return;
            newest_ts = ts;
            next_pts = (max)(next_pts, (int64_t)0);
            recorded_ts[next_pts] = ts;
            encode_picture(*decoded, next_pts++);
            return;
        }

        // Convert relative ms timestamp to encoder timebase units (e.g. 1/30 s for 30fps),
        // using midpoint rounding: pts = (rel_ms * fps_num + 500 * fps_den) / (1000 * fps_den)
        int64_t relative_ts  = ts - first_ts;
        int64_t rescaled_pts = (relative_ts  * (int64_t)framerate_num
                                + 500LL       * (int64_t)framerate_den)
                               / (1000LL      * (int64_t)framerate_den);

        if(next_pts == -1)
            next_pts = rescaled_pts;

        // Drop: frame is behind where the encoder already is — discard it.
        if(rescaled_pts < next_pts)
            return;

        // Fill: input is ahead — duplicate the last encoded frame into the gap, from the window's start on.
        for(; rescaled_pts > next_pts && last_decoded_frame; ++next_pts)
        {
            if(picture_ts(next_pts) >= start_ms)
                encode_picture(*last_decoded_frame, next_pts);
        }

        // Encode the current frame at next_pts.
        encode_picture(*decoded, next_pts);
        last_decoded_frame = decoded;
        ++next_pts;
    };

    // The picture the decoder just gave. Its time is its own, not that of the frame just put in: some decoders hold a few
    // pictures back.
    auto take_picture = [&]()
    {
        ++video_decoded;

        // From the key frame at or before the window to its start, only the decoder needs the frames. They are never
        // encoded: the encoder's first picture is its key frame, and it has to be one the clip keeps.
        const auto picture_recorded_at = decoder->output_pts();
        if(picture_recorded_at < wanted_from)
            return;

        waiting.push_back(decoder->get(AV_PIX_FMT_YUV420P, output_width, output_height, 1));
        waiting_times.insert(picture_recorded_at);
        if(waiting.size() > MAX_REORDERED)
            encode_next();
    };
    const auto has_picture = [](r_codec_state s) { return s == R_CODEC_STATE_HAS_OUTPUT || s == R_CODEC_STATE_AGAIN_HAS_OUTPUT; };

    // The last picture of the window before can be up to half a picture later than it was recorded (picture_ts). Where this
    // window begins just after it, the sound from in between hasn't been in either.
    const int64_t sound_from = (audio_last_ts == -1) ? start_ms : start_ms - 500LL * framerate_den / framerate_num - 1;

    // The last window left the decoder emptied, or partway if it failed. This one begins at a key frame of its own, which
    // can be from before a change of codec that the last window went past.
    const bool other = r_next_codec(in_bt, R_STORAGE_MEDIA_TYPE_VIDEO, video_codec);
    if(as_recorded && other && decoder)
        while(has_picture(decoder->flush()))
            take_picture();
    if(other)
        decoder.reset();
    // What waits is from before this decoder's pictures, some of which may have been decoded before.
    if(as_recorded && !decoder)
        while(!waiting.empty())
            encode_next();
    if(!decoder && n_frames > 0)   // finish() has none to decode
        open_video_decoder();
    else if(decoder && !as_recorded)
        decoder->restart();
    if(audio_initialized && r_next_codec(in_bt, R_STORAGE_MEDIA_TYPE_AUDIO, audio_codec))
        change_sound();

    for(size_t fi = 0; fi < n_frames; ++fi)
    {
        check();

        if(!in_bt["frames"].has_index(fi)) continue;

        auto sid = in_bt["frames"][fi]["stream_id"].get_value<int>();
        auto ts  = in_bt["frames"][fi]["ts"].get_value<int64_t>();
        auto& frame_data = in_bt["frames"][fi]["data"].get_blob();

        // From here on the recording has another codec. The pictures from before come out first.
        if(sid == R_STORAGE_MEDIA_TYPE_VIDEO && r_next_codec(in_bt["frames"][fi], R_STORAGE_MEDIA_TYPE_VIDEO, video_codec))
        {
            while(has_picture(decoder->flush()))
                take_picture();
            R_LOG_INFO("[TRANSCODE] The recording goes on as %s", video_codec.name.c_str());
            open_video_decoder();
        }
        else if(sid == R_STORAGE_MEDIA_TYPE_AUDIO && audio_initialized && r_next_codec(in_bt["frames"][fi], R_STORAGE_MEDIA_TYPE_AUDIO, audio_codec))
            change_sound();

        if(sid == R_STORAGE_MEDIA_TYPE_VIDEO)
        {
            if(as_recorded && ts <= newest_in)   // from the key frame before this window: the decoder has had it
                continue;
            newest_in = ts;
            ++video_in;
            decoder->attach_buffer(frame_data.data(), frame_data.size(), ts);
            while(has_picture(decoder->decode()))
                take_picture();
        }
        else if(sid == R_STORAGE_MEDIA_TYPE_AUDIO && !audio_initialized && !sound_left_out)
        {
            sound_left_out = true;
            R_LOG_WARNING("[TRANSCODE] Without the recording's sound: it begins at %lld, and there was none where the pictures begin", (long long)ts);
        }
        // A window can begin before the end of the last one's sound: each packet goes in once.
        else if(sid == R_STORAGE_MEDIA_TYPE_AUDIO && audio_decoder && ts >= sound_from && ts > audio_last_ts)
        {
            audio_last_ts = ts;
            if(audio_first_ts == -1)
                audio_first_ts = ts;

            // The sound's time is counted in samples, so sound that wasn't recorded has to be counted too: without it, what
            // follows a gap would play as much too early.
            const int64_t due = (ts - audio_first_ts) * audio_sample_rate / 1000;
            const int64_t counted = audio_pts + (int64_t)audio_channel_buffers[0].size();
            const bool gap = due - counted > audio_sample_rate * AUDIO_GAP_MS / 1000;
            // And the other way round: where a camera's sound clock went back, more of it was recorded than the time it was
            // recorded in. What is too much is left out, or all that follows would play as much too late.
            if(counted - due > audio_sample_rate * AUDIO_GAP_MS / 1000)
                audio_too_much = true;
            if(gap)
            {
                // The last samples from before it stay there.
                if(!audio_channel_buffers[0].empty())
                    fill_up_sound();
                audio_pts = due;
            }

            shared_ptr<vector<uint8_t>> decoded;
            try
            {
                // A decoder blends each packet into the one after it: what was heard before a gap isn't heard again there.
                if(gap)
                    open_audio_decoder();
                // Opened with its first packet: this is where one that can't be opened throws.
                audio_decoder->attach_buffer(frame_data.data(), frame_data.size());
                auto dec_state = audio_decoder->decode();
                // FLTP: channels are stored sequentially in the returned buffer.
                if(dec_state == R_CODEC_STATE_HAS_OUTPUT || dec_state == R_CODEC_STATE_AGAIN_HAS_OUTPUT)
                    decoded = audio_decoder->get(AV_SAMPLE_FMT_FLTP, audio_sample_rate, audio_channels);
            }
            catch(const exception& ex) { leave_sound_out(ex); }

            if(decoded)
            {
                int nb_samples = (int)(decoded->size() / (audio_channels * sizeof(float)));
                const float* src = reinterpret_cast<const float*>(decoded->data());
                int skip = 0;
                if(audio_too_much)
                {
                    skip = (int)(max)((int64_t)0, (min)((int64_t)nb_samples, counted - due));
                    audio_too_much = skip == nb_samples;
                }
                for(int ch = 0; ch < audio_channels; ++ch)
                {
                    auto& chbuf = audio_channel_buffers[ch];
                    chbuf.insert(chbuf.end(), src + ch * nb_samples + skip, src + (ch + 1) * nb_samples);
                }

                encode_sound();
            }
        }
    }

    // What the decoder still holds.
    if(last)
    {
        while(decoder && has_picture(decoder->flush()))
            take_picture();
        while(!waiting.empty())
            encode_next();
    }

    // What the encoder still holds. (Graphics cards hold a picture or two.) No window is known to be the clip's last, so
    // each gets all of its own. An encoder takes no more once it's emptied (libx264 refuses, though FFmpeg says it goes
    // on), so a new one does. It is opened first: a clip has one header, so it has to make the same stream, and one that
    // finds no room on the card is libx264. Without one, the pictures come with the next window.
    auto ed = encoder->get_extradata();   // of the one that made these pictures
    if(as_recorded && last)
    {
        while(encoder->flush() == R_CODEC_STATE_HAS_OUTPUT)
            add_picture();
        ed = encoder->get_extradata();
        if(audio_initialized)
            finish_sound();
    }
    else if(!as_recorded && encoder_pictures > encoder_packets)
    {
        auto next = open_encoder();
        if(string(next->name()) == encoder->name() && next->get_extradata() == encoder_header)
        {
            while(encoder->flush() == R_CODEC_STATE_HAS_OUTPUT)
                add_picture();
            ed = encoder->get_extradata();
            encoder = std::move(next);
            encoder_pictures = encoder_packets = 0;
        }
        else
            R_LOG_WARNING("[TRANSCODE] %s holds %zu pictures back until the next window: no second one to go on with",
                          encoder->name(), encoder_pictures - encoder_packets);
    }

    // A chunk that mostly didn't decode would go out as the last good picture repeated (see Fill above).
    if(!as_recorded && transcode_mostly_failed(video_in, video_decoded))
        R_THROW(("Transcode failed: %zu of %zu video frames decoded.", video_decoded, video_in));

    // A decoder can refuse its parameters as late as at its first packet. A clip that never gets any sound doesn't promise it.
    const bool with_sound = audio_initialized && (sound_given || !sound_left_out);
    out_bt["has_audio"] = string(with_sound ? "true" : "false");
    if(with_sound)
    {
        out_bt["audio_codec_name"]       = string("aac");
        out_bt["audio_codec_parameters"] = output_audio_codec_params;
    }

    picture_given = picture_given || any_of(out_frames.begin(), out_frames.end(),
                                            [](const out_frame& f) { return f.type == R_STORAGE_MEDIA_TYPE_VIDEO; });
    if(as_recorded && !last && !picture_given)
        return out_bt;

    // In the order of their times: pictures wait for others, and sound gets ahead of them. A reader may take the first
    // frame's time as the clip's beginning.
    stable_sort(out_frames.begin(), out_frames.end(), [](const out_frame& a, const out_frame& b) { return a.ts < b.ts; });
    for(size_t fi = 0; fi < out_frames.size(); ++fi)
    {
        auto& frame = out_bt["frames"][fi];
        frame["stream_id"] = to_string((int)out_frames[fi].type);
        frame["ts"]        = to_string(out_frames[fi].ts);
        frame["key"]       = string(out_frames[fi].key ? "true" : "false");
        frame["data"]      = out_frames[fi].data;
    }

    // Some encoders (e.g. h264_mf on Windows) put SPS/PPS inline in IDR frames rather
    // than in global extradata. Detect this by checking AVCC num_sps==0 (ed[5] & 0x1F).
    // In that case, pull SPS/PPS from the first key frame and rebuild codec params.
    {
        bool avcc_no_sps = (ed.size() >= 7 && (ed[5] & 0x1F) == 0);
        bool needs_rebuild = output_video_codec_params.empty() || avcc_no_sps;
        if(needs_rebuild)
        {
            r_nullable<vector<uint8_t>> sps_nal;
            r_nullable<vector<uint8_t>> pps_nal;

            for(size_t fi = 0; fi < out_frames.size(); ++fi)
            {
                if(!out_frames[fi].key) continue;

                auto& fdata = out_frames[fi].data;
                auto sps = extract_annexb_nalu(fdata.data(), fdata.size(), 7); // SPS = type 7
                auto pps = extract_annexb_nalu(fdata.data(), fdata.size(), 8); // PPS = type 8

                if(!sps.empty() && !pps.empty())
                {
                    sps_nal = sps;
                    pps_nal = pps;
                    R_LOG_INFO("[TRANSCODE] Extracted SPS(%zu bytes) and PPS(%zu bytes) from key frame %zu",
                               sps.size(), pps.size(), fi);
                    break;
                }
            }

            if(!sps_nal.is_null() && !pps_nal.is_null())
            {
                try
                {
                    auto new_ed = r_pipeline::make_h264_avcc_extradata(sps_nal, pps_nal);
                    float fr = (float)framerate_num / (float)framerate_den;
                    output_video_codec_params = r_pipeline::build_video_codec_params(
                        output_codec_name, new_ed, fr
                    );
                    out_bt["video_codec_parameters"] = output_video_codec_params;
                    R_LOG_INFO("[TRANSCODE] Rebuilt codec params from inline SPS/PPS: %s",
                               output_video_codec_params.c_str());
                }
                catch(const std::exception& ex)
                {
                    R_LOG_WARNING("[TRANSCODE] Failed to rebuild codec params from inline SPS/PPS: %s", ex.what());
                }
            }
            else if(output_video_codec_params.empty())
            {
                // Last resort: try with whatever extradata the encoder has.
                float fr = (float)framerate_num / (float)framerate_den;
                try
                {
                    output_video_codec_params = r_pipeline::build_video_codec_params(
                        output_codec_name, ed, fr
                    );
                    out_bt["video_codec_parameters"] = output_video_codec_params;
                }
                catch(const std::exception& ex)
                {
                    R_LOG_WARNING("[TRANSCODE] Could not build codec params after encoding: %s", ex.what());
                }
            }
        }
    }

    out_frames.clear();
    return out_bt;
}
