// Throughput benchmark for the concurrent hash sets.
//
// Workers run a 50/50 insert/erase mix over random keys for a fixed window. Each
// successful insert adds the key to a per-thread checksum and each successful
// erase subtracts it; at the end that checksum must equal the set's own sum of
// live keys, which catches lost updates and torn state.
//
//   Usage: hashset_bench <type> <threads> <millis> <tableSize> <keyRange>
//   type in { finegrained, lockfree, resizable }
//
// Output (stdout): CSV `type,threads,keyRange,tableSize,millis,ops,throughput`.
// Human-readable progress + the validation result go to stderr.

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include "concurrent/hash_set.hpp"
#include "harness.hpp"

using namespace concurrent;

template <class Set>
static void run(const char* name, int threads, int millis, int tableSize, int keyRange) {
    Set set(threads, tableSize);
    bench::Barrier barrier(threads + 1);
    bench::Timer timer;
    std::atomic<bool> done{false};
    std::atomic<int64_t> totalOps{0};
    std::atomic<int64_t> checksum{0};  // sum of live keys, per the threads

    std::vector<std::thread> workers;
    workers.reserve(threads);
    for (int tid = 0; tid < threads; ++tid) {
        workers.emplace_back([&, tid]() {
            bench::Random rng;
            rng.seed(tid + 1);
            barrier.wait();

            int64_t ops = 0, localChecksum = 0;
            constexpr int kOpsPerTimeCheck = 512;
            for (; !done.load(std::memory_order_relaxed); ++ops) {
                if ((ops % kOpsPerTimeCheck) == 0 && timer.elapsedMillis() >= millis) {
                    done.store(true, std::memory_order_relaxed);
                    break;
                }
                int key = 1 + (rng.next() % keyRange);
                bool insertOp = (rng.next() & 1) == 0;
                if (insertOp) {
                    if (set.insert(tid, key)) localChecksum += key;
                } else {
                    if (set.erase(tid, key)) localChecksum -= key;
                }
            }
            totalOps.fetch_add(ops);
            checksum.fetch_add(localChecksum);
        });
    }

    timer.start();
    barrier.wait();
    for (auto& w : workers) w.join();

    int64_t ops = totalOps.load();
    int64_t elapsed = timer.elapsedMillis();
    int64_t throughput = elapsed > 0 ? ops * 1000 / elapsed : 0;

    int64_t dsSum = set.sumKeys();
    int64_t threadSum = checksum.load();
    bool ok = (dsSum == threadSum);

    std::fprintf(stderr, "%-11s threads=%-3d range=%-8d  %12lld ops  %12lld ops/s  [%s]\n",
                 name, threads, keyRange, (long long)ops, (long long)throughput,
                 ok ? "validation OK" : "VALIDATION FAILED");
    if (!ok) {
        std::fprintf(stderr, "  ds sum=%lld  thread sum=%lld\n",
                     (long long)dsSum, (long long)threadSum);
        std::exit(2);
    }
    std::printf("%s,%d,%d,%d,%d,%lld,%lld\n", name, threads, keyRange, tableSize, millis,
                (long long)ops, (long long)throughput);
}

int main(int argc, char** argv) {
    if (argc != 6) {
        std::fprintf(stderr,
                     "usage: %s <type> <threads> <millis> <tableSize> <keyRange>\n"
                     "  type in { finegrained, lockfree, resizable }\n",
                     argv[0]);
        return 1;
    }
    const std::string type = argv[1];
    const int threads = std::atoi(argv[2]);
    const int millis = std::atoi(argv[3]);
    const int tableSize = std::atoi(argv[4]);
    const int keyRange = std::atoi(argv[5]);
    if (threads <= 0 || threads >= detail::kMaxThreads || millis <= 0 ||
        tableSize <= 0 || keyRange <= 0) {
        std::fprintf(stderr, "bad arguments\n");
        return 1;
    }

    if (type == "finegrained")    run<FineGrainedHashSet>("finegrained", threads, millis, tableSize, keyRange);
    else if (type == "lockfree")  run<LockFreeHashSet>("lockfree", threads, millis, tableSize, keyRange);
    else if (type == "resizable") run<ResizableHashSet>("resizable", threads, millis, tableSize, keyRange);
    else { std::fprintf(stderr, "unknown set type: %s\n", type.c_str()); return 1; }
    return 0;
}
