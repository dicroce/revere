#include "framework.h"

class test_r_request_origin : public test_fixture
{
public:
    RTF_FIXTURE(test_r_request_origin);
      TEST(test_r_request_origin::test_host_of);
      TEST(test_r_request_origin::test_origin_host);
      TEST(test_r_request_origin::test_is_ip_address);
      TEST(test_r_request_origin::test_own_names);
      TEST(test_r_request_origin::test_plain_listener_wants_a_known_host);
      TEST(test_r_request_origin::test_tls_listener_takes_any_host);
      TEST(test_r_request_origin::test_changing_requests_come_from_the_same_host);
      TEST(test_r_request_origin::test_reading_requests_ignore_origin);
      TEST(test_r_request_origin::test_machine_name);
    RTF_FIXTURE_END();

    virtual ~test_r_request_origin() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_host_of();
    void test_origin_host();
    void test_is_ip_address();
    void test_own_names();
    void test_plain_listener_wants_a_known_host();
    void test_tls_listener_takes_any_host();
    void test_changing_requests_come_from_the_same_host();
    void test_reading_requests_ignore_origin();
    void test_machine_name();
};
