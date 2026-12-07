#ifndef r_disco_r_sweep_backoff_h
#define r_disco_r_sweep_backoff_h

#include "r_utils/r_macro.h"
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace r_disco
{

// When discovery may sweep the subnet for assigned cameras it can't find. The
// sweep finds a camera that changed address, but a camera that is off or out of
// reach would have every pass sweep again, so the wait doubles while the same
// cameras stay missing: FIRST_DELAY_MS, then up to MAX_DELAY_MS. A camera not
// missed before sweeps at once. One is forgotten after FORGET_MS without being
// missed, so a camera that comes and goes doesn't start over each time.
//
// Not thread-safe: discovery's thread only.
class r_sweep_backoff final
{
public:
    enum
    {
        FIRST_DELAY_MS = 2 * 60 * 1000,
        MAX_DELAY_MS = 30 * 60 * 1000,
        FORGET_MS = 10 * 60 * 1000
    };

    // missing: the ids of the cameras still missing in this pass. True, and
    // counted as a sweep, if one should run now.
    R_API bool due(const std::vector<std::string>& missing, int64_t now_ms);

private:
    struct state
    {
        int64_t delay_ms {0};
        int64_t next_ms {0};
        int64_t missed_ms {0};
    };
    std::map<std::string, state> _cameras;
};

}

#endif
