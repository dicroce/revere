#include "test_r_substream.h"
#include "r_disco/r_substream.h"
#include "r_pipeline/r_stream_info.h"
#include <map>
#include <stdexcept>

using namespace std;
using namespace r_disco;
using namespace r_onvif;
using namespace r_pipeline;

REGISTER_TEST_FIXTURE(test_r_substream);

static onvif_profile_info _profile(const string& token, uint16_t w, uint16_t h, const string& encoding = "H264")
{
    onvif_profile_info p;
    p.token = token;
    p.encoding = encoding;
    p.width = w;
    p.height = h;
    p.video_source_token = "VideoSource_1";
    return p;
}

// What a usable substream's probe sees: 15 fps H.264, a keyframe every second, no B-frames.
static r_stream_probe_result _good(uint16_t w, uint16_t h)
{
    r_stream_probe_result r;
    r.answered = true;
    r.received_video = true;
    r.encoding = H264_ENCODING;
    r.width = w;
    r.height = h;
    r.frames = 45;
    r.key_frames = 3;
    r.fps = 15.0;
    r.key_interval_ms = 1000;
    return r;
}

// A stand-in camera: each profile's URL, each URL's probe, and the URLs it was asked to probe, in order.
struct fake_camera
{
    map<string, string> uris;
    map<string, r_stream_probe_result> probes;
    vector<string> probed;
    vector<string> asked_uri;

    r_substream_camera ops()
    {
        r_substream_camera c;
        c.stream_uri = [this](const onvif_profile_token& token) -> string {
            asked_uri.push_back(token);
            auto it = uris.find(token);
            if(it == uris.end())
                throw runtime_error("GetStreamUri failed");
            return it->second;
        };
        c.probe = [this](const string& url) {
            probed.push_back(url);
            auto it = probes.find(url);
            return it == probes.end() ? r_stream_probe_result() : it->second;
        };
        return c;
    }
};

// A 2560x1920 main with a 640x480 and a 1280x960 profile of the same sensor (640x480 ranks first).
static vector<onvif_profile_info> _reolink()
{
    return {_profile("Main", 2560, 1920), _profile("Sub", 640, 480), _profile("Mid", 1280, 960)};
}

void test_r_substream::test_picks_the_best_candidate_that_passes()
{
    fake_camera cam;
    cam.uris = {{"Sub", "rtsp://cam/sub"}, {"Mid", "rtsp://cam/mid"}};
    cam.probes = {{"rtsp://cam/sub", _good(640, 480)}, {"rtsp://cam/mid", _good(1280, 960)}};
    auto profiles = _reolink();
    auto c = find_substream(profiles, profiles[0], 2560, 1920, cam.ops());
    RTF_ASSERT(c.found);
    RTF_ASSERT(c.reason.empty());
    RTF_ASSERT(c.profile.token == "Sub");
    RTF_ASSERT(c.rtsp_url == "rtsp://cam/sub");
    RTF_ASSERT_EQUAL(c.probe.width, 640);
    RTF_ASSERT_EQUAL(c.probe.key_interval_ms, 1000);
    RTF_ASSERT(!c.anamorphic);
    // Only the one it chose was opened.
    RTF_ASSERT(cam.probed == vector<string>{"rtsp://cam/sub"});
}

void test_r_substream::test_tries_the_next_when_the_best_fails()
{
    fake_camera cam;
    cam.uris = {{"Sub", "rtsp://cam/sub"}, {"Mid", "rtsp://cam/mid"}};
    auto b_frames = _good(640, 480);
    b_frames.b_slices = true;
    cam.probes = {{"rtsp://cam/sub", b_frames}, {"rtsp://cam/mid", _good(1280, 960)}};
    auto profiles = _reolink();
    auto c = find_substream(profiles, profiles[0], 2560, 1920, cam.ops());
    RTF_ASSERT(c.found);
    RTF_ASSERT(c.profile.token == "Mid");
    RTF_ASSERT(c.rtsp_url == "rtsp://cam/mid");
    RTF_ASSERT((cam.probed == vector<string>{"rtsp://cam/sub", "rtsp://cam/mid"}));
}

