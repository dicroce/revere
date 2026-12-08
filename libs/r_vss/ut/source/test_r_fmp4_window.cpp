#include "test_r_fmp4_window.h"
#include "r_vss/r_fmp4_window.h"
#include "r_vss/r_fmp4_reply.h"
#include "r_storage/r_storage_file.h"
#include <chrono>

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

void test_r_fmp4_window::test_the_read_is_asked_for_the_clamped_window()
{
    fake_conn conn;
    r_fmp4_window w;
    r_fmp4_read asked{};
    auto read = [&](const r_fmp4_read& r) { asked = r; return vector<uint8_t>{1}; };
    auto running = [](){ return false; };

    // Ten minutes at the live edge: the last window, no reading past it.
    auto out = read_fmp4_window(conn, running, NOW - 600000, NOW, NOW, true, w, read);
    RTF_ASSERT_EQUAL(out.size(), (size_t)1);
    RTF_ASSERT_EQUAL(asked.start_ms, NOW - FMP4_MAX_WINDOW_MS);
    RTF_ASSERT_EQUAL(asked.end_ms, NOW);
    RTF_ASSERT_EQUAL(asked.max_gop_bytes, FMP4_MAX_GOP_BYTES);
    RTF_ASSERT_EQUAL(asked.extend_to_ms, (int64_t)0);

    // A 60 s playback window: cut to the cap, and passthrough may read on to the end it asked for.
    const int64_t start = NOW - 3600000;
    read_fmp4_window(conn, running, start, start + 60000, NOW, true, w, read);
    RTF_ASSERT_EQUAL(asked.end_ms, start + FMP4_MAX_WINDOW_MS);
    RTF_ASSERT_EQUAL(asked.extend_to_ms, start + 60000);
    // The transcoder needs no second key frame.
    read_fmp4_window(conn, running, start, start + 60000, NOW, false, w, read);
    RTF_ASSERT_EQUAL(asked.extend_to_ms, (int64_t)0);
}

void test_r_fmp4_window::test_nothing_is_read_or_built_for_a_gone_client()
{
    fake_conn conn;
    r_fmp4_window w;
    int reads = 0;
    auto running = [](){ return false; };

    conn.closed = true;
    RTF_ASSERT_THROWS(read_fmp4_window(conn, running, NOW - 5000, NOW, NOW, true, w,
                                       [&](const r_fmp4_read&) { ++reads; return vector<uint8_t>(); }), r_utils::r_exception);
    RTF_ASSERT_EQUAL(reads, 0);

    // Gone while the storage was being read.
    conn.closed = false;
    RTF_ASSERT_THROWS(read_fmp4_window(conn, running, NOW - 5000, NOW, NOW, true, w,
                                       [&](const r_fmp4_read&) { ++reads; conn.closed = true; return vector<uint8_t>(); }), r_utils::r_exception);
    RTF_ASSERT_EQUAL(reads, 1);
}

void test_r_fmp4_window::test_through_end_after_clamping()
{
    r_fmp4_window whole{0, 8000, false, false};
    r_fmp4_window cut{0, 30000, true, false};
    RTF_ASSERT(fmp4_through_end(true, whole, 3));
    RTF_ASSERT(!fmp4_through_end(false, whole, 3));
    RTF_ASSERT(!fmp4_through_end(true, cut, 2));     // more to come after this window
    RTF_ASSERT(fmp4_through_end(true, cut, 1));      // the segment's long tail
}

void test_r_fmp4_window::test_requests_share_one_memory_budget()
{
    r_fmp4_budget budget(100);
    r_fmp4_budget::lease first(budget);
    RTF_ASSERT(first.take(60));
    {
        r_fmp4_budget::lease second(budget);
        RTF_ASSERT(second.take(40));
        RTF_ASSERT(!second.take(1));          // full: refused, and nothing of the refusal is kept
        RTF_ASSERT_EQUAL(budget.used(), (int64_t)100);
    }
    RTF_ASSERT_EQUAL(budget.used(), (int64_t)60);   // given back when its request is done
    RTF_ASSERT(first.take(40));
}

