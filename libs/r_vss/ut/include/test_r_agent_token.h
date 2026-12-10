#include "framework.h"

class test_r_agent_token : public test_fixture
{
public:
    RTF_FIXTURE(test_r_agent_token);
      TEST(test_r_agent_token::test_the_hash_file_is_read);
      TEST(test_r_agent_token::test_a_hash_file_that_cant_be_used_is_none);
      TEST(test_r_agent_token::test_the_token_is_checked_against_the_hash);
      TEST(test_r_agent_token::test_when_the_local_token_is_enough);
    RTF_FIXTURE_END();

    virtual ~test_r_agent_token() throw() {}

    virtual void setup();
    virtual void teardown();

    void test_the_hash_file_is_read();
    void test_a_hash_file_that_cant_be_used_is_none();
    void test_the_token_is_checked_against_the_hash();
    void test_when_the_local_token_is_enough();
};