void test_r_substream::test_none_gives_the_best_candidates_reason()
{
    fake_camera cam;
    cam.uris = {{"Sub", "rtsp://cam/sub"}, {"Mid", "rtsp://cam/mid"}};
    auto b_frames = _good(640, 480);
    b_frames.b_slices = true;
    auto slow = _good(1280, 960);
    slow.fps = 2.0;
    cam.probes = {{"rtsp://cam/sub", b_frames}, {"rtsp://cam/mid", slow}};
    auto profiles = _reolink();
    auto c = find_substream(profiles, profiles[0], 2560, 1920, cam.ops());
    RTF_ASSERT(!c.found);
    RTF_ASSERT(c.reason == "uses B-frames");
    RTF_ASSERT(c.rtsp_url.empty());
}

void test_r_substream::test_no_candidates_opens_nothing()
{
    // A single stream, and one that's too big to be a substream: nothing to try.
    fake_camera cam;
    vector<onvif_profile_info> profiles = {_profile("Main", 1920, 1080), _profile("Big", 1920, 1080)};
    auto c = find_substream(profiles, profiles[0], 1920, 1080, cam.ops());
    RTF_ASSERT(!c.found);
    RTF_ASSERT(c.reason == "no smaller stream");
    RTF_ASSERT(cam.asked_uri.empty());
    RTF_ASSERT(cam.probed.empty());
}

void test_r_substream::test_no_stream_address()
{
    // The best candidate's address can't be had (GetStreamUri throws); the next one is a stream the camera never answers on.
    fake_camera cam;
    cam.uris = {{"Mid", "rtsp://cam/mid"}};
    auto profiles = _reolink();
    auto c = find_substream(profiles, profiles[0], 2560, 1920, cam.ops());
    RTF_ASSERT(!c.found);
    RTF_ASSERT(c.reason == "no stream address");
    RTF_ASSERT((cam.asked_uri == vector<string>{"Sub", "Mid"}));
    RTF_ASSERT(cam.probed == vector<string>{"rtsp://cam/mid"});

    // An empty address counts the same, and isn't probed.
    fake_camera blank;
    blank.uris = {{"Sub", ""}, {"Mid", ""}};
    auto b = find_substream(profiles, profiles[0], 2560, 1920, blank.ops());
    RTF_ASSERT(b.reason == "no stream address");
    RTF_ASSERT(blank.probed.empty());
}

void test_r_substream::test_probes_at_most_the_limit()
{
    // Three candidates, none usable: only SUBSTREAM_MAX_PROBES are opened.
    fake_camera cam;
    auto profiles = _reolink();
    profiles.push_back(_profile("Small", 352, 288));
    for(auto& p : profiles)
        cam.uris[p.token] = "rtsp://cam/" + p.token;
    auto c = find_substream(profiles, profiles[0], 2560, 1920, cam.ops());
    RTF_ASSERT(!c.found);
    RTF_ASSERT(c.reason == "camera didn't answer");
    RTF_ASSERT_EQUAL((int)cam.probed.size(), SUBSTREAM_MAX_PROBES);
}

void test_r_substream::test_squeezed_picture_is_kept()
{
    // A 16:9 main with a 704x576 substream of the same view: usable, and marked as squeezed.
    fake_camera cam;
    cam.uris = {{"Sub", "rtsp://cam/sub"}};
    cam.probes = {{"rtsp://cam/sub", _good(704, 576)}};
    vector<onvif_profile_info> profiles = {_profile("Main", 1920, 1080), _profile("Sub", 704, 576)};
    auto c = find_substream(profiles, profiles[0], 1920, 1080, cam.ops());
    RTF_ASSERT(c.found);
    RTF_ASSERT(c.anamorphic);
}

