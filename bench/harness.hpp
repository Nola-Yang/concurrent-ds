#pragma once

// Minimal benchmarking helpers shared by the counter and hash-set drivers:
// a spin barrier (so all worker threads start the timed region together), a
// monotonic timer, and a fast per-thread PRNG. Everything is cache-line padded
// so the harness itself does not introduce the false sharing we are measuring.

#include <atomic>
#include <chrono>
#include <cstdint>

#include "concurrent/detail/cache.hpp"

namespace bench {

class Barrier {
public:
    explicit Barrier(int releaseValue) : releaseValue_(releaseValue), count_(0) {}
    void wait() {
        count_.value.fetch_add(1);
        while (count_.value.load() < releaseValue_) { /* spin */ }
    }

private:
    const int releaseValue_;
    concurrent::detail::CachePadded<std::atomic<int>> count_;
};

class Timer {
public:
    void start() { start_ = clock::now(); }
    int64_t elapsedMillis() const {
        return std::chrono::duration_cast<std::chrono::milliseconds>(clock::now() - start_).count();
    }

private:
    using clock = std::chrono::steady_clock;
    clock::time_point start_;
};

// xorshift: cheap, good enough for picking random keys, and seeded per thread so
// threads don't share PRNG state.
class Random {
public:
    void seed(unsigned s) { state_ = s ? s : 0x9E3779B9u; }
    unsigned next() {
        state_ ^= state_ << 6;
        state_ ^= state_ >> 21;
        state_ ^= state_ << 7;
        return state_;
    }

private:
    unsigned state_ = 0x9E3779B9u;
};

}  // namespace bench
