#pragma once

// Three concurrent hash sets of 32-bit integer keys, sharing one interface so a
// single benchmark can drive all of them:
//
//     bool    insert(int tid, int key);   // true iff key was newly added
//     bool    erase (int tid, int key);   // true iff key was present and removed
//     int64_t sumKeys();                  // sum of live keys (quiescent check)
//
// All three use open addressing with linear probing. They differ only in how
// they synchronize, which is the interesting part:
//
//   FineGrainedHashSet  - one mutex per slot, optimistic unlocked reads
//   LockFreeHashSet     - lock-free via per-slot CAS, fixed capacity
//   ResizableHashSet    - lock-free AND grows on demand via cooperative migration
//
// Keys must be positive (0 is the EMPTY sentinel). The resizable variant also
// reserves the top bit and INT32_MAX as control values, so usable keys are in
// [1, 2^31 - 2).

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <thread>

#include "concurrent/counter.hpp"
#include "concurrent/detail/cache.hpp"
#include "concurrent/detail/xxhash32.hpp"

namespace concurrent {

// --------------------------------------------------------------------------
// FineGrainedHashSet: lock-per-slot with optimistic reads.
//
// Probing reads slots WITHOUT locking; a lock is taken only at the slot we
// intend to mutate, and the slot is re-checked after locking (it may have
// changed between the unlocked read and acquiring the lock). Far cheaper than
// locking every probed slot, while staying easy to reason about.
// --------------------------------------------------------------------------
class FineGrainedHashSet {
public:
    static constexpr int EMPTY = 0;
    static constexpr int TOMBSTONE = -1;

    FineGrainedHashSet(int /*numThreads*/, int capacity)
        : capacity_(capacity), data_(new Slot[capacity]) {}
    ~FineGrainedHashSet() { delete[] data_; }

    bool insert(int /*tid*/, int key) {
        std::uint32_t h = detail::hash_u32(key);
        for (int i = 0; i < capacity_; ++i) {
            int index = (h % capacity_ + i) % capacity_;
            int found = data_[index].key;            // unlocked read
            if (found == key) return false;
            if (found == EMPTY) {
                std::lock_guard<std::mutex> g(data_[index].lock);
                found = data_[index].key;            // re-check under lock
                if (found == EMPTY) { data_[index].key = key; return true; }
                if (found == key) return false;
            }
        }
        return false;  // table full
    }

    bool erase(int /*tid*/, int key) {
        std::uint32_t h = detail::hash_u32(key);
        for (int i = 0; i < capacity_; ++i) {
            int index = (h % capacity_ + i) % capacity_;
            int found = data_[index].key;
            if (found == EMPTY) return false;
            if (found == key) {
                std::lock_guard<std::mutex> g(data_[index].lock);
                found = data_[index].key;
                if (found == key) { data_[index].key = TOMBSTONE; return true; }
                if (found == EMPTY) return false;
            }
        }
        return false;
    }

    int64_t sumKeys() {
        int64_t sum = 0;
        for (int i = 0; i < capacity_; ++i) {
            int k = data_[i].key;
            if (k != EMPTY && k != TOMBSTONE) sum += k;
        }
        return sum;
    }

private:
    struct alignas(detail::kCacheLine) Slot {
        volatile int key = EMPTY;
        std::mutex lock;
    };
    int capacity_;
    Slot* data_;
};

// --------------------------------------------------------------------------
// LockFreeHashSet: open addressing with a CAS per slot, fixed capacity.
//
// No locks at all. insert claims an EMPTY slot with compare_exchange; erase
// CASes a matching key to TOMBSTONE. Lock-free progress: a failed CAS means some
// other thread succeeded, so the system as a whole always advances.
//
// Limitation by design: capacity is fixed and tombstones are never reclaimed, so
// a delete-heavy workload eventually clogs probe sequences. ResizableHashSet
// below removes both limits.
// --------------------------------------------------------------------------
class LockFreeHashSet {
public:
    static constexpr int EMPTY = 0;
    static constexpr int TOMBSTONE = -1;

    LockFreeHashSet(int /*numThreads*/, int capacity)
        : capacity_(capacity), data_(new std::atomic<int>[capacity]) {
        for (int i = 0; i < capacity; ++i) data_[i].store(EMPTY, std::memory_order_relaxed);
    }
    ~LockFreeHashSet() { delete[] data_; }

