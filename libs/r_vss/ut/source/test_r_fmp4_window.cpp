#include "test_r_fmp4_window.h"
#include "r_vss/r_fmp4_window.h"

using namespace r_vss;
using namespace std;

REGISTER_TEST_FIXTURE(test_r_fmp4_window);

static const int64_t NOW = 1'800'000'000'000;

void test_r_fmp4_window::test_a_short_window_is_left_alone()
{
    auto w = clamp_fmp4_window(NOW - 6000, NOW, NOW);
    RTF_ASSERT(!w.clamped);
    RTF_ASSERT_EQUAL(w.start_ms, NOW - 6000);
    RTF_ASSERT_EQUAL(w.end_ms, NOW);
}

void test_r_fmp4_window::test_a_ten_minute_live_window_moves_its_start_forward()
{
    // A viewer that fell ten minutes behind asks for [then, now]: it gets the last window, not all ten minutes.
    const int64_t ten_minutes = 10 * 60 * 1000;
    auto w = clamp_fmp4_window(NOW - ten_minutes, NOW, NOW);
    RTF_ASSERT(w.clamped);
    RTF_ASSERT(w.live);
    RTF_ASSERT_EQUAL(w.end_ms, NOW);
    RTF_ASSERT_EQUAL(w.start_ms, NOW - FMP4_MAX_WINDOW_MS);
    RTF_ASSERT_EQUAL(w.end_ms - w.start_ms, FMP4_MAX_WINDOW_MS);
}

void test_r_fmp4_window::test_a_ten_minute_playback_window_ends_sooner()
{
    // A seek into the past keeps its start (the player carries on from X-Revere-Next-Start), and the window is capped.
    const int64_t start = NOW - 3 * 3600 * 1000;
    auto w = clamp_fmp4_window(start, start + 10 * 60 * 1000, NOW);
    RTF_ASSERT(w.clamped);
    RTF_ASSERT(!w.live);
    RTF_ASSERT_EQUAL(w.start_ms, start);
    RTF_ASSERT_EQUAL(w.end_ms, start + FMP4_MAX_WINDOW_MS);
}

void test_r_fmp4_window::test_the_edge_of_the_cap_is_not_clamped()
{
    auto at = clamp_fmp4_window(NOW - FMP4_MAX_WINDOW_MS, NOW, NOW);
    RTF_ASSERT(!at.clamped);
    auto over = clamp_fmp4_window(NOW - FMP4_MAX_WINDOW_MS - 1, NOW, NOW);
    RTF_ASSERT(over.clamped);
}

void test_r_fmp4_window::test_a_window_ending_just_short_of_now_is_live()
{
    // The player's window ends at its own clock, a little off the server's: still the live edge.
    auto w = clamp_fmp4_window(NOW - 120000, NOW - FMP4_LIVE_SLACK_MS + 1, NOW);
    RTF_ASSERT(w.live);
    auto past = clamp_fmp4_window(NOW - 120000, NOW - FMP4_LIVE_SLACK_MS - 1, NOW);
    RTF_ASSERT(!past.live);
    RTF_ASSERT(past.clamped);
}

namespace
{
    struct fake_conn : r_utils::r_socket_base
    {
        bool closed = false;
        void connect(const string&, int) override {}
        void close() override {}
        bool valid() const override { return true; }
        int send(const void*, size_t) override { return 0; }
        int recv(void*, size_t) override { return 0; }
        bool wait_till_recv_wont_block(uint64_t&) const override { return false; }
        bool wait_till_send_wont_block(uint64_t&) const override { return false; }
        bool peer_closed() const override { return closed; }
        string get_peer_ip() const override { return "127.0.0.1"; }
    };
}

void test_r_fmp4_window::test_a_gone_client_stops_the_reply()
{
    fake_conn c;
    RTF_ASSERT(!fmp4_should_stop(c, false));
    c.closed = true;
    RTF_ASSERT(fmp4_should_stop(c, false));
}

void test_r_fmp4_window::test_a_stopping_server_stops_the_reply()
{
    fake_conn c;
    RTF_ASSERT(fmp4_should_stop(c, true));
}

void test_r_fmp4_window::test_passthrough_is_asked_for_by_one_or_true()
{
    RTF_ASSERT(fmp4_wants_passthrough({{"passthrough", "1"}}));
    RTF_ASSERT(fmp4_wants_passthrough({{"camera_id", "c"}, {"passthrough", "true"}}));
    RTF_ASSERT(!fmp4_wants_passthrough({{"passthrough", "0"}}));
    RTF_ASSERT(!fmp4_wants_passthrough({{"passthrough", ""}}));
    RTF_ASSERT(!fmp4_wants_passthrough({{"camera_id", "c"}}));
}
