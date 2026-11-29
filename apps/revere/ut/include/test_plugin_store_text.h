#include "framework.h"

class test_plugin_store_text : public test_fixture
{
public:
    RTF_FIXTURE(test_plugin_store_text);
      TEST(test_plugin_store_text::test_states_and_buttons);
      TEST(test_plugin_store_text::test_waiting_and_failed);
      TEST(test_plugin_store_text::test_links_and_notes);
    RTF_FIXTURE_END();

    virtual ~test_plugin_store_text() throw() {}

    void test_states_and_buttons();
    void test_waiting_and_failed();
    void test_links_and_notes();
};