// What a found substream leaves on the camera: on, ok, and the profile, address, codec and the size the SPS gave.
void test_r_substream::test_set_records_the_pick()
{
    r_substream_choice choice;
    choice.found = true;
    choice.profile = _profile("sub_1", 704, 396);  // what ONVIF said
    choice.rtsp_url = "rtsp://10.0.0.5/sub";
    choice.probe = _good(640, 352);                 // what the stream really is
    choice.probe.key_interval_ms = 2000;

    r_camera camera;
    substream_clear(camera, "no smaller stream");  // an earlier answer is replaced
    camera.sub_analysis = 1;                       // chosen earlier: finding the substream again keeps it
    substream_set(camera, choice, "H264", "sprop-parameter-sets=AAAA,BBBB", 90000);
    RTF_ASSERT_EQUAL(camera.sub_analysis.value(), 1);

    RTF_ASSERT(substream_on(camera));
    RTF_ASSERT(camera.sub_status.value() == "ok");
    RTF_ASSERT(camera.sub_onvif_profile_token.value() == "sub_1");
    RTF_ASSERT(camera.sub_rtsp_url.value() == "rtsp://10.0.0.5/sub");
    RTF_ASSERT(camera.sub_video_codec.value() == "H264");
    RTF_ASSERT(camera.sub_video_codec_parameters.value() == "sprop-parameter-sets=AAAA,BBBB");
    RTF_ASSERT_EQUAL(camera.sub_video_timebase.value(), 90000);
    RTF_ASSERT_EQUAL(camera.sub_width.value(), 640);
    RTF_ASSERT_EQUAL(camera.sub_height.value(), 352);  // the stream's own size, not the profile's
    RTF_ASSERT_EQUAL(camera.sub_key_interval_ms.value(), 2000);

    // A probe that saw one keyframe leaves the interval unset, not -1.
    choice.probe.key_interval_ms = -1;
    substream_set(camera, choice, "H264", "x", 90000);
    RTF_ASSERT(camera.sub_key_interval_ms.is_null());
}

// No substream: off, the reason in the settings' words, and nothing left of an earlier pick.
void test_r_substream::test_clear_goes_back_to_main()
{
    r_substream_choice choice;
    choice.found = true;
    choice.profile = _profile("sub_1", 640, 360);
    choice.rtsp_url = "rtsp://10.0.0.5/sub";
    choice.probe = _good(640, 360);

    r_camera camera;
    substream_set(camera, choice, "H264", "p", 90000);
    camera.sub_analysis = 1;                                // asked for; gone with the substream
    substream_clear(camera, "uses B-frames");

    RTF_ASSERT(!substream_on(camera));
    RTF_ASSERT(camera.sub_mode.value() == "off");
    RTF_ASSERT(camera.sub_status.value() == "none: uses B-frames");
    RTF_ASSERT(camera.sub_onvif_profile_token.is_null());
    RTF_ASSERT(camera.sub_rtsp_url.is_null());
    RTF_ASSERT(camera.sub_video_codec.is_null());
    RTF_ASSERT(camera.sub_video_codec_parameters.is_null());
    RTF_ASSERT(camera.sub_video_timebase.is_null());
    RTF_ASSERT(camera.sub_width.is_null());
    RTF_ASSERT(camera.sub_height.is_null());
    RTF_ASSERT(camera.sub_key_interval_ms.is_null());
    RTF_ASSERT(!camera.sub_analysis.is_null());
    RTF_ASSERT_EQUAL(camera.sub_analysis.value(), 0);       // nothing to find motion in
}

