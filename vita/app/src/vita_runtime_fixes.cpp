// vita_runtime_fixes.cpp: VitaSDK / newlib / pthread-embedded runtime fixes and VFP FTZ.
//
// 1. __wrap_pte_osSemaphoreCancellablePend: routes directly to blocking sceKernelWaitSema instead of
//    pthread-embedded's 500 us / 10 ms sceKernelDelayThread polling loop.
// 2. __env_lock / __env_unlock: replaces newlib's empty bx-lr stubs with a recursive TPIDRURO spinlock.
// 3. __wrap___sfp / __sfp_lock_acquire / __sfp_lock_release: routes internal newlib FILE allocation
//    through app_stdio_lock's recursive lock.
// 4. __wrap_remove: handles directories via rmdir() and returns EISDIR on non-empty dirs so
//    std::filesystem::remove_all never spins.
// 5. __wrap__lseek_r: guards invalid/negative fd before calling newlib's _lseek_r.
// 6. __wrap_pthread_create: bumps default (attr == nullptr) std::thread stack from VitaSDK's 32 KiB
//    to 128 KiB, enables VFP FZ|DN on every pthread, and keeps helper pthreads off Core 0 & Core 1.
#if defined(__vita__)

#include "vita_runtime_fixes.h"
#include "app_stdio_lock.h"

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <pthread.h>
#include <sys/reent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <psp2/kernel/clib.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

namespace {

std::atomic<int> g_vfp_ftz_on{1};
std::atomic<int> g_pthread_helper_mask{0};

inline uintptr_t read_tpidruro() noexcept {
    uintptr_t tp = 0;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(tp));
    return tp;
}

std::atomic<uintptr_t> g_env_owner{0};
int g_env_depth = 0;

inline uintptr_t env_self() noexcept {
    const uintptr_t tp = read_tpidruro();
    return tp ? tp : static_cast<uintptr_t>(sceKernelGetThreadId());
}

struct PthreadTramp {
    void* (*fn)(void*);
    void* arg;
};

void* pthread_tramp_main(void* p) {
    PthreadTramp t = *static_cast<PthreadTramp*>(p);
    std::free(p);
    infected_vfp_enable_ftz();
    const int mask = g_pthread_helper_mask.load(std::memory_order_acquire);
    if (mask != 0) {
        if (sceKernelChangeThreadCpuAffinityMask(0, mask) < 0) {
            sceKernelChangeThreadCpuAffinityMask(0, SCE_KERNEL_CPU_MASK_USER_2);
        }
    }
    return t.fn(t.arg);
}

}  // namespace

