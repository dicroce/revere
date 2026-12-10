#include "test_r_export_pieces.h"
#include "r_vss/r_export_pieces.h"
#include <vector>

using namespace r_vss;
using namespace std;
using namespace std::chrono;

REGISTER_TEST_FIXTURE(test_r_export_pieces);

static const system_clock::time_point T0 = system_clock::time_point(milliseconds(1765000000000LL));

void test_r_export_pieces::test_pieces_cover_the_range_in_order()
{
    // 5 minutes and 10 seconds in 20 second pieces: 15 whole pieces and a last one of 10 s.
    r_export_pieces pieces(T0, T0 + seconds(310), seconds(20));
    RTF_ASSERT(pieces.percent_done() == 0);
    vector<pair<system_clock::time_point, system_clock::time_point>> got;
    vector<int> percents;
    system_clock::time_point s, e;
    while(pieces.next(s, e))
    {
        got.push_back({s, e});
        percents.push_back(pieces.percent_done());
    }
    RTF_ASSERT(got.size() == 16);
    RTF_ASSERT(got.front().first == T0);
    RTF_ASSERT(got.back().second == T0 + seconds(310));
    for(size_t i = 0; i < got.size(); ++i)
    {
        RTF_ASSERT(got[i].first < got[i].second);
        RTF_ASSERT(got[i].second - got[i].first <= seconds(20));
        if(i > 0)
            RTF_ASSERT(got[i].first == got[i - 1].second);   // no gap and no overlap between pieces
    }
    RTF_ASSERT(got.back().second - got.back().first == seconds(10));
    RTF_ASSERT(percents.front() == 6);    // 20 of 310 s
    RTF_ASSERT(percents[percents.size() - 2] == 96);
    RTF_ASSERT(percents.back() == 100);
    RTF_ASSERT(!pieces.next(s, e));       // and it stays done
    RTF_ASSERT(pieces.percent_done() == 100);
}

void test_r_export_pieces::test_a_short_range_is_one_piece()
{
    r_export_pieces pieces(T0, T0 + milliseconds(4500), seconds(20));
    system_clock::time_point s, e;
    RTF_ASSERT(pieces.next(s, e));
    RTF_ASSERT(s == T0 && e == T0 + milliseconds(4500));
    RTF_ASSERT(pieces.percent_done() == 100);
    RTF_ASSERT(!pieces.next(s, e));

    // A range of exactly one piece is one piece, not one and an empty one.
    r_export_pieces exact(T0, T0 + seconds(20), seconds(20));
    RTF_ASSERT(exact.next(s, e));
    RTF_ASSERT(s == T0 && e == T0 + seconds(20));
    RTF_ASSERT(!exact.next(s, e));
}

void test_r_export_pieces::test_an_empty_range_has_no_piece()
{
    system_clock::time_point s, e;
    r_export_pieces empty(T0, T0);
    RTF_ASSERT(!empty.next(s, e));
    RTF_ASSERT(empty.percent_done() == 100);

    r_export_pieces backwards(T0 + seconds(60), T0);
    RTF_ASSERT(!backwards.next(s, e));
    RTF_ASSERT(backwards.percent_done() == 100);
}

void test_r_export_pieces::test_a_piece_is_short()
{
    // The default piece keeps what an export holds in memory small: an hour is read in many pieces, not a few.
    RTF_ASSERT(EXPORT_PIECE <= seconds(30));
    r_export_pieces pieces(T0, T0 + hours(1));
    system_clock::time_point s, e;
    size_t n = 0;
    while(pieces.next(s, e))
    {
        RTF_ASSERT(e - s <= EXPORT_PIECE);
        ++n;
    }
    RTF_ASSERT(n == (size_t)(hours(1) / EXPORT_PIECE));
}