// A copy takes every substream field and nothing else of the camera.
void test_r_substream::test_copy_takes_only_the_substream()
{
    r_substream_choice choice;
    choice.found = true;
    choice.profile = _profile("sub_1", 640, 360);
    choice.rtsp_url = "rtsp://10.0.0.5/sub";
    choice.probe = _good(640, 360);
    r_camera from;
    from.friendly_name = string("from");
    substream_set(from, choice, "H264", "p", 90000);

    from.sub_analysis = 1;
    r_camera to;
    to.friendly_name = string("to");
    substream_clear(to, "uses B-frames");
    substream_copy(from, to);
    RTF_ASSERT_EQUAL(to.sub_analysis.value(), 1);

    RTF_ASSERT(to.friendly_name.value() == "to");
    RTF_ASSERT(substream_on(to));
    RTF_ASSERT(to.sub_status.value() == "ok");
    RTF_ASSERT(to.sub_rtsp_url.value() == "rtsp://10.0.0.5/sub");
    RTF_ASSERT_EQUAL(to.sub_width.value(), 640);
    RTF_ASSERT_EQUAL(to.sub_key_interval_ms.value(), 1000);

    // And a "none" copies over a pick: the camera goes back to main with the reason.
    r_camera none;
    substream_clear(none, "no smaller stream");
    substream_copy(none, to);
    RTF_ASSERT(!substream_on(to));
    RTF_ASSERT(to.sub_status.value() == "none: no smaller stream");
    RTF_ASSERT(to.sub_rtsp_url.is_null());
}

// A camera with a smaller stream records main unless it is set to record the smaller one: the recording's picture
// size is main's, whichever stream its motion is found in.
void test_r_substream::test_the_recordings_picture_size_is_the_recorded_streams()
{
    const string params = "sprop-parameter-sets=Z2QACqzZRifmwFqAgICgAAB9IAAXcAHiRLLA,aOvjyyLA";
    const auto main_size = main_picture_size("H264", params);
    RTF_ASSERT(main_size.first > 0 && main_size.second > 0);

    r_camera camera;
    RTF_ASSERT(recorded_picture_size(camera) == (std::pair<uint16_t, uint16_t>(0, 0)));
    camera.video_codec.set_value("H264");
    camera.video_codec_parameters.set_value(params);
    RTF_ASSERT(recorded_picture_size(camera) == main_size);

    // A smaller stream that is on (its motion may be found there): still main's.
    camera.sub_mode.set_value("on");
    camera.sub_status.set_value("ok");
    camera.sub_width.set_value(640);
    camera.sub_height.set_value(368);
    camera.sub_analysis.set_value(1);
    RTF_ASSERT(recorded_picture_size(camera) == main_size);

    // Set to record the smaller stream: its size; main's again when the smaller one's isn't known.
    camera.record_from.set_value("sub");
    RTF_ASSERT(recorded_picture_size(camera) == (std::pair<uint16_t, uint16_t>(640, 368)));
    camera.sub_height.set_value(0);
    RTF_ASSERT(recorded_picture_size(camera) == main_size);
    camera.sub_height = r_utils::r_nullable<int>();
    RTF_ASSERT(recorded_picture_size(camera) == main_size);
    camera.record_from.set_value("main");
    camera.sub_height.set_value(368);
    RTF_ASSERT(recorded_picture_size(camera) == main_size);
}

// The camera moved: the same stream at a new address is followed; a changed codec or size drops it, with the reason.
void test_r_substream::test_follow_keeps_the_same_stream()
{
    const string params = "sprop-parameter-sets=Z2QACqzZRifmwFqAgICgAAB9IAAXcAHiRLLA,aOvjyyLA";
    auto size = main_picture_size("H264", params);

    r_substream_choice choice;
    choice.found = true;
    choice.profile = _profile("sub_1", size.first, size.second);
    choice.rtsp_url = "rtsp://10.0.0.5/sub";
    choice.probe = _good(size.first, size.second);

    r_camera camera;
    substream_set(camera, choice, "H264", params, 90000);

    // Same stream, new address (and the SPS bytes may differ).
    RTF_ASSERT(substream_follow(camera, "rtsp://10.0.0.9/sub", "H264", params));
    RTF_ASSERT(substream_on(camera));
    RTF_ASSERT(camera.sub_rtsp_url.value() == "rtsp://10.0.0.9/sub");

    // The camera now sends H.265 there: not the stream that was checked.
    RTF_ASSERT(!substream_follow(camera, "rtsp://10.0.0.9/sub", "H265", "sprop-sps=AAAA"));
    RTF_ASSERT(!substream_on(camera));
    RTF_ASSERT(camera.sub_status.value() == "none: camera changed the stream");
    RTF_ASSERT(camera.sub_rtsp_url.is_null());

    // A substream that is off isn't touched.
    r_camera off;
    substream_clear(off, "no smaller stream");
    RTF_ASSERT(substream_follow(off, "rtsp://10.0.0.9/sub", "H264", params));
    RTF_ASSERT(off.sub_status.value() == "none: no smaller stream");
    RTF_ASSERT(off.sub_rtsp_url.is_null());
}

