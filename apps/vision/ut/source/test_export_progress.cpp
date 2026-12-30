#include "test_export_progress.h"

#include "export_progress.h"

using namespace vision;

REGISTER_TEST_FIXTURE(test_export_progress);

void test_export_progress::test_an_export_under_way()
{
    auto p = parse_export_progress(200, R"({"percent_complete": 40, "failed": false})");
    RTF_ASSERT(!p.is_null());
    RTF_ASSERT(p.value().percent == 40);
    RTF_ASSERT(!p.value().failed);
}

void test_export_progress::test_an_export_that_is_there()
{
    auto p = parse_export_progress(200, R"({"percent_complete": 100, "failed": false})");
    RTF_ASSERT(!p.is_null() && p.value().percent == 100 && !p.value().failed);
    // From before Revere said whether it failed.
    p = parse_export_progress(200, R"({"percent_complete": 100})");
    RTF_ASSERT(!p.is_null() && p.value().percent == 100 && !p.value().failed);
}

void test_export_progress::test_an_export_that_failed()
{
    auto p = parse_export_progress(200, R"({"percent_complete": 100, "failed": true})");
    RTF_ASSERT(!p.is_null());
    RTF_ASSERT(p.value().failed);
}

void test_export_progress::test_an_export_revere_does_not_know()
{
    // Revere was started again: the export ended with it.
    auto p = parse_export_progress(404, "");
    RTF_ASSERT(!p.is_null());
    RTF_ASSERT(p.value().failed);
    RTF_ASSERT(p.value().percent < 100);
}

void test_export_progress::test_an_answer_that_says_nothing()
{
    RTF_ASSERT(parse_export_progress(500, "").is_null());
    RTF_ASSERT(parse_export_progress(401, R"({"percent_complete": 100})").is_null());
    RTF_ASSERT(parse_export_progress(200, "").is_null());
    RTF_ASSERT(parse_export_progress(200, "[]").is_null());
    RTF_ASSERT(parse_export_progress(200, R"({"percent_complete": "100"})").is_null());
}
