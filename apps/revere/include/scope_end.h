#ifndef __revere_scope_end_h
#define __revere_scope_end_h

#include <functional>
#include <utility>

namespace revere
{

// Runs a step when the scope it was declared in is left, if `armed` is true by
// then. Declared among other objects, its step runs where it stands in their
// destruction: after the objects declared later are gone, before the ones
// declared earlier go. main() uses it to do its last steps (shutting GStreamer
// down, closing the log) only after the workers declared after it are
// destroyed, and to log on either side of each of them going. Nothing the step
// throws leaves it.
class scope_end final
{
public:
    scope_end(const bool& armed, std::function<void()> step) : _armed(armed), _step(std::move(step)) {}
    scope_end(const scope_end&) = delete;
    scope_end& operator=(const scope_end&) = delete;

    ~scope_end() noexcept
    {
        if(!_armed || !_step)
            return;
        try { _step(); } catch(...) {}
    }

private:
    const bool& _armed;
    std::function<void()> _step;
};

}

#endif