// A different picture size under the same codec is a different stream too.
void test_r_substream::test_follow_drops_a_resized_stream()
{
    const string params = "sprop-parameter-sets=Z2QACqzZRifmwFqAgICgAAB9IAAXcAHiRLLA,aOvjyyLA";
    auto size = main_picture_size("H264", params);

    r_substream_choice choice;
    choice.found = true;
    choice.profile = _profile("sub_1", size.first, size.second);
    choice.rtsp_url = "rtsp://10.0.0.5/sub";
    choice.probe = _good(size.first, size.second);

    r_camera camera;
    substream_set(camera, choice, "H264", params, 90000);
    camera.sub_width.set_value(size.first / 2);  // as if it had been stored at half the size

    RTF_ASSERT(!substream_follow(camera, "rtsp://10.0.0.9/sub", "H264", params));
    RTF_ASSERT(camera.sub_status.value() == "none: camera changed the stream");
}

// A camera whose description carries no SPS (no sprop) can't say its size: that isn't a change. The address follows,
// the stored parameters (which have the SPS) stay, and a different codec is still a change.
void test_r_substream::test_follow_without_an_sps_is_not_a_change()
{
    const string params = "sprop-parameter-sets=Z2QACqzZRifmwFqAgICgAAB9IAAXcAHiRLLA,aOvjyyLA";
    auto size = main_picture_size("H264", params);

    r_substream_choice choice;
    choice.found = true;
    choice.profile = _profile("sub_1", size.first, size.second);
    choice.rtsp_url = "rtsp://10.0.0.5/sub";
    choice.probe = _good(size.first, size.second);

    r_camera camera;
    substream_set(camera, choice, "H264", params, 90000);

    RTF_ASSERT(substream_follow(camera, "rtsp://10.0.0.9/sub", "H264", "packetization-mode=1"));
    RTF_ASSERT(substream_on(camera));
    RTF_ASSERT(camera.sub_rtsp_url.value() == "rtsp://10.0.0.9/sub");
    RTF_ASSERT(camera.sub_video_codec_parameters.value() == params);
    RTF_ASSERT_EQUAL(camera.sub_width.value(), size.first);

    RTF_ASSERT(!substream_follow(camera, "rtsp://10.0.0.9/sub", "H265", ""));
    RTF_ASSERT(!substream_on(camera));
}

