#include "framework.h"

class test_r_export_pieces : public test_fixture
{
public:
    RTF_FIXTURE(test_r_export_pieces);
      TEST(test_r_export_pieces::test_pieces_cover_the_range_in_order);
      TEST(test_r_export_pieces::test_a_short_range_is_one_piece);
      TEST(test_r_export_pieces::test_an_empty_range_has_no_piece);
      TEST(test_r_export_pieces::test_a_piece_is_short);
    RTF_FIXTURE_END();

    virtual ~test_r_export_pieces() throw() {}

    virtual void setup() {}
    virtual void teardown() {}

    void test_pieces_cover_the_range_in_order();
    void test_a_short_range_is_one_piece();
    void test_an_empty_range_has_no_piece();
    void test_a_piece_is_short();
};
