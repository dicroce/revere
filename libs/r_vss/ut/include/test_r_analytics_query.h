#include "framework.h"

class test_r_analytics_query : public test_fixture
{
public:
    RTF_FIXTURE(test_r_analytics_query);
      TEST(test_r_analytics_query::test_an_event_that_began_before_the_window_is_found_while_it_goes_on);
      TEST(test_r_analytics_query::test_an_event_that_ended_by_the_window_is_not);
      TEST(test_r_analytics_query::test_an_entry_stored_at_the_window_start_is_the_windows_own);
      TEST(test_r_analytics_query::test_no_further_back_than_an_hour);
      TEST(test_r_analytics_query::test_an_entry_without_an_end_is_passed_over);
      TEST(test_r_analytics_query::test_one_stream_when_asked);
      TEST(test_r_analytics_query::test_no_file_is_no_events);
      TEST(test_r_analytics_query::test_entry_end);
      TEST(test_r_analytics_query::test_the_cameras_answer_has_them_before_the_windows_own);
    RTF_FIXTURE_END();

    virtual ~test_r_analytics_query() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_an_event_that_began_before_the_window_is_found_while_it_goes_on();
    void test_an_event_that_ended_by_the_window_is_not();
    void test_an_entry_stored_at_the_window_start_is_the_windows_own();
    void test_no_further_back_than_an_hour();
    void test_an_entry_without_an_end_is_passed_over();
    void test_one_stream_when_asked();
    void test_no_file_is_no_events();
    void test_entry_end();
    void test_the_cameras_answer_has_them_before_the_windows_own();
};