// A substream found while a stream's coded size was read (640 x 368 for a 640 x 360 picture) is still that stream: it
// is kept, and its stored size put right. The names are in small letters, as a camera's codec is stored.
void test_r_substream::test_follow_keeps_a_stream_stored_with_its_coded_size()
{
    // x264's SPS and PPS for a 640 x 360 picture.
    const string params = "sprop-parameter-sets=Z0LAFtkAoC/5cBEAAAMAAQAAAwAeDxYuSA==,aMuDyyA=";
    auto size = main_picture_size("h264", params);
    RTF_ASSERT_EQUAL(size.first, 640);
    RTF_ASSERT_EQUAL(size.second, 360);

    r_substream_choice choice;
    choice.found = true;
    choice.profile = _profile("sub_1", 640, 360);
    choice.rtsp_url = "rtsp://10.0.0.5/sub";
    choice.probe = _good(640, 368);

    r_camera camera;
    substream_set(camera, choice, "h264", params, 90000);
    RTF_ASSERT_EQUAL(camera.sub_height.value(), 368);

    RTF_ASSERT(substream_follow(camera, "rtsp://10.0.0.9/sub", "h264", params));
    RTF_ASSERT(substream_on(camera));
    RTF_ASSERT(camera.sub_rtsp_url.value() == "rtsp://10.0.0.9/sub");
    RTF_ASSERT_EQUAL(camera.sub_width.value(), 640);
    RTF_ASSERT_EQUAL(camera.sub_height.value(), 360);

    // Stored at another size altogether, it is a different stream, in small letters too.
    camera.sub_height.set_value(480);
    RTF_ASSERT(!substream_follow(camera, "rtsp://10.0.0.9/sub", "h264", params));
    RTF_ASSERT(camera.sub_status.value() == "none: camera changed the stream");

    RTF_ASSERT(stored_size_is(360, 360));
    RTF_ASSERT(stored_size_is(368, 360));    // H.264: whole 16-pixel macroblocks
    RTF_ASSERT(stored_size_is(1088, 1080));
    RTF_ASSERT(!stored_size_is(376, 360));   // a whole block more than padding adds
    RTF_ASSERT(!stored_size_is(365, 360));   // not a size a stream is coded at
    RTF_ASSERT(!stored_size_is(352, 360));   // smaller than the picture
    RTF_ASSERT(!stored_size_is(480, 360));
    RTF_ASSERT(!stored_size_is(8, 0));
}

// Which profile is main: the one with the stored token; else the largest, the first of equals.
void test_r_substream::test_main_profile_index()
{
    vector<onvif_profile_info> profiles = {
        _profile("small", 640, 480),
        _profile("big_a", 2560, 1920),
        _profile("big_b", 2560, 1920),
        _profile("mid", 1280, 720)
    };
    r_utils::r_nullable<string> none;
    RTF_ASSERT_EQUAL(main_profile_index(profiles, none), (size_t)1);      // the largest; a tie goes to the first
    RTF_ASSERT_EQUAL(main_profile_index(profiles, r_utils::r_nullable<string>(string("mid"))), (size_t)3);   // the stored token
    RTF_ASSERT_EQUAL(main_profile_index(profiles, r_utils::r_nullable<string>(string("small"))), (size_t)0);
    RTF_ASSERT_EQUAL(main_profile_index(profiles, r_utils::r_nullable<string>(string("gone"))), (size_t)1);  // not there: the largest
    RTF_ASSERT_EQUAL(main_profile_index({}, none), (size_t)0);
}

