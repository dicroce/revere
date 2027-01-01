#include "test_r_format_decoder.h"
#include "r_av/r_format_decoder.h"
#include "stream_probe_clips.h"
#include <cstdint>
#include <exception>
#include <vector>

using namespace r_av;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_format_decoder);

namespace
{

r_hw_accel in_software(AVCodecID)
{
    return r_hw_accel::none;
}

struct clip
{
    r_video_format format;
    vector<uint8_t> key_frame;
};

// The first picture of a clip, a key frame with its parameter sets in front of it: up to the next access unit
// delimiter (H.264 type 9, H.265 type 35).
clip first_picture(AVCodecID codec_id, const unsigned char* data, size_t size)
{
    clip c;
    c.format.codec_id = codec_id;
    const uint8_t delimiter = data[(data[2] == 1) ? 3 : 4];
    size_t end = size;
    for(size_t i = 5; i + 3 < size; ++i)
    {
        if(data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1 && data[i + 3] == delimiter)
        {
            end = data[i - 1] == 0 ? i - 1 : i;
            break;
        }
    }
    c.key_frame.assign(data, data + end);
    return c;
}

clip h264() { return first_picture(AV_CODEC_ID_H264, sp_h264_cb_h264, sp_h264_cb_h264_len); }
clip h264_other_parameters() { return first_picture(AV_CODEC_ID_H264, sp_h264_b_h264, sp_h264_b_h264_len); }
clip h265() { return first_picture(AV_CODEC_ID_HEVC, sp_h265_b0_h265, sp_h265_b0_h265_len); }

// Whether the picture comes out, asked for as View does for a still: the same key frame up to 10 times, because a
// decoder may hold its first pictures back.
bool shows(r_video_decoder& decoder, const clip& c)
{
    for(int i = 0; i < 10; ++i)
    {
        decoder.attach_buffer(c.key_frame.data(), c.key_frame.size());
        if(decoder.decode() == R_CODEC_STATE_HAS_OUTPUT)
            return decoder.input_width() == 64 && decoder.input_height() == 48 && decoder.get(AV_PIX_FMT_BGRA, 64, 48, 1) != nullptr;
    }
    return false;
}

}

void test_r_format_decoder::test_plays_both_codecs_in_turn()
{
    r_format_decoder fd(in_software);

    // As in View: live (H.265), a recording from the smaller stream (H.264), live again, and the recording again.
    RTF_ASSERT(fd.use(h265().format));
    RTF_ASSERT(shows(fd.raw(), h265()));
    RTF_ASSERT(fd.use(h264().format));
    RTF_ASSERT(shows(fd.raw(), h264()));
    RTF_ASSERT(fd.use(h265().format));
    RTF_ASSERT(shows(fd.raw(), h265()));
    RTF_ASSERT(fd.use(h264().format));
    RTF_ASSERT(shows(fd.raw(), h264()));
}

void test_r_format_decoder::test_one_decoder_cant_play_the_other_codec()
{
    // What View did: one decoder for everything. Without this, the test above would also pass with pictures any decoder
    // can show. Each gets only the other codec's, so nothing it held back can come out instead.
    r_video_decoder for_h265(AV_CODEC_ID_HEVC);
    RTF_ASSERT(!shows(for_h265, h264()));
    r_video_decoder for_h264(AV_CODEC_ID_H264);
    RTF_ASSERT(!shows(for_h264, h265()));
}

void test_r_format_decoder::test_same_codec_keeps_its_decoder()
{
    r_format_decoder fd(in_software);
    RTF_ASSERT(fd.use(h264().format));
    auto first = &fd.raw();
    RTF_ASSERT(shows(fd.raw(), h264()));
    RTF_ASSERT(!fd.use(h264().format));

    // Another profile, picture shape and parameter sets, which come with the key frame. A live picture and its own
    // recording may write theirs differently too: jumping between them must not make a decoder each time.
    auto other = h264_other_parameters();
    other.format.extradata = {0, 0, 0, 1, 0x67};
    RTF_ASSERT(!fd.use(other.format));
    RTF_ASSERT(&fd.raw() == first);
    RTF_ASSERT(shows(fd.raw(), other));
}

void test_r_format_decoder::test_no_decoder_for_the_codec()
{
    r_format_decoder fd(in_software);
    RTF_ASSERT_THROWS(fd.raw(), std::exception);
    RTF_ASSERT(fd.use(h264().format));

    RTF_ASSERT_THROWS(fd.use(r_video_format()), std::exception);
    // Not the old one, which would be fed the wrong pictures; and what it can play works again.
    RTF_ASSERT_THROWS(fd.raw(), std::exception);
    RTF_ASSERT(fd.use(h264().format));
    RTF_ASSERT(shows(fd.raw(), h264()));
}
