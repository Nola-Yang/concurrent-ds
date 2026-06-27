#pragma once

#include <cstddef>
#include <new>
#include <utility>

namespace concurrent::detail {

// Size of a cache line on the target. On x86-64 and Apple Silicon this is 64
// bytes for the data cache; we use it for every padding/alignment decision so
// independent per-thread state never lands on a shared line (false sharing).
#if defined(__cpp_lib_hardware_interference_size)
inline constexpr std::size_t kCacheLine = std::hardware_destructive_interference_size;
#else
inline constexpr std::size_t kCacheLine = 64;
#endif

// Upper bound on the number of worker threads any structure here supports.
// Sharded structures preallocate one slot per possible thread id, so this only
// trades a little memory for a fixed, contention-free layout.
inline constexpr int kMaxThreads = 256;

// CachePadded<T> places `value` alone on its own cache line(s). Reads/writes to
// one instance never invalidate a neighbour's line, which is the whole game for
// per-thread counters and lock arrays.
template <typename T>
struct alignas(kCacheLine) CachePadded {
    T value;
    char pad[kCacheLine - (sizeof(T) % kCacheLine)];

    CachePadded() : value() {}
    // Construct the wrapped value in place (so non-copyable types like
    // std::atomic can be initialized from their underlying value).
    template <typename Arg>
    explicit CachePadded(Arg&& arg) : value(std::forward<Arg>(arg)) {}
};

}  // namespace concurrent::detail
