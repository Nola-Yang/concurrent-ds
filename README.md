# concurrent-ds

![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus&logoColor=white)
![CMake](https://img.shields.io/badge/build-CMake-064F8C?logo=cmake&logoColor=white)
![Header-only](https://img.shields.io/badge/library-header--only-success)
![License](https://img.shields.io/badge/license-MIT-blue)

A small, header-only C++20 library of **scalable concurrent data structures**, built
to study one question end-to-end: *what actually makes a shared-memory data structure
scale across cores, and what makes it fall off a cliff?*

It contains two families — concurrent **counters** and concurrent **hash sets** — each
implemented several ways, from the obvious-but-slow baseline to a lock-free design that
scales near-linearly. A reproducible benchmark harness measures all of them, and the
numbers below are real, collected on the machine described in
[Methodology](#methodology).

The recurring theme: **contention on a single cache line, not the number of threads, is
what kills throughput.** A shared atomic counter gets *slower* as you add cores; giving
each thread its own cache line makes the same workload scale ~7× on an 8-core machine.

---

## Highlights

- **Lock-free, dynamically-resizable hash set** with cooperative, chunked migration —
  threads grow the table together without ever holding a lock, using a per-slot
  "frozen" bit. ~**93M ops/s** at 12 threads, **14× faster** than fine-grained locking
  and **33× faster** than a fixed-capacity lock-free table.
- **Wait-free sharded counter** that turns a contention-bound problem into an
  embarrassingly parallel one: **295× faster** than a shared `fetch_add` at 12 threads.
- **Cache-line-aware throughout** — every piece of per-thread state is padded and
  aligned to avoid false sharing, which the benchmarks isolate and quantify.
- **Header-only**, no dependencies; CMake build, a correctness smoke test, and a
  dependency-free SVG plotter for the charts.

---

## What's inside

### Counters — `include/concurrent/counter.hpp`

All share `int64_t inc(int tid)` / `int64_t read()`.

| Type                 | Synchronization                              | Scales? |
|----------------------|----------------------------------------------|---------|
| `MutexCounter`       | one mutex around an integer                  | no — serializes |
| `AtomicCounter`      | single shared `fetch_add`                    | **negatively** — one hot cache line |
| `ShardedCounter`     | one cache-line-isolated count per thread     | yes — wait-free, exact read |
| `ApproximateCounter` | per-thread accumulators, periodic flush      | yes — trades exactness for speed |

### Hash sets — `include/concurrent/hash_set.hpp`

Open-addressed sets of 32-bit integer keys. All share
`bool insert(int tid, int key)` / `bool erase(int tid, int key)` / `int64_t sumKeys()`.

| Type                 | Synchronization                                       | Resizes? |
|----------------------|-------------------------------------------------------|----------|
| `FineGrainedHashSet` | one mutex per slot, optimistic unlocked probing       | no |
| `LockFreeHashSet`    | per-slot CAS, fixed capacity                          | no |
| `ResizableHashSet`   | per-slot CAS **+** lock-free cooperative migration    | **yes** |

---

## Results

Median of 3 × 2 s runs. See [Methodology](#methodology) for the setup and caveats.

### Counters scale only when threads stop sharing a cache line

<p align="center"><img src="results/counters_scaling.svg" width="680" alt="Counter throughput vs. threads"></p>

Throughput in increments/sec (note the log scale):

| threads | mutex | atomic | sharded | approx |
|--------:|------:|-------:|--------:|-------:|
| 1  | 233 M | **567 M** | 1.06 B | 2.72 B |
| 2  | 56 M  | 221 M | 2.10 B | 3.22 B |
| 4  | 65 M  | 93 M  | 3.83 B | 5.36 B |
| 8  | 68 M  | 35 M  | 6.49 B | 7.49 B |
| 12 | 68 M  | **25 M** | **7.50 B** | **8.19 B** |

The single shared atomic is *fastest* on one thread and **~22× slower at 12** — every
`fetch_add` bounces one cache line between cores. Sharding removes the sharing entirely
and the same workload scales with the cores.

### A lock-free, resizable hash set scales; locking and fixed-capacity do not

<p align="center"><img src="results/hashset_scaling.svg" width="680" alt="Hash-set throughput vs. threads"></p>

Throughput in ops/sec, 50/50 insert/erase, 1 M key range:

| threads | finegrained | lockfree (fixed) | resizable |
|--------:|------------:|-----------------:|----------:|
| 1  | 0.94 M | 0.44 M | 20.9 M |
| 4  | 3.73 M | 1.29 M | 59.4 M |
| 8  | 6.25 M | 2.39 M | 85.2 M |
| 12 | 6.39 M | 2.84 M | **93.1 M** |

The fixed-capacity lock-free set is the *slowest*: it never reclaims tombstones, so
deletes steadily clog its probe sequences. Adding on-demand resizing (which clears
tombstones as it migrates) is what unlocks the order-of-magnitude win.

### Under heavy contention, the resizable set degrades gracefully

<p align="center"><img src="results/hashset_contention.svg" width="680" alt="Hash-set throughput vs. contention"></p>

12 threads, shrinking the key range to force collisions. The locking and fixed designs
are already overhead-bound so they barely move; the resizable set loses some throughput
to extra migrations and CAS retries but stays far ahead.

---

## Quick start

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

ctest --test-dir build            # correctness smoke test

# one-off runs (CSV on stdout, human-readable summary on stderr):
./build/counter_bench sharded 8 2000              # type threads millis
./build/hashset_bench resizable 8 2000 1000 1000000   # type threads millis tableSize keyRange
```

Reproduce every chart:

```bash
./scripts/run_scaling.sh      # writes results/*.csv
python3 scripts/plot.py       # writes results/*.svg  (no dependencies)
```

Using the structures in your own code (header-only):

```cpp
#include "concurrent/hash_set.hpp"

concurrent::ResizableHashSet set(/*numThreads=*/8, /*initialCapacity=*/1024);
set.insert(tid, key);   // true if newly inserted
set.erase(tid, key);    // true if removed
```

---

## Design notes

**False sharing is the whole game.** Two variables on the same 64-byte cache line are,
as far as the coherence protocol is concerned, one variable: writing either invalidates
the line on every other core. Every piece of independent per-thread state here is wrapped
in `CachePadded<T>` (`include/concurrent/detail/cache.hpp`) so it sits alone on its line.
The `AtomicCounter` vs `ShardedCounter` gap above is a direct measurement of what
removing that sharing buys you.

**Sharding turns contention into parallelism.** `ShardedCounter` gives each thread its
own counter and only sums them on `read()`. Because only thread `tid` ever writes shard
`tid`, the increment needs no atomic RMW at all — it's wait-free. `ApproximateCounter`
goes further: it keeps a thread-local running total and folds it into the shared total
only every ~`max(1000, 30·threads)` increments, so the shared line is touched rarely.

**Lock-free resizing without a stop-the-world pause.** The hard part of a growable
lock-free table is moving N elements to a larger array while other threads keep mutating
it and nobody holds a lock. `ResizableHashSet` handles it with:

- a **frozen bit** (the top bit of each slot) — once a migrating thread CASes it on, no
  operation will ever mutate that slot again;
- **chunked, cooperative migration** — the old array is split into fixed-size chunks
  claimed via `fetch_add`, so every thread that touches the table helps move a chunk
  rather than waiting;
- **help-on-contention** — any operation that observes a frozen slot, or runs out of
  room, finishes the in-flight migration and retries on the new table.

Table occupancy is tracked with the `ApproximateCounter` from this same library: the hot
path checks a cheap estimate to decide whether to grow, and only the actual resize
decision pays for an exact count.

---

## Methodology

- **Hardware:** Apple M4 Pro (8 performance + 4 efficiency cores), macOS 26, Apple
  clang 17, `-O3 -march=native`, C++20.
- **Procedure:** each data point is the median of 3 runs of 2 s; threads start together
  on a spin barrier and hammer the structure until a deadline.
- **Hash-set workload:** 50% insert / 50% erase, uniformly random keys, initial table
  size 1000 (so the resizable set actually grows). Every run validates that the threads'
  running key-checksum equals the set's own sum of live keys.

**Caveats, stated plainly:** these are single-machine numbers and absolute throughput is
hardware- and allocator-dependent. The 8+4 asymmetric core layout is visible in the
data — scaling is steeper through 8 threads (the performance cores) and flattens as the
slower efficiency cores come in past 8. The *shapes* of the curves (shared-atomic
collapse, sharded near-linear scaling, the resizable-vs-fixed gap) are the portable
takeaways, not the exact figures.

---

## Repository layout

```
include/concurrent/
  counter.hpp            scalable counters
  hash_set.hpp           the three hash sets
  detail/cache.hpp       cache-line padding / alignment helpers
  detail/xxhash32.hpp    integer hash (xxHash32, third-party)
bench/
  counter_bench.cpp      counter throughput driver
  hashset_bench.cpp      hash-set throughput driver + validation
  harness.hpp            spin barrier, timer, per-thread PRNG
tests/smoke.cpp          single- and multi-threaded correctness checks
scripts/
  run_scaling.sh         runs the sweeps, writes results/*.csv
  plot.py                renders results/*.svg (no dependencies)
results/                 CSVs and SVG charts
```

## License

MIT — see [LICENSE](LICENSE). `detail/xxhash32.hpp` is derived from Stephan Brumme's
xxHash implementation and retains its original permissive terms.
