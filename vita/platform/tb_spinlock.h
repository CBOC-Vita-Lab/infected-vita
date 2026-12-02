// tb_spinlock.h: Zero-syscall acquire/release atomic spinlock for lightly contended hot paths.
// ~5 ns uncontended on Cortex-A9 vs ~1-2 us for std::mutex / SceKernelLwMutex.
// Never place an instance in uncached/CDRAM memory (ARM LDREX/STREX requires Normal Cacheable RAM).
#pragma once

#include <atomic>
#include <cstdint>

#if defined(__vita__)
#include <psp2/kernel/threadmgr.h>
#endif

namespace plat {

class TbSpinLock {
public:
    TbSpinLock() = default;
    TbSpinLock(const TbSpinLock&) = delete;
    TbSpinLock& operator=(const TbSpinLock&) = delete;

    inline void lock() noexcept {
        uint32_t expected = 0u;
        if (__builtin_expect(state_.compare_exchange_strong(expected, 1u, std::memory_order_acquire, std::memory_order_relaxed), 1)) {
            return;
        }
        lock_slow();
    }

    inline bool try_lock() noexcept {
        uint32_t expected = 0u;
        return state_.compare_exchange_strong(expected, 1u, std::memory_order_acquire, std::memory_order_relaxed);
    }

    inline void unlock() noexcept {
        state_.store(0u, std::memory_order_release);
    }

private:
    __attribute__((noinline)) void lock_slow() noexcept {
        for (unsigned spins = 0;; ++spins) {
            while (state_.load(std::memory_order_relaxed) != 0u) {
                if (spins < 64u) {
#if defined(__arm__)
                    __asm__ volatile("yield" ::: "memory");
#endif
                    ++spins;
                } else {
#if defined(__vita__)
                    sceKernelDelayThread(50);
#endif
                }
            }
            uint32_t expected = 0u;
            if (state_.compare_exchange_weak(expected, 1u, std::memory_order_acquire, std::memory_order_relaxed)) {
                return;
            }
        }
    }

    std::atomic<uint32_t> state_{0u};
};

class TbSpinGuard {
public:
    explicit TbSpinGuard(TbSpinLock& lock) noexcept : lock_(lock) { lock_.lock(); }
    ~TbSpinGuard() noexcept { lock_.unlock(); }
    TbSpinGuard(const TbSpinGuard&) = delete;
    TbSpinGuard& operator=(const TbSpinGuard&) = delete;

private:
    TbSpinLock& lock_;
};

}  // namespace plat
