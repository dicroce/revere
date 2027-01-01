#include "framework.h"

class test_export_progress : public test_fixture
{
public:
    RTF_FIXTURE(test_export_progress);
      TEST(test_export_progress::test_an_export_under_way);
      TEST(test_export_progress::test_an_export_that_is_there);
      TEST(test_export_progress::test_an_export_that_failed);
      TEST(test_export_progress::test_an_export_revere_does_not_know);
      TEST(test_export_progress::test_an_answer_that_says_nothing);
    RTF_FIXTURE_END();

    virtual ~test_export_progress() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_an_export_under_way();
    void test_an_export_that_is_there();
    void test_an_export_that_failed();
    void test_an_export_revere_does_not_know();
    void test_an_answer_that_says_nothing();
};