    bool insert(int /*tid*/, int key) {
        std::uint32_t h = detail::hash_u32(key);
        int index = h % capacity_;
        for (int i = 0; i < capacity_; ++i) {
            int expected = EMPTY;
            if (data_[index].compare_exchange_strong(expected, key)) return true;
            if (expected == key) return false;       // CAS told us the current value
            if (++index == capacity_) index = 0;
        }
        return false;
    }

    bool erase(int /*tid*/, int key) {
        std::uint32_t h = detail::hash_u32(key);
        int index = h % capacity_;
        for (int i = 0; i < capacity_; ++i) {
            int found = data_[index].load();
            if (found == EMPTY) return false;
            if (found == key) {
                int expected = key;
                return data_[index].compare_exchange_strong(expected, TOMBSTONE);
            }
            if (++index == capacity_) index = 0;
        }
        return false;
    }

    int64_t sumKeys() {
        int64_t sum = 0;
        for (int i = 0; i < capacity_; ++i) {
            int k = data_[i].load();
            if (k != EMPTY && k != TOMBSTONE) sum += k;
        }
        return sum;
    }

private:
    int capacity_;
    std::atomic<int>* data_;
};

// --------------------------------------------------------------------------
// ResizableHashSet: lock-free open addressing that grows under load.
//
// The hard part of a growable lock-free table is migration: moving N elements to
// a bigger array while other threads keep inserting and erasing, with nobody
// holding a lock. The approach here (a marked-bit, cooperative, chunked migration
// in the style of Maier/Sanders/Dementiev's growt and Liu/Spear's hash tables):
//
//   * Each slot is an atomic<int>. The top bit (MARKED_MASK) is a "frozen" flag.
//   * To grow, a thread CASes in a new, larger table whose `old` points at the
//     current array, then everyone cooperates to migrate.
//   * Migration is split into fixed-size CHUNKs claimed via fetch_add. A migrating
//     thread marks each old slot (freezing it), then copies live keys forward.
//   * Any operation that sees a marked slot, or that can't make progress, helps
//     finish the in-flight migration before retrying on the new table.
//
// Size and tombstone counts are tracked with ApproximateCounter: the hot path
// reads a cheap estimate, and only the resize decision pays for an exact count.
// --------------------------------------------------------------------------
class ResizableHashSet {
public:
    ResizableHashSet(int numThreads, int capacity) : numThreads_(numThreads) {
        current_.store(new Table(capacity, numThreads), std::memory_order_release);
    }
    ~ResizableHashSet() { delete current_.load(); }

    bool insert(int tid, int key) {
    retry:
        Table* t = current_.load();
        helpMigration(tid, t);

        std::uint32_t h = detail::hash_u32(key);
        int index = h % t->capacity;
        for (int i = 0; i < t->capacity; ++i) {
            if (growIfNeeded(tid, t, i)) goto retry;

            int found = t->data[index].load();
            if (found & MARKED_MASK) goto retry;     // slot frozen by a migration
            if (found == key) return false;
            if (found != EMPTY) { if (++index == t->capacity) index = 0; continue; }

            int expected = EMPTY;
            if (t->data[index].compare_exchange_strong(expected, key)) {
                t->size->inc(tid);
                return true;
            }
            if (expected & MARKED_MASK) goto retry;
            if (expected == key) return false;
            if (++index == t->capacity) index = 0;
        }

        // Probed the whole table without finding room: force a grow and retry.
        startMigration(tid, t);
        goto retry;
    }

    bool erase(int tid, int key) {
    retry:
        Table* t = current_.load();
        helpMigration(tid, t);

        std::uint32_t h = detail::hash_u32(key);
        int index = h % t->capacity;
        for (int i = 0; i < t->capacity; ++i) {
            int found = t->data[index].load();
            if (found & MARKED_MASK) goto retry;
            if (found == EMPTY) return false;
            if (found == key) {
                if (t->data[index].compare_exchange_strong(found, TOMBSTONE)) {
                    t->tombstones->inc(tid);
                    return true;
                }
                if (found & MARKED_MASK) goto retry;
                return false;  // someone else removed/replaced it
            }
            if (++index == t->capacity) index = 0;
        }
        return false;
    }

