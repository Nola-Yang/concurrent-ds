// Throughput benchmark for the concurrent counters.
//
// Each of `threads` workers spins on inc() for a fixed wall-clock window; we
// report aggregate increments/second. Run across thread counts to see which
// counters scale and which collapse under contention.
//
//   Usage: counter_bench <type> <threads> <millis>
//   type in { mutex, atomic, sharded, approx }
//
// Output: a one-line CSV record `type,threads,millis,increments,throughput`
// (plus a human-readable summary on stderr) so scripts/run_scaling.sh can
// collect runs directly.

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "concurrent/counter.hpp"
#include "harness.hpp"

using namespace concurrent;

template <class Counter>
static int64_t run(const char* name, int threads, int millis) {
    Counter counter(threads);
    bench::Barrier barrier(threads + 1);
    bench::Timer timer;
    std::atomic<int64_t> totalIncrements{0};

    std::vector<std::thread> workers;
    workers.reserve(threads);
    for (int tid = 0; tid < threads; ++tid) {
        workers.emplace_back([&, tid]() {
            barrier.wait();
            int64_t local = 0;
            for (;; ++local) {
                counter.inc(tid);
                // Amortize the clock read over 1024 increments.
                if ((local & 1023) == 0 && timer.elapsedMillis() >= millis) break;
            }
            totalIncrements.fetch_add(local + 1);
        });
    }

    timer.start();
    barrier.wait();
    for (auto& w : workers) w.join();

    int64_t increments = totalIncrements.load();
    int64_t elapsed = timer.elapsedMillis();
    int64_t throughput = elapsed > 0 ? increments * 1000 / elapsed : 0;

    std::fprintf(stderr, "%-8s threads=%-3d  %12lld inc  %14lld inc/s\n",
                 name, threads, (long long)increments, (long long)throughput);
    std::printf("%s,%d,%d,%lld,%lld\n", name, threads, millis,
                (long long)increments, (long long)throughput);
    return throughput;
}

int main(int argc, char** argv) {
    if (argc != 4) {
        std::fprintf(stderr,
                     "usage: %s <type> <threads> <millis>\n"
                     "  type in { mutex, atomic, sharded, approx }\n",
                     argv[0]);
        return 1;
    }
    const std::string type = argv[1];
    const int threads = std::atoi(argv[2]);
    const int millis = std::atoi(argv[3]);
    if (threads <= 0 || threads >= detail::kMaxThreads || millis <= 0) {
        std::fprintf(stderr, "bad arguments\n");
        return 1;
    }

    if (type == "mutex")        run<MutexCounter>("mutex", threads, millis);
    else if (type == "atomic")  run<AtomicCounter>("atomic", threads, millis);
    else if (type == "sharded") run<ShardedCounter>("sharded", threads, millis);
    else if (type == "approx")  run<ApproximateCounter>("approx", threads, millis);
    else { std::fprintf(stderr, "unknown counter type: %s\n", type.c_str()); return 1; }
    return 0;
}
