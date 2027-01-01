
#include "framework.h"

class test_r_http : public test_fixture
{
public:
    RTF_FIXTURE(test_r_http);
      TEST(test_r_http::test_client_request_default_ctor);
      TEST(test_r_http::test_client_request_copy_ctor);
      TEST(test_r_http::test_client_request_assignment_op);
      TEST(test_r_http::test_client_request_write_request);
      TEST(test_r_http::test_client_response_default_constructor);
      TEST(test_r_http::test_client_response_receive);
      TEST(test_r_http::test_client_response_streaming);
      TEST(test_r_http::test_server_response_chunk_framing);
      TEST(test_r_http::test_server_response_empty_body);
      TEST(test_r_http::test_server_response_every_status_code);
      TEST(test_r_http::test_client_response_100_continue);
      TEST(test_r_http::test_client_response_multi_part);
      TEST(test_r_http::test_client_request_chunked_single);
      TEST(test_r_http::test_client_request_chunked_multiple);
      TEST(test_r_http::test_server_request_chunked_accumulate);
      TEST(test_r_http::test_server_request_chunked_callback);
      TEST(test_r_http::test_server_request_max_body);
      TEST(test_r_http::test_server_request_chunked_max_body);
      TEST(test_r_http::test_server_request_line_is_not_a_header);
      TEST(test_r_http::test_web_server_max_request_body);
      TEST(test_r_http::test_server_request_read_deadline);
      TEST(test_r_http::test_web_server_read_deadline);
      TEST(test_r_http::test_server_request_header_deadline);
      TEST(test_r_http::test_web_server_header_deadline);
      TEST(test_r_http::test_web_server_peer_limits);
      TEST(test_r_http::test_web_server_loopback_not_limited);
      TEST(test_r_http::test_web_server_skips_abandoned_request);
      TEST(test_r_http::test_web_server_busy_503);
      TEST(test_r_http::test_web_server_busy_503_trickling_client);
      TEST(test_r_http::test_web_server_immediate_start_stop);
      TEST(test_r_http::test_web_server_port_taken);
      TEST(test_r_http::test_web_server_request_check);
      TEST(test_r_http::test_web_server_destroyed_with_request_in_flight);
      TEST(test_r_http::test_web_server_https);
      TEST(test_r_http::test_a_file_is_sent_however_long_it_takes);
      TEST(test_r_http::test_a_file_nobody_takes);
      TEST(test_r_http::test_a_file_over_2_gb);
      TEST(test_r_http::test_tls_peer_closed);
      TEST(test_r_http::test_tls_peer_closed_partial_record);
      TEST(test_r_http::test_tls_peer_closed_before_handshake);
      TEST(test_r_http::test_web_server_https_survives_plaintext_probe);
      TEST(test_r_http::test_web_server_https_busy_silent_client);
      TEST(test_r_http::test_web_server_https_busy_part_of_a_hello);
      TEST(test_r_http::test_client_response_body_limit);
      TEST(test_r_http::test_client_response_total_time_limit);
      TEST(test_r_http::test_client_response_continue_limit);
    RTF_FIXTURE_END();

    virtual ~test_r_http() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_client_request_default_ctor();
    void test_client_request_copy_ctor();
    void test_client_request_assignment_op();
    void test_client_request_write_request();
    void test_client_response_default_constructor();
    void test_client_response_receive();
    void test_client_response_streaming();
    void test_server_response_chunk_framing();
    void test_server_response_empty_body();
    void test_server_response_every_status_code();
    void test_client_response_100_continue();
    void test_client_response_multi_part();
    void test_client_request_chunked_single();
    void test_client_request_chunked_multiple();
    void test_server_request_chunked_accumulate();
    void test_server_request_chunked_callback();
    void test_server_request_max_body();
    void test_server_request_chunked_max_body();
    void test_server_request_line_is_not_a_header();
    void test_web_server_max_request_body();
    void test_server_request_read_deadline();
    void test_web_server_read_deadline();
    void test_server_request_header_deadline();
    void test_web_server_header_deadline();
    void test_web_server_peer_limits();
    void test_web_server_loopback_not_limited();
    void test_web_server_skips_abandoned_request();
    void test_web_server_busy_503();
    void test_web_server_busy_503_trickling_client();
    void test_web_server_immediate_start_stop();
    void test_web_server_port_taken();
    void test_web_server_request_check();
    void test_web_server_destroyed_with_request_in_flight();
    void test_web_server_https();
    void test_a_file_is_sent_however_long_it_takes();
    void test_a_file_nobody_takes();
    void test_a_file_over_2_gb();
    void test_tls_peer_closed();
    void test_tls_peer_closed_partial_record();
    void test_tls_peer_closed_before_handshake();
    void test_web_server_https_survives_plaintext_probe();
    void test_web_server_https_busy_silent_client();
    void test_web_server_https_busy_part_of_a_hello();
    void test_client_response_body_limit();
    void test_client_response_total_time_limit();
    void test_client_response_continue_limit();
};
