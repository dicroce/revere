#include "framework.h"

class test_r_format_decoder : public test_fixture
{
public:
    RTF_FIXTURE(test_r_format_decoder);
      TEST(test_r_format_decoder::test_plays_both_codecs_in_turn);
      TEST(test_r_format_decoder::test_one_decoder_cant_play_the_other_codec);
      TEST(test_r_format_decoder::test_same_codec_keeps_its_decoder);
      TEST(test_r_format_decoder::test_no_decoder_for_the_codec);
    RTF_FIXTURE_END();

    virtual ~test_r_format_decoder() throw() {}
    virtual void setup() {}
    virtual void teardown() {}

    void test_plays_both_codecs_in_turn();
    void test_one_decoder_cant_play_the_other_codec();
    void test_same_codec_keeps_its_decoder();
    void test_no_decoder_for_the_codec();
};
