#pragma once

// A small family of concurrent 64-bit counters, ordered from "obvious but slow
// under contention" to "scales linearly with cores". They share one interface:
//
//     int64_t inc(int tid);   // increment on behalf of thread `tid`
//     int64_t read();         // current value (see each class for exactness)
//
// `tid` is a dense thread id in [0, numThreads). Passing the id explicitly lets
// the sharded variants index a per-thread slot with no thread-local lookup.
//
// The headline result: a single shared atomic does NOT scale -- every increment
// fights for one cache line, so throughput collapses as you add cores. Giving
// each thread its own line (sharding) removes the contention entirely.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>

#include "concurrent/detail/cache.hpp"

namespace concurrent {

// Baseline 1: a mutex around a plain integer. Correct, simple, and the slowest
// option under contention -- every operation serializes on the lock.
class MutexCounter {
public:
    explicit MutexCounter(int /*numThreads*/) {}

    int64_t inc(int /*tid*/) {
        std::lock_guard<std::mutex> g(lock_);
        return value_.value++;
    }
    int64_t read() {
        std::lock_guard<std::mutex> g(lock_);
        return value_.value;
    }

private:
    detail::CachePadded<std::int64_t> value_{0};
    std::mutex lock_;
};

// Baseline 2: a single shared atomic with fetch_add. Lock-free and wait-free,
// but all threads still hammer one cache line. This is the structure that looks
// fine on one core and falls off a cliff on many -- the motivation for sharding.
class AtomicCounter {
public:
    explicit AtomicCounter(int /*numThreads*/) : value_{} { value_.value.store(0); }

    int64_t inc(int /*tid*/) {
        return value_.value.fetch_add(1, std::memory_order_relaxed);
    }
    int64_t read() {
        return value_.value.load(std::memory_order_relaxed);
    }

private:
    detail::CachePadded<std::atomic<std::int64_t>> value_;
};

// Scales: one cache-line-isolated counter per thread. inc() touches only the
// caller's own line (wait-free, zero contention); read() sums the shards and is
// exact when no increment is in flight. This is the right default for a hot,
// rarely-read counter (op counters, stats).
class ShardedCounter {
public:
    explicit ShardedCounter(int numThreads) : numThreads_(numThreads) {
        for (auto& s : shards_) s.value.store(0, std::memory_order_relaxed);
    }

    int64_t inc(int tid) {
        auto& slot = shards_[tid].value;
        // Only thread `tid` ever writes this slot, so a relaxed load/store pair
        // behaves like an atomic increment with respect to the global sum.
        int64_t v = slot.load(std::memory_order_relaxed) + 1;
        slot.store(v, std::memory_order_relaxed);
        return v;
    }
    int64_t read() {
        int64_t total = 0;
        for (int i = 0; i < numThreads_; ++i)
            total += shards_[i].value.load(std::memory_order_relaxed);
        return total;
    }

private:
    detail::CachePadded<std::atomic<std::int64_t>> shards_[detail::kMaxThreads];
    int numThreads_;
};

// Scales even harder by trading exactness for speed: increments accumulate in a
// thread-local shard and only flush to the shared total once every `threshold`
// bumps. read() returns the last flushed value (approximate, cheap); readExact()
// folds in the un-flushed remainders. Great when you need a fast size estimate
// and only occasionally an exact answer -- which is exactly how the resizable
// hash set uses it to decide when to grow.
class ApproximateCounter {
public:
    explicit ApproximateCounter(int numThreads)
        : numThreads_(numThreads),
          // Larger threshold => rarer flushes => less contention, looser estimate.
          threshold_(std::max(1000, 30 * numThreads)) {
        global_.value.store(0);
        for (auto& s : local_) s.value = 0;
    }

    int64_t inc(int tid) {
        int64_t v = ++local_[tid].value;
        if (v >= threshold_) {
            global_.value.fetch_add(v, std::memory_order_relaxed);
            local_[tid].value = 0;
        }
        return v;
    }

    // Approximate: only the flushed total. O(1), no shard scan.
    int64_t read() {
        return global_.value.load(std::memory_order_relaxed);
    }

    // Exact: flushed total plus every thread's un-flushed remainder.
    int64_t readExact() {
        int64_t total = global_.value.load(std::memory_order_relaxed);
        for (int i = 0; i < numThreads_; ++i) total += local_[i].value;
        return total;
    }

private:
    detail::CachePadded<std::atomic<std::int64_t>> global_;
    detail::CachePadded<std::int64_t> local_[detail::kMaxThreads];
    int numThreads_;
    int threshold_;
};

}  // namespace concurrent
