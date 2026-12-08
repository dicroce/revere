#include "framework.h"

class test_r_fmp4_window : public test_fixture
{
public:
    RTF_FIXTURE(test_r_fmp4_window);
      TEST(test_r_fmp4_window::test_a_short_window_is_left_alone);
      TEST(test_r_fmp4_window::test_a_ten_minute_live_window_moves_its_start_forward);
      TEST(test_r_fmp4_window::test_a_ten_minute_playback_window_ends_sooner);
      TEST(test_r_fmp4_window::test_the_edge_of_the_cap_is_not_clamped);
      TEST(test_r_fmp4_window::test_a_window_ending_just_short_of_now_is_live);
      TEST(test_r_fmp4_window::test_a_gone_client_stops_the_reply);
      TEST(test_r_fmp4_window::test_a_stopping_server_stops_the_reply);
      TEST(test_r_fmp4_window::test_passthrough_is_asked_for_by_one_or_true);
      TEST(test_r_fmp4_window::test_the_read_is_asked_for_the_clamped_window);
      TEST(test_r_fmp4_window::test_nothing_is_read_or_built_for_a_gone_client);
      TEST(test_r_fmp4_window::test_through_end_after_clamping);
      TEST(test_r_fmp4_window::test_requests_share_one_memory_budget);
      TEST(test_r_fmp4_window::test_a_request_over_the_shared_budget_gets_503_until_it_frees);
      TEST(test_r_fmp4_window::test_too_far_back_is_a_wait_live_and_an_error_in_the_past);
    RTF_FIXTURE_END();

    virtual ~test_r_fmp4_window() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_a_short_window_is_left_alone();
    void test_a_ten_minute_live_window_moves_its_start_forward();
    void test_a_ten_minute_playback_window_ends_sooner();
    void test_the_edge_of_the_cap_is_not_clamped();
    void test_a_window_ending_just_short_of_now_is_live();
    void test_a_gone_client_stops_the_reply();
    void test_a_stopping_server_stops_the_reply();
    void test_passthrough_is_asked_for_by_one_or_true();
    void test_the_read_is_asked_for_the_clamped_window();
    void test_nothing_is_read_or_built_for_a_gone_client();
    void test_through_end_after_clamping();
    void test_requests_share_one_memory_budget();
    void test_a_request_over_the_shared_budget_gets_503_until_it_frees();
    void test_too_far_back_is_a_wait_live_and_an_error_in_the_past();
};
