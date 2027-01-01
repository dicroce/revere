
#include "r_storage/r_ring.h"
#include "r_utils/r_exception.h"
#include "r_utils/r_file.h"

using namespace std;
using namespace std::chrono;
using namespace r_utils;
using namespace r_storage;

static const uint8_t R_RING_HEADER_SIZE = 4;

// [header]
// [ring buffer]
//
// [header
//     uint32_t created_at
// ]
//
// [ring buffer
//    [element]
//    [element]
//    ...
// ]
//
// [element
//     uint8_t motion (0-100)
//     uint8_t avg_motion (0-100)
//     uint8_t stddev (0-100)
// ]

r_ring::r_ring(const string& path, size_t element_size) :
    _file(r_file::open(path, "r+")),
    _lock(r_fs::fileno(_file)),
    _element_size(element_size),
    _file_size(r_fs::file_size(path)),
    _map(r_fs::fileno(_file), 0, (uint32_t)_file_size, r_memory_map::RMM_PROT_READ | r_memory_map::RMM_PROT_WRITE, r_memory_map::RMM_TYPE_FILE | r_memory_map::RMM_SHARED),
    _last_write_idx(-1)
{
}

r_ring::r_ring(r_ring&& other) noexcept :
    _file(move(other._file)),
    _lock(move(other._lock)),
    _element_size(other._element_size),
    _file_size(other._file_size),
    _map(move(other._map)),
    _last_write_idx(other._last_write_idx)
{
}

r_ring::~r_ring() noexcept
{
}

r_ring& r_ring::operator=(r_ring&& other) noexcept
{
    _last_write_idx = other._last_write_idx;
    _map = move(other._map);
    _file_size = other._file_size;
    _element_size = other._element_size;
    _lock = move(other._lock);
    _file = move(other._file);

    return *this;
}

void r_ring::write(const system_clock::time_point& tp, const uint8_t* p)
{
    r_file_lock_guard g(_lock);

    auto unwrapped_idx = _unwrapped_idx(tp);

    if(_last_write_idx != -1)
    {
        auto delta = abs((int)(unwrapped_idx - _last_write_idx));

        if(delta > 1)
        {
            for(int i = 0; i < delta-1; i++)
            {
                auto ofs = _slot(_last_write_idx + 1 + i) * _element_size;
                memset(_ring_start() + ofs, 0, _element_size);
            }
        }
    }

    _last_write_idx = unwrapped_idx;

    memcpy(_ring_start() + (_slot(unwrapped_idx) * _element_size), p, _element_size);
}

void r_ring::write_range(const system_clock::time_point& start,
                         const system_clock::time_point& end,
                         const uint8_t* p)
{
    r_file_lock_guard g(_lock);

    auto start_idx = _unwrapped_idx(start);
    auto end_idx = _unwrapped_idx(end);

    // Write the value to all seconds in the range [start, end]
    for(auto idx = start_idx; idx <= end_idx; ++idx)
    {
        memcpy(_ring_start() + (_slot(idx) * _element_size), p, _element_size);
    }

    _last_write_idx = end_idx;
}

uint8_t* r_ring::_ring_start() const
{
    return (uint8_t*)_map.map() + R_RING_HEADER_SIZE;
}

size_t r_ring::_n_elements() const
{
    return (_file_size - R_RING_HEADER_SIZE) / _element_size;
}

system_clock::time_point r_ring::_created_at() const
{
    uint32_t created_at_ts = *(uint32_t*)_map.map();
    return system_clock::from_time_t(created_at_ts);
}

size_t r_ring::_idx(const system_clock::time_point& tp) const
{
    return _slot(_unwrapped_idx(tp));
}

int64_t r_ring::_unwrapped_idx(const std::chrono::system_clock::time_point& tp) const
{
    // Signed and rounded down: a time before the ring was created (a query whose window starts earlier) is a negative
    // second, not a huge unsigned one that lands on an unrelated slot.
    return std::chrono::floor<seconds>(tp - _created_at()).count();
}

size_t r_ring::_slot(int64_t unwrapped_idx) const
{
    auto n = (int64_t)_n_elements();
    return (size_t)(((unwrapped_idx % n) + n) % n);
}

system_clock::time_point r_ring::oldest()
{
    r_file_lock_guard g(_lock, false);
    auto now_et = system_clock::to_time_t(system_clock::now());
    auto reach = system_clock::from_time_t(now_et - (std::time_t)_n_elements() + 2);
    auto created = _created_at();
    return (created > reach) ? created : reach;
}

system_clock::time_point r_ring::created()
{
    r_file_lock_guard g(_lock, false);
    return _created_at();
}

void r_ring::allocate(const string& path, size_t element_size, size_t n_elements)
{
    size_t size = R_RING_HEADER_SIZE + (element_size * n_elements);

    {
        auto f = r_file::open(path, "w+");

        // Linux's gives the error itself, a positive number.
        if(r_fs::fallocate(f, size) != 0)
            R_THROW(("unable to allocate file."));
    }

    {
        auto f = r_file::open(path, "r+");

        r_memory_map mm(
            r_fs::fileno(f),
            0,
            (uint32_t)size,
            r_memory_map::RMM_PROT_READ | r_memory_map::RMM_PROT_WRITE,
            r_memory_map::RMM_TYPE_FILE | r_memory_map::RMM_SHARED
        );

        uint8_t* p = (uint8_t*)mm.map();

        memset(p, 0, size);

        uint32_t now = (uint32_t)chrono::duration_cast<chrono::seconds>(chrono::system_clock::now().time_since_epoch()).count();

        *(uint32_t*)p = now;
    }
}
