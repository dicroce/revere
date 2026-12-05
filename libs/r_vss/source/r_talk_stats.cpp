#include "r_vss/r_talk_stats.h"
#include "r_utils/r_string_utils.h"
#include <algorithm>

using namespace r_vss;
using namespace std;

void r_talk_stats::queued(uint64_t depth)
{
    ++window.in;
    ++total.in;
    window.queue_max = max(window.queue_max, depth);
    total.queue_max = max(total.queue_max, depth);
}

void r_talk_stats::dropped()
{
    ++window.dropped;
    ++total.dropped;
}

void r_talk_stats::taken(uint64_t waited_ms)
{
    window.wait_max_ms = max(window.wait_max_ms, waited_ms);
    total.wait_max_ms = max(total.wait_max_ms, waited_ms);
}

void r_talk_stats::undecodable()
{
    ++window.undecodable;
    ++total.undecodable;
}

void r_talk_stats::sent(uint64_t took_ms)
{
    ++window.sent;
    ++total.sent;
    window.send_max_ms = max(window.send_max_ms, took_ms);
    total.send_max_ms = max(total.send_max_ms, took_ms);
    window.send_total_ms += took_ms;
    total.send_total_ms += took_ms;
}

void r_talk_stats::trimmed(uint64_t n)
{
    window.trimmed += n;
    total.trimmed += n;
}

void r_talk_stats::made(uint64_t n)
{
    window.made += n;
    total.made += n;
}

void r_talk_stats::left(uint64_t in_queue, uint64_t to_send)
{
    window.left_in_queue += in_queue;
    total.left_in_queue += in_queue;
    window.left_to_send += to_send;
    total.left_to_send += to_send;
}

string r_talk_stats::line(bool of_total)
{
    const counts& c = of_total ? total : window;
    auto s = r_utils::r_string_utils::format(
        "in %llu, sent %llu, dropped %llu, undecodable %llu, queue max %llu, wait max %llu ms, send max %llu ms, send total %llu ms, trimmed %llu, made %llu, left in queue %llu, left to send %llu",
        (unsigned long long)c.in, (unsigned long long)c.sent, (unsigned long long)c.dropped, (unsigned long long)c.undecodable,
        (unsigned long long)c.queue_max, (unsigned long long)c.wait_max_ms, (unsigned long long)c.send_max_ms,
        (unsigned long long)c.send_total_ms, (unsigned long long)c.trimmed, (unsigned long long)c.made,
        (unsigned long long)c.left_in_queue, (unsigned long long)c.left_to_send);
    if(!of_total)
        window = counts();
    return s;
}
