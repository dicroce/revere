#include "framework.h"

class test_r_export_name : public test_fixture
{
public:
    RTF_FIXTURE(test_r_export_name);
      TEST(test_r_export_name::test_ordinary_names_are_taken);
      TEST(test_r_export_name::test_names_that_leave_the_folder_are_refused);
      TEST(test_r_export_name::test_names_that_break_the_download_header_are_refused);
    RTF_FIXTURE_END();

    virtual ~test_r_export_name() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_ordinary_names_are_taken();
    void test_names_that_leave_the_folder_are_refused();
    void test_names_that_break_the_download_header_are_refused();
};