extern "C" {

void infected_pthread_set_helper_mask(int cpu_mask) {
    g_pthread_helper_mask.store(cpu_mask, std::memory_order_release);
}

void infected_vfp_enable_ftz(void) {
    if (!g_vfp_ftz_on.load(std::memory_order_relaxed)) return;
    uint32_t fpscr = 0;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    fpscr |= (1u << 24u) | (1u << 25u);  // FZ | DN
    __asm__ volatile("vmsr fpscr, %0" :: "r"(fpscr));
}

void infected_vfp_set_ftz_enabled(int enabled) {
    g_vfp_ftz_on.store(enabled ? 1 : 0, std::memory_order_release);
    uint32_t fpscr = 0;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    if (enabled) fpscr |= (1u << 24u) | (1u << 25u);
    else fpscr &= ~((1u << 24u) | (1u << 25u));
    __asm__ volatile("vmsr fpscr, %0" :: "r"(fpscr));
}

int infected_vfp_ftz_enabled(void) {
    return g_vfp_ftz_on.load(std::memory_order_relaxed);
}

// 1. Direct blocking wait for pthread-embedded semaphores (no 500 us / 10 ms cancel polling).
int __wrap_pte_osSemaphoreCancellablePend(SceUID semaphore, unsigned int* timeoutMs) {
    int result;
    if (timeoutMs) {
        SceUInt us = *timeoutMs > 4000000u ? 4000000000u : *timeoutMs * 1000u;
        result = sceKernelWaitSema(semaphore, 1, &us);
    } else {
        result = sceKernelWaitSema(semaphore, 1, nullptr);
    }
    if (result >= 0) return 0;
    return result == static_cast<int>(0x80028005) ? 3 : 2;  // SCE_KERNEL_ERROR_WAIT_TIMEOUT -> PTE_OS_TIMEOUT (3)
}

// 2. Strong __env_lock / __env_unlock overriding newlib's empty stubs.
void __env_lock(struct _reent*) {
    const uintptr_t me = env_self();
    if (g_env_owner.load(std::memory_order_acquire) == me) {
        ++g_env_depth;
        return;
    }
    uintptr_t expected = 0;
    for (unsigned tries = 0;
         !g_env_owner.compare_exchange_weak(expected, me, std::memory_order_acquire, std::memory_order_relaxed);
         ++tries) {
        expected = 0;
        if (tries >= 32u) sceKernelDelayThread(50);
    }
    g_env_depth = 1;
}

void __env_unlock(struct _reent*) {
    if (g_env_owner.load(std::memory_order_relaxed) != env_self()) return;
    if (--g_env_depth <= 0) {
        g_env_depth = 0;
        g_env_owner.store(0, std::memory_order_release);
    }
}

// 3. Serialize internal newlib FILE slot allocation (__sfp).
extern void* __real___sfp(struct _reent* r);
void __wrap___sfp_lock_acquire(void) { app::stdio_lock_acquire(); }
void __wrap___sfp_lock_release(void) { app::stdio_lock_release(); }
void* __wrap___sfp(struct _reent* r) {
    app::stdio_lock_acquire();
    void* fp = __real___sfp(r);
    app::stdio_lock_release();
    return fp;
}

// 4. Directory-safe remove() for std::filesystem::remove_all.
extern int __real_remove(const char* path);
int __wrap_remove(const char* path) {
    if (__real_remove(path) == 0) return 0;
    const int saved = errno;
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
        errno = saved;
        return -1;
    }
    if (rmdir(path) == 0) return 0;
    errno = EISDIR;
    return -1;
}

// 5. Guard invalid/negative descriptors passed to newlib _lseek_r.
extern _off_t __real__lseek_r(struct _reent* r, int fd, _off_t offset, int whence);
_off_t __wrap__lseek_r(struct _reent* r, int fd, _off_t offset, int whence) {
    if (fd < 0) {
        if (r) r->_errno = EBADF;
        errno = EBADF;
        return static_cast<_off_t>(-1);
    }
    return __real__lseek_r(r, fd, offset, whence);
}

// 6. Safe 128 KiB default pthread stack + VFP FTZ + Core 2/3 helper pinning.
extern int __real_pthread_create(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
int __wrap_pthread_create(pthread_t* th, const pthread_attr_t* attr, void* (*fn)(void*), void* arg) {
    pthread_attr_t sized;
    const pthread_attr_t* use_attr = attr;
    if (!use_attr) {
        pthread_attr_init(&sized);
        pthread_attr_setstacksize(&sized, 128u * 1024u);
        use_attr = &sized;
    }
    auto* t = static_cast<PthreadTramp*>(std::malloc(sizeof(PthreadTramp)));
    int r;
    if (t) {
        t->fn = fn;
        t->arg = arg;
        r = __real_pthread_create(th, use_attr, pthread_tramp_main, t);
        if (r != 0) std::free(t);
    } else {
        r = __real_pthread_create(th, use_attr, fn, arg);
    }
    if (!attr) pthread_attr_destroy(&sized);
    if (r != 0) {
        SceKernelFreeMemorySizeInfo fm{};
        fm.size = sizeof(fm);
        const int krc = sceKernelGetFreeMemorySize(&fm);
        size_t stksz = 128u * 1024u;
        if (attr) pthread_attr_getstacksize(attr, &stksz);
        sceClibPrintf("[pthread] create failed r=%d stack=%u kfree(rc=%d u=%.1f c=%.1f)\n",
                      r, static_cast<unsigned>(stksz), krc,
                      krc >= 0 ? fm.size_user / 1048576.0 : -1.0,
                      krc >= 0 ? fm.size_cdram / 1048576.0 : -1.0);
    }
    return r;
}

}  // extern "C"

#endif  // __vita__
