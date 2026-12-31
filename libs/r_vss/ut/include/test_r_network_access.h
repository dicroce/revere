#include "framework.h"

class test_r_network_access : public test_fixture
{
public:
    RTF_FIXTURE(test_r_network_access);
      TEST(test_r_network_access::test_starts_as_asked);
      TEST(test_r_network_access::test_switches_while_running);
      TEST(test_r_network_access::test_off_ends_open_connections);
      TEST(test_r_network_access::test_port_taken_then_free);
      TEST(test_r_network_access::test_no_certificate_then_one);
      TEST(test_r_network_access::test_off_is_off_without_a_listener);
      TEST(test_r_network_access::test_last_wish_counts);
      TEST(test_r_network_access::test_stop_while_waiting_for_the_port);
      TEST(test_r_network_access::test_address);
    RTF_FIXTURE_END();

    virtual ~test_r_network_access() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_starts_as_asked();
    void test_switches_while_running();
    void test_off_ends_open_connections();
    void test_port_taken_then_free();
    void test_no_certificate_then_one();
    void test_off_is_off_without_a_listener();
    void test_last_wish_counts();
    void test_stop_while_waiting_for_the_port();
    void test_address();
};
