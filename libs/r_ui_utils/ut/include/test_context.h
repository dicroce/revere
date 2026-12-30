#include "framework.h"

class test_context : public test_fixture
{
public:
    RTF_FIXTURE(test_context);
      TEST(test_context::test_no_file_in_the_working_directory);
      TEST(test_context::test_the_new_context_is_current);
    RTF_FIXTURE_END();

    virtual ~test_context() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_no_file_in_the_working_directory();
    void test_the_new_context_is_current();
};