// Which profile a camera is recorded from, when that wasn't stored: a clear match or none, never the largest for want of
// a better one.
void test_r_substream::test_the_recorded_profile_is_found_or_none()
{
    // A 640 x 360 picture.
    const string params = "sprop-parameter-sets=Z0LAFtkAoC/5cBEAAAMAAQAAAwAeDxYuSA==,aMuDyyA=";
    r_camera camera;
    camera.rtsp_url.set_value("rtsp://10.0.0.5:554/Streaming/Channels/102?transportmode=unicast");
    camera.video_codec.set_value("h264");
    camera.video_codec_parameters.set_value(params);

    map<string, string> urls = {{"large", "rtsp://10.0.0.9:554/Streaming/Channels/101?transportmode=unicast"},
                                {"mid", "rtsp://10.0.0.9:554/Streaming/Channels/103?transportmode=unicast"},
                                {"small", "rtsp://user:p@ss@10.0.0.9:8554/Streaming/Channels/102?transportmode=unicast"}};
    auto uri = [&urls](const onvif_profile_token& token) {
        if(urls[token].empty())
            throw runtime_error("no address for it");
        return urls[token];
    };
    auto found = [&](const vector<onvif_profile_info>& profiles) {
        auto token = recorded_profile(camera, profiles, uri);
        return token.is_null() ? string("(none)") : token.value();
    };
    const vector<onvif_profile_info> profiles = {_profile("large", 2560, 1920), _profile("mid", 640, 360), _profile("small", 320, 240)};

    // By its address: whatever the host, the port and the login. It wins over a picture size.
    RTF_ASSERT_EQUAL(found(profiles), string("small"));
    // One that gives no address doesn't stop the others.
    urls["large"] = "";
    RTF_ASSERT_EQUAL(found(profiles), string("small"));

    // No address is the stored one (this camera makes a new one each time): the only one with the codec and the size.
    urls["small"] = "rtsp://10.0.0.9:554/session/7741";
    RTF_ASSERT_EQUAL(found(profiles), string("mid"));
    // Two with that size, none with it, or that size with another codec: not known.
    RTF_ASSERT_EQUAL(found({_profile("large", 2560, 1920), _profile("mid", 640, 360), _profile("small", 640, 360)}), string("(none)"));
    RTF_ASSERT_EQUAL(found({_profile("large", 2560, 1920), _profile("mid", 1280, 720), _profile("small", 320, 240)}), string("(none)"));
    {
        auto other = profiles;
        other[1].encoding = "H265";
        RTF_ASSERT_EQUAL(found(other), string("(none)"));
    }
    // Every profile gives the stored address: among those, the size again.
    for(auto& u : urls)
        u.second = "rtsp://10.0.0.9:554/Streaming/Channels/102?transportmode=unicast";
    RTF_ASSERT_EQUAL(found(profiles), string("mid"));
    // ... and only among those.
    urls["mid"] = "rtsp://10.0.0.9:554/other";
    RTF_ASSERT_EQUAL(found(profiles), string("(none)"));

    // Nothing stored to compare with.
    camera.rtsp_url.clear();
    camera.video_codec_parameters.set_value("sprop-parameter-sets=AAAA,BBBB");
    RTF_ASSERT_EQUAL(found(profiles), string("(none)"));
    camera.video_codec_parameters.clear();
    RTF_ASSERT_EQUAL(found(profiles), string("(none)"));
    // With one profile there's nothing to tell apart, and with none nothing to find.
    RTF_ASSERT_EQUAL(found({_profile("large", 2560, 1920)}), string("large"));
    RTF_ASSERT_EQUAL(found({}), string("(none)"));
}

// Main's size comes from the SPS in its codec parameters, for either codec; junk reads as 0 x 0.
void test_r_substream::test_main_picture_size()
{
    const string params = "sprop-parameter-sets=Z2QACqzZRifmwFqAgICgAAB9IAAXcAHiRLLA,aOvjyyLA";
    auto expected = parse_h264_sps(get_h264_sps(params).value());
    RTF_ASSERT(expected.width > 0 && expected.height > 0);

    auto size = main_picture_size("H264", params);
    RTF_ASSERT_EQUAL(size.first, expected.width);
    RTF_ASSERT_EQUAL(size.second, expected.height);

    // As a camera's codec is stored and passed: in small letters.
    auto stored = main_picture_size("h264", params);
    RTF_ASSERT_EQUAL(stored.first, expected.width);
    RTF_ASSERT_EQUAL(stored.second, expected.height);
    RTF_ASSERT_EQUAL(main_picture_size("h265", "sprop-sps=QgEBBAgAAAMAnggAAAMAAD+QAKBALSyys0kmV4C3AgIABAAAAwAEAAADADwg").second, 360);
    RTF_ASSERT_EQUAL(main_picture_size("h265", params).first, 0);

    // An H.265 stream's size comes from its own SPS (a 640 x 360 one, from x265).
    auto h265 = main_picture_size("H265", "sprop-sps=QgEBBAgAAAMAnggAAAMAAD+QAKBALSyys0kmV4C3AgIABAAAAwAEAAADADwg");
    RTF_ASSERT_EQUAL(h265.first, 640);
    RTF_ASSERT_EQUAL(h265.second, 360);
    RTF_ASSERT_EQUAL(main_picture_size("H264", "sprop-sps=QgEBBAgAAAMAnggAAAMAAD+QAKBALSyys0kmV4C3AgIABAAAAwAEAAADADwg").first, 0);

    RTF_ASSERT_EQUAL(main_picture_size("H264", "").first, 0);
    RTF_ASSERT_EQUAL(main_picture_size("H264", "nothing here").second, 0);
    RTF_ASSERT_EQUAL(main_picture_size("MJPEG", params).first, 0);
    RTF_ASSERT_EQUAL(main_picture_size("H265", params).first, 0);  // an H.264 SPS isn't an H.265 one
}