namespace
{
// 100 frames of 1000 bytes, one a second, a key frame every 60, ending now.
int64_t write_recording(const string& name)
{
    r_storage::r_storage_file::allocate(name, 262144, 10);
    r_storage::r_storage_file sf(name);
    r_utils::r_nullable<string> params;
    params.set_value(string("params"));
    auto wc = sf.create_write_context("h264", params, r_storage::R_STORAGE_MEDIA_TYPE_VIDEO);
    int64_t base = chrono::duration_cast<chrono::milliseconds>(chrono::system_clock::now().time_since_epoch()).count() - 100000;
    for(int i = 0; i < 100; ++i)
    {
        vector<uint8_t> frame(1000, (uint8_t)i);
        sf.write_frame(wc, r_storage::R_STORAGE_MEDIA_TYPE_VIDEO, frame.data(), frame.size(), i % 60 == 0, base + i * 1000, i * 1000);
    }
    return base;
}
}

void test_r_fmp4_window::test_a_request_over_the_shared_budget_gets_503_until_it_frees()
{
    const int64_t base = write_recording("fmp4_budget_test.nts");
    r_storage::r_storage_file_reader reader("fmp4_budget_test.nts");
    fake_conn conn;
    auto running = [](){ return false; };
    r_fmp4_budget budget(25000);     // one 20 s window (20 frames) fits, two do not

    auto request = [&](r_fmp4_budget::lease& memory, vector<uint8_t>& buffer, r_http::r_server_response& refusal) {
        r_fmp4_window w;
        return read_fmp4_or_refuse(conn, running, base, base + 20000, base + 100000, true, w, buffer, refusal, [&](const r_fmp4_read& r) {
            return reader.query(r_storage::R_STORAGE_MEDIA_TYPE_VIDEO, r.start_ms, r.end_ms, false, r.max_gop_bytes, r.extend_to_ms,
                                [&](int64_t n) { return memory.take(n); });
        });
    };

    vector<uint8_t> buffer;
    r_http::r_server_response refusal;
    {
        r_fmp4_budget::lease first(budget);
        RTF_ASSERT(request(first, buffer, refusal));
        {
            r_fmp4_budget::lease second(budget);
            RTF_ASSERT(!request(second, buffer, refusal));
            RTF_ASSERT(refusal.get_status_code() == r_http::response_service_unavailable);
            RTF_ASSERT_EQUAL(refusal.get_additional_header("Retry-After"), string("1"));
        }
        RTF_ASSERT_EQUAL(budget.used(), (int64_t)20000);   // the refused request kept nothing
    }
    RTF_ASSERT_EQUAL(budget.used(), (int64_t)0);
    r_fmp4_budget::lease again(budget);
    RTF_ASSERT(request(again, buffer, refusal));
}

void test_r_fmp4_window::test_too_far_back_is_a_wait_live_and_an_error_in_the_past()
{
    fake_conn conn;
    auto running = [](){ return false; };
    auto too_large = [](const r_fmp4_read&) -> vector<uint8_t> { throw r_storage::r_storage_too_large_exception("too far back"); };
    r_fmp4_window w;
    vector<uint8_t> buffer;
    r_http::r_server_response refusal;

    // Live, ending a little short of now as the player's windows do: wait, not an error.
    RTF_ASSERT(!read_fmp4_or_refuse(conn, running, NOW - 20000, NOW - 12000, NOW, true, w, buffer, refusal, too_large));
    RTF_ASSERT(refusal.get_status_code() == r_http::response_ok);
    RTF_ASSERT_EQUAL(refusal.get_body_size(), (size_t)0);
    RTF_ASSERT_EQUAL(refusal.get_additional_header("X-Revere-Wait"), string("key-frame"));
    RTF_ASSERT_EQUAL(refusal.get_additional_header("X-Revere-Next-Start"), r_utils::r_string_utils::int64_to_s(NOW - 20000));

    RTF_ASSERT_THROWS(read_fmp4_or_refuse(conn, running, NOW - 600000, NOW - 590000, NOW, true, w, buffer, refusal, too_large),
                      r_http::r_http_400_exception);
}
