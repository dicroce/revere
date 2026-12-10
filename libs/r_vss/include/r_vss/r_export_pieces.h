#ifndef __r_vss_r_export_pieces_h
#define __r_vss_r_export_pieces_h

#include "r_utils/r_macro.h"
#include <chrono>

namespace r_vss
{

// How long a piece of an export is. Every frame of a piece is in memory at once while it is read from storage and
// unpacked, several copies of each, so a long piece of a high-bitrate camera costs the recorder far more memory than
// the export itself needs. Each piece is read from the key frame before its start, so a short one reads a little more.
constexpr std::chrono::seconds EXPORT_PIECE {20};

// Walks an export's range a piece at a time: [start, end) is covered by pieces of at most `piece`, in order.
class r_export_pieces final
{
public:
    R_API r_export_pieces(std::chrono::system_clock::time_point start, std::chrono::system_clock::time_point end,
                          std::chrono::milliseconds piece = EXPORT_PIECE);

    // The next piece; false once the range is covered (at once for an empty range).
    R_API bool next(std::chrono::system_clock::time_point& start, std::chrono::system_clock::time_point& end);

    // How much of the range the pieces given so far cover, 0 to 100.
    R_API int percent_done() const;

private:
    std::chrono::system_clock::time_point _start;
    std::chrono::system_clock::time_point _end;
    std::chrono::milliseconds _piece;
    std::chrono::system_clock::time_point _next;
};

}

#endif
