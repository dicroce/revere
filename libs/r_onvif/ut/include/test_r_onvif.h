
#include "framework.h"

class test_r_onvif : public test_fixture
{
public:
    RTF_FIXTURE(test_r_onvif);
      TEST(test_r_onvif::test_r_onvif_session_basic);
      TEST(test_r_onvif::test_r_onvif_probes_stop_at_once);
      TEST(test_r_onvif::test_unicast_probes_are_paced);
      TEST(test_r_onvif::test_discovery_uses_only_the_senders_services);
      TEST(test_r_onvif::test_redirects_stay_on_host);
      TEST(test_r_onvif::test_probe_replies_stop_at_a_limit);
      TEST(test_r_onvif::test_an_oversized_reply_is_refused_at_once);
      TEST(test_r_onvif::test_url_on_host);
      TEST(test_r_onvif::test_camera_addresses_stay_on_its_host);
    RTF_FIXTURE_END();

    virtual ~test_r_onvif() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_r_onvif_session_basic();
    void test_r_onvif_probes_stop_at_once();
    void test_unicast_probes_are_paced();
    void test_discovery_uses_only_the_senders_services();
    void test_redirects_stay_on_host();
    void test_probe_replies_stop_at_a_limit();
    void test_an_oversized_reply_is_refused_at_once();
    void test_url_on_host();
    void test_camera_addresses_stay_on_its_host();
};
