#pragma once

#include <algorithm>
#include <pthread.h>
#include <system_error>
#include <utility>
#include <vector>

/// A read-write latch that prefers writers: once a writer waits, new readers wait as well, so that
/// statements that keep overlapping cannot starve a statement that needs the latch exclusive (the
/// std::shared_mutex of glibc prefers readers). A thread may take it shared again while it holds it
/// shared: subqueries run as statements of their own and latch what their statement already holds.
/// The second request must not queue behind a writer that waits for the first, so it only counts. A
/// thread releases the shared latches it took itself. Meets the SharedMutex requirements of
/// std::shared_lock and std::unique_lock.
class SharedLatch {
public:
    SharedLatch() {
        pthread_rwlockattr_t attributes;
        pthread_rwlockattr_init(&attributes);
#ifdef __GLIBC__
        pthread_rwlockattr_setkind_np(&attributes, PTHREAD_RWLOCK_PREFER_WRITER_NONRECURSIVE_NP);
#endif
        pthread_rwlock_init(&_latch, &attributes);
        pthread_rwlockattr_destroy(&attributes);
    }

    ~SharedLatch() { pthread_rwlock_destroy(&_latch); }

    SharedLatch(const SharedLatch &) = delete;
    SharedLatch & operator =(const SharedLatch &) = delete;

    void lock() { check(pthread_rwlock_wrlock(&_latch)); }
    bool try_lock() { return pthread_rwlock_trywrlock(&_latch) == 0; }
    void unlock() { pthread_rwlock_unlock(&_latch); }

    void lock_shared() {
        if (again()) return;
        check(pthread_rwlock_rdlock(&_latch));
        _held.emplace_back(this, 1);
    }
    bool try_lock_shared() {
        if (again()) return true;
        if (pthread_rwlock_tryrdlock(&_latch) != 0) return false;
        _held.emplace_back(this, 1);
        return true;
    }
    void unlock_shared() {
        auto it = held();
        if (--it->second > 0) return;
        _held.erase(it);
        pthread_rwlock_unlock(&_latch);
    }

private:
    static void check(int error) {
        if (error != 0) throw std::system_error(error, std::generic_category());
    }

    using Held = std::vector<std::pair<const SharedLatch *, size_t>>;

    Held::iterator held() {
        return std::find_if(_held.begin(), _held.end(), [this](const auto & entry) { return entry.first == this; });
    }

    /// Counts the request if this thread holds the latch shared. \returns Whether it does
    bool again() {
        auto it = held();
        if (it == _held.end()) return false;
        ++it->second;
        return true;
    }

    /// the latches this thread holds shared, and how many times
    static inline thread_local Held _held;

    pthread_rwlock_t _latch;
};
