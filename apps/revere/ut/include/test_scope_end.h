#include "framework.h"

class test_scope_end : public test_fixture
{
public:
    RTF_FIXTURE(test_scope_end);
      TEST(test_scope_end::test_runs_where_it_stands);
      TEST(test_scope_end::test_only_when_armed);
      TEST(test_scope_end::test_a_throwing_step_stays_in);
    RTF_FIXTURE_END();

    virtual ~test_scope_end() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_runs_where_it_stands();
    void test_only_when_armed();
    void test_a_throwing_step_stays_in();
};