    int64_t sumKeys() {
        Table* t = current_.load();
        helpMigration(0, t);
        t = current_.load();
        int64_t sum = 0;
        for (int i = 0; i < t->capacity; ++i) {
            int k = t->data[i].load(std::memory_order_relaxed);
            if (k != EMPTY && k != TOMBSTONE && !(k & MARKED_MASK)) sum += k;
        }
        return sum;
    }

private:
    enum : int {
        MARKED_MASK = static_cast<int>(0x80000000),  // slot frozen for migration
        TOMBSTONE = static_cast<int>(0x7FFFFFFF),    // erased
        EMPTY = 0,
    };
    static constexpr int CHUNK_SIZE = 4096;
    static constexpr int PROBE_EXPAND_THRESHOLD = 25;

    struct Table {
        std::atomic<int>* data;
        std::atomic<int>* old;
        int capacity;
        int oldCapacity;
        ApproximateCounter* size;        // live + tombstone slots (occupancy estimate)
        ApproximateCounter* tombstones;  // erased slots
        std::atomic<int> chunksClaimed;
        std::atomic<int> chunksDone;

        Table(int cap, int numThreads)
            : old(nullptr), capacity(cap), oldCapacity(0), chunksClaimed(0), chunksDone(0) {
            data = new std::atomic<int>[cap];
            for (int i = 0; i < cap; ++i) data[i].store(EMPTY, std::memory_order_relaxed);
            size = new ApproximateCounter(numThreads);
            tombstones = new ApproximateCounter(numThreads);
        }
        ~Table() {
            delete[] data;
            delete size;
            delete tombstones;
        }
    };

    bool growIfNeeded(int tid, Table* t, int probe) {
        int totalOldChunks = (t->oldCapacity + CHUNK_SIZE - 1) / CHUNK_SIZE;
        if (t->chunksDone.load() < totalOldChunks) return false;  // migration in flight

        if (t->size->read() > t->capacity / 2) { startMigration(tid, t); return true; }
        // Long probe sequences are the early warning that the cheap estimate is
        // stale; pay for an exact count before deciding.
        if (probe >= PROBE_EXPAND_THRESHOLD && t->size->readExact() > t->capacity / 2) {
            startMigration(tid, t);
            return true;
        }
        return false;
    }

    void helpMigration(int tid, Table* t) {
        int totalOldChunks = (t->oldCapacity + CHUNK_SIZE - 1) / CHUNK_SIZE;
        if (t->chunksDone.load() >= totalOldChunks) return;
        while (true) {
            int myChunk = t->chunksClaimed.fetch_add(1);
            if (myChunk >= totalOldChunks) break;
            migrateChunk(tid, t, myChunk);
            t->chunksDone.fetch_add(1);
        }
        while (t->chunksDone.load() < totalOldChunks) std::this_thread::yield();
    }

    void startMigration(int tid, Table* t) {
        Table* cur = current_.load();
        if (cur != t) { helpMigration(tid, cur); return; }

        int64_t occupied = t->size->readExact();
        int64_t tombstones = t->tombstones->readExact();
        int64_t live = std::max<int64_t>(1, occupied - tombstones);
        int newCap = static_cast<int>(4 * live);  // target ~25% load after the move

        Table* next = new Table(newCap, numThreads_);
        next->old = t->data;
        next->oldCapacity = t->capacity;

        Table* expected = t;
        if (current_.compare_exchange_strong(expected, next)) {
            helpMigration(tid, next);
        } else {
            next->old = nullptr;  // lost the race; don't double-free the shared array
            delete next;
            helpMigration(tid, expected);
        }
    }

    void migrateChunk(int tid, Table* t, int chunk) {
        int start = chunk * CHUNK_SIZE;
        int end = std::min(start + CHUNK_SIZE, t->oldCapacity);
        for (int i = start; i < end; ++i) {
            int cur = t->old[i].load();
            while (!(cur & MARKED_MASK)) {
                // Freeze the old slot; once marked, no operation will mutate it.
                if (t->old[i].compare_exchange_strong(cur, cur | MARKED_MASK)) {
                    if (cur != EMPTY && cur != TOMBSTONE) {
                        std::uint32_t h = detail::hash_u32(cur);
                        int index = h % t->capacity;
                        for (int j = 0; j < t->capacity; ++j) {
                            int exp = EMPTY;
                            if (t->data[index].compare_exchange_strong(exp, cur)) {
                                t->size->inc(tid);
                                break;
                            }
                            if (exp == cur) break;  // already migrated by a helper
                            if (++index == t->capacity) index = 0;
                        }
                    }
                    break;
                }
            }
        }
    }

    detail::CachePadded<int> pad_front_;
    std::atomic<Table*> current_;
    int numThreads_;
    detail::CachePadded<int> pad_back_;
};

}  // namespace concurrent
