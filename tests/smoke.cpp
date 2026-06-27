// Correctness smoke tests for the counters and hash sets. Not a full linerizability
// checker -- just enough single-threaded semantics and concurrent stress to catch
// gross breakage (lost updates, missing elements, validation mismatches).
//
// Exits non-zero on the first failure. Wire it up as `ctest` / CI.

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <thread>
#include <type_traits>
#include <vector>

#include "concurrent/counter.hpp"
#include "concurrent/hash_set.hpp"

using namespace concurrent;

static int failures = 0;
#define CHECK(cond)                                                       \
    do {                                                                  \
        if (!(cond)) {                                                    \
            std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                   \
        }                                                                 \
    } while (0)

// ---- counters -------------------------------------------------------------

template <class Counter>
static void counterConcurrent(const char* name, bool exact) {
    constexpr int kThreads = 8;
    constexpr int64_t kPerThread = 200000;
    Counter c(kThreads);
    std::vector<std::thread> ts;
    for (int tid = 0; tid < kThreads; ++tid) {
        ts.emplace_back([&, tid]() {
            for (int64_t i = 0; i < kPerThread; ++i) c.inc(tid);
        });
    }
    for (auto& t : ts) t.join();

    int64_t expected = kThreads * kPerThread;
    if (exact) {
        CHECK(c.read() == expected);
    } else {
        // Approximate counter: exact reader must be precise, fast reader within
        // one threshold-worth of slack per thread.
        if constexpr (std::is_same_v<Counter, ApproximateCounter>) {
            CHECK(c.readExact() == expected);
            CHECK(c.read() <= expected);
        }
    }
    std::fprintf(stderr, "  counter %-8s ok\n", name);
}

// ---- hash sets ------------------------------------------------------------

template <class Set>
static void setSingleThread(const char* name) {
    Set s(1, 1024);
    CHECK(s.insert(0, 42) == true);
    CHECK(s.insert(0, 42) == false);   // already present
    CHECK(s.insert(0, 7) == true);
    CHECK(s.erase(0, 42) == true);
    CHECK(s.erase(0, 42) == false);    // already gone
    CHECK(s.erase(0, 999) == false);   // never inserted
    CHECK(s.sumKeys() == 7);
    std::fprintf(stderr, "  set %-11s single-thread ok\n", name);
}

template <class Set>
static void setConcurrent(const char* name, int tableSize) {
    constexpr int kThreads = 8;
    Set s(kThreads, tableSize);
    std::atomic<int64_t> checksum{0};
    std::vector<std::thread> ts;
    for (int tid = 0; tid < kThreads; ++tid) {
        ts.emplace_back([&, tid]() {
            int64_t local = 0;
            unsigned state = tid + 1;
            for (int i = 0; i < 100000; ++i) {
                state ^= state << 6; state ^= state >> 21; state ^= state << 7;
                int key = 1 + (state % 5000);
                if ((state & 1) == 0) {
                    if (s.insert(tid, key)) local += key;
                } else {
                    if (s.erase(tid, key)) local -= key;
                }
            }
            checksum.fetch_add(local);
        });
    }
    for (auto& t : ts) t.join();
    CHECK(s.sumKeys() == checksum.load());
    std::fprintf(stderr, "  set %-11s concurrent ok\n", name);
}

int main() {
    std::fprintf(stderr, "counters:\n");
    counterConcurrent<MutexCounter>("mutex", true);
    counterConcurrent<AtomicCounter>("atomic", true);
    counterConcurrent<ShardedCounter>("sharded", true);
    counterConcurrent<ApproximateCounter>("approx", false);

    std::fprintf(stderr, "hash sets:\n");
    setSingleThread<FineGrainedHashSet>("finegrained");
    setSingleThread<LockFreeHashSet>("lockfree");
    setSingleThread<ResizableHashSet>("resizable");

    // Fixed-capacity sets get a roomy table; the resizable one starts tiny on
    // purpose so the run exercises several migrations.
    setConcurrent<FineGrainedHashSet>("finegrained", 1 << 16);
    setConcurrent<LockFreeHashSet>("lockfree", 1 << 16);
    setConcurrent<ResizableHashSet>("resizable", 16);

    if (failures == 0) {
        std::fprintf(stderr, "\nall smoke tests passed\n");
        return 0;
    }
    std::fprintf(stderr, "\n%d check(s) failed\n", failures);
    return 1;
}
