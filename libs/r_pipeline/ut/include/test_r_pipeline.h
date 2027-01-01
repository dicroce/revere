
#include "framework.h"

class test_r_pipeline : public test_fixture
{
public:
    RTF_FIXTURE(test_r_pipeline);
      TEST(test_r_pipeline::test_gst_source_h264_aac);
      TEST(test_r_pipeline::test_stream_info_get_video_codec_framerate);
      TEST(test_r_pipeline::test_rtsp_protocol_flags);
      TEST(test_r_pipeline::test_plugin_path_splits_at_the_platforms_separator);
      TEST(test_r_pipeline::test_rtsp_jitterbuffer_latency);
      TEST(test_r_pipeline::test_rtsp_teardown_timeout);
      TEST(test_r_pipeline::test_gst_source_stop_sends_teardown);
      TEST(test_r_pipeline::test_gst_source_stop_is_bounded_when_the_camera_stops_answering);
      TEST(test_r_pipeline::test_gst_source_stop_lets_go_of_rtspsrc_handlers);
      TEST(test_r_pipeline::test_gst_source_reports_a_camera_that_hangs_up);
      TEST(test_r_pipeline::test_gst_source_reports_a_refused_connection);
      TEST(test_r_pipeline::test_gst_source_reports_nothing_after_stop);
      TEST(test_r_pipeline::test_rtsp_probe_retry_over_udp);
      TEST(test_r_pipeline::test_g711_vendor_header_candidate);
      TEST(test_r_pipeline::test_g711_header_filter_header_stream);
      TEST(test_r_pipeline::test_g711_header_filter_normal_stream);
      TEST(test_r_pipeline::test_g711_header_filter_normal_stream_starting_with_00);
      TEST(test_r_pipeline::test_g711_header_filter_mixed_stream);
      TEST(test_r_pipeline::test_gst_source_strips_g711_vendor_header);
      TEST(test_r_pipeline::test_gst_source_describes_what_it_plays_now);
#if 0
      TEST(test_r_pipeline::test_gst_source_h265_aac);
      TEST(test_r_pipeline::test_gst_source_h264_mulaw);
      TEST(test_r_pipeline::test_gst_source_h265_mulaw);
      TEST(test_r_pipeline::test_gst_source_fetch_sdp);
      TEST(test_r_pipeline::test_gst_source_pull_real);
      TEST(test_r_pipeline::test_gst_source_bframes);
      TEST(test_r_pipeline::test_gst_source_fetch_bytes_per_second);
      TEST(test_r_pipeline::test_stream_info_get_info_frames);
      TEST(test_r_pipeline::test_stream_info_make_extradata);
      TEST(test_r_pipeline::test_stream_info_parse_h264_sps);
      TEST(test_r_pipeline::test_stream_info_parse_h265_sps);
#endif
    RTF_FIXTURE_END();

    virtual ~test_r_pipeline() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_gst_source_h264_aac();
    void test_stream_info_get_video_codec_framerate();
    void test_rtsp_protocol_flags();
    void test_plugin_path_splits_at_the_platforms_separator();
    void test_rtsp_jitterbuffer_latency();
    void test_rtsp_teardown_timeout();
    void test_gst_source_stop_sends_teardown();
    void test_gst_source_stop_is_bounded_when_the_camera_stops_answering();
    void test_gst_source_stop_lets_go_of_rtspsrc_handlers();
    void test_gst_source_reports_a_camera_that_hangs_up();
    void test_gst_source_reports_a_refused_connection();
    void test_gst_source_reports_nothing_after_stop();
    void test_rtsp_probe_retry_over_udp();
    void test_g711_vendor_header_candidate();
    void test_g711_header_filter_header_stream();
    void test_g711_header_filter_normal_stream();
    void test_g711_header_filter_normal_stream_starting_with_00();
    void test_g711_header_filter_mixed_stream();
    void test_gst_source_strips_g711_vendor_header();
    void test_gst_source_describes_what_it_plays_now();
#if 0
    void test_gst_source_h265_aac();
    void test_gst_source_h264_mulaw();
    void test_gst_source_h265_mulaw();
    void test_gst_source_fetch_sdp();
    void test_gst_source_pull_real();
    void test_gst_source_bframes();
    void test_gst_source_fetch_bytes_per_second();
    void test_stream_info_get_info_frames();
    void test_stream_info_make_extradata();
    void test_stream_info_parse_h264_sps();
    void test_stream_info_parse_h265_sps();
#endif
};