// How a stream reads in the camera's settings.
void test_r_substream::test_stream_titles()
{
    const string dot = "  \xC2\xB7  ", times = " \xC3\x97 ";
    RTF_ASSERT(stream_title("H264", 2560, 1440) == "H.264" + dot + "2560" + times + "1440");
    RTF_ASSERT(stream_title("H265", 640, 480) == "H.265" + dot + "640" + times + "480");
    RTF_ASSERT(stream_title("mjpeg", 640, 480) == "MJPEG" + dot + "640" + times + "480");
    RTF_ASSERT(stream_title("H264", 0, 0) == "H.264");                    // no size known
    RTF_ASSERT(stream_title("H264", 640, 0) == "H.264");
    RTF_ASSERT(stream_title("", 640, 480) == "640" + times + "480");     // no codec known
    RTF_ASSERT(stream_title("", 0, 0).empty());

    r_camera camera;
    RTF_ASSERT(substream_title(camera).empty());
    r_substream_choice choice;
    choice.found = true;
    choice.profile = _profile("sub_1", 640, 360);
    choice.rtsp_url = "rtsp://10.0.0.5/sub";
    choice.probe = _good(640, 352);
    substream_set(camera, choice, "H264", "p", 90000);
    RTF_ASSERT(substream_title(camera) == "H.264" + dot + "640" + times + "352");
}

// The reason a camera has no substream, from its status.
void test_r_substream::test_none_reason()
{
    r_camera camera;
    RTF_ASSERT(substream_none_reason(camera).empty());                    // never checked
    substream_clear(camera, "uses B-frames");
    RTF_ASSERT(substream_none_reason(camera) == "uses B-frames");
    camera.sub_status = string("none:camera allows one stream at a time");   // without the space
    RTF_ASSERT(substream_none_reason(camera) == "camera allows one stream at a time");
    camera.sub_status = string("ok");
    RTF_ASSERT(substream_none_reason(camera).empty());
    camera.sub_status = string("pending");
    RTF_ASSERT(substream_none_reason(camera).empty());
    camera.sub_status = string("none: ");
    RTF_ASSERT(substream_none_reason(camera).empty());
    camera.sub_status = string("note: not a none");        // starts like one, isn't
    RTF_ASSERT(substream_none_reason(camera).empty());
    camera.sub_status = string("none");                    // no colon
    RTF_ASSERT(substream_none_reason(camera).empty());
}

// What the camera's settings should say for each reason check_substream gives.
void test_r_substream::test_reason_hints()
{
    for(auto reason : {"keyframes too far apart", "uses B-frames", "frame rate too low", "too large", "not H.264 or H.265",
                       "no video", "camera didn't answer", "no smaller stream"})
        RTF_ASSERT(!substream_reason_hint(reason).empty());
    RTF_ASSERT(substream_reason_hint("keyframes too far apart").find("I-frame interval") != string::npos);
    RTF_ASSERT(substream_reason_hint("").empty());
    RTF_ASSERT(substream_reason_hint("something new").empty());      // nothing made up for an unknown reason
}
