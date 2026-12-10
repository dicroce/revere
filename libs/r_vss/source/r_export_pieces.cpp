#include "r_vss/r_export_pieces.h"
#include <algorithm>

using namespace r_vss;
using namespace std;
using namespace std::chrono;

r_export_pieces::r_export_pieces(system_clock::time_point start, system_clock::time_point end, milliseconds piece) :
    _start(start),
    _end(end),
    _piece(max(piece, milliseconds(1))),
    _next(start)
{
}

bool r_export_pieces::next(system_clock::time_point& start, system_clock::time_point& end)
{
    if(_next >= _end)
        return false;
    start = _next;
    end = (_end - _next > _piece) ? _next + _piece : _end;
    _next = end;
    return true;
}

int r_export_pieces::percent_done() const
{
    auto total_ms = duration_cast<milliseconds>(_end - _start).count();
    if(total_ms <= 0)
        return 100;
    auto done_ms = duration_cast<milliseconds>(min(_next, _end) - _start).count();
    return (int)(done_ms * 100 / total_ms);
}
