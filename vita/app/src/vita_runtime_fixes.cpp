// vita_runtime_fixes.cpp: VitaSDK / newlib / pthread-embedded runtime fixes and VFP FTZ.
//
// 1. __wrap_pte_osSemaphoreCancellablePend: routes directly to blocking sceKernelWaitSema instead of
//    pthread-embedded's 500 us / 10 ms sceKernelDelayThread polling loop.
// 2. __env_lock / __env_unlock: replaces newlib's empty bx-lr stubs with a recursive TPIDRURO spinlock.
// 3. __wrap___sfp / __sfp_lock_acquire / __sfp_lock_release: routes internal newlib FILE allocation
//    through app_stdio_lock's recursive lock.
// 4. __wrap_remove: handles directories via rmdir() and returns EISDIR on non-empty dirs so
//    std::filesystem::remove_all never spins.
// 5. __wrap__lseek_r: grabs VitaSDK descriptor via __vita_fd_grab, rejects null/non-file descriptors
//    with EBADF (preventing newlib's 0x4 data abort on closed fds), and runs sceIoLseek32 while holding it.
// 6. __wrap_pthread_create: enforces a 128 KiB minimum stack floor (even when attr != nullptr unless a
//    custom stack address is provided), enables VFP FZ|DN on every pthread, and keeps helper pthreads
//    off Core 0 & Core 1.
#if defined(__vita__)

#include "vita_runtime_fixes.h"
#include "app_stdio_lock.h"
#include "vita_rend_arena.h"

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <sys/reent.h>
#include <sys/stat.h>
#include <unistd.h>

#include <psp2/io/fcntl.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

extern "C" {
void* __vita_fd_grab(int fd);
void __vita_fd_drop(void* descriptor);
int __vita_sce_errno_to_errno(int code, int is_net);
}

namespace {

std::atomic<int> g_vfp_ftz_on{1};
std::atomic<int> g_pthread_helper_mask{0};
std::atomic<int> g_bad_seeks{0};

constexpr size_t kMinPthreadStackBytes = 128u * 1024u;

void copy_pthread_attr(const pthread_attr_t* src, pthread_attr_t* dst) noexcept {
    int val = 0;
    if (pthread_attr_getdetachstate(src, &val) == 0) pthread_attr_setdetachstate(dst, val);
    sched_param sp{};
    if (pthread_attr_getschedparam(src, &sp) == 0) pthread_attr_setschedparam(dst, &sp);
    pthread_attr_t* mut_src = const_cast<pthread_attr_t*>(src);
    if (pthread_attr_getschedpolicy(mut_src, &val) == 0) pthread_attr_setschedpolicy(dst, val);
    if (pthread_attr_getinheritsched(mut_src, &val) == 0) pthread_attr_setinheritsched(dst, val);
    if (pthread_attr_getscope(src, &val) == 0) pthread_attr_setscope(dst, val);
    size_t guard_sz = 0u;
    if (pthread_attr_getguardsize(src, &guard_sz) == 0) pthread_attr_setguardsize(dst, guard_sz);
}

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
    if (!timeoutMs) {
        const int result = sceKernelWaitSema(semaphore, 1, nullptr);
        if (result >= 0) return 0;
        return result == static_cast<int>(0x80028005) ? 3 : 2;  // SCE_KERNEL_ERROR_WAIT_TIMEOUT -> PTE_OS_TIMEOUT (3)
    }
    unsigned int remaining_ms = *timeoutMs;
    for (;;) {
        const unsigned int chunk_ms = remaining_ms > 4000000u ? 4000000u : remaining_ms;
        SceUInt us = chunk_ms * 1000u;
        const int result = sceKernelWaitSema(semaphore, 1, &us);
        if (result >= 0) return 0;
        if (result != static_cast<int>(0x80028005)) return 2;
        remaining_ms -= chunk_ms;
        if (remaining_ms == 0u) return 3;  // SCE_KERNEL_ERROR_WAIT_TIMEOUT -> PTE_OS_TIMEOUT (3)
    }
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
void __wrap___sfp_lock_acquire(void) { (void)app::stdio_lock_acquire(); }
void __wrap___sfp_lock_release(void) { app::stdio_lock_release(); }
void* __wrap___sfp(struct _reent* r) {
    if (!app::stdio_lock_acquire()) {
        if (r) r->_errno = EBUSY;
        else errno = EBUSY;
        return nullptr;
    }
    infected_rend_arena_bypass_push();
    void* fp = __real___sfp(r);
    infected_rend_arena_bypass_pop();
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

// 5. Guard invalid/closed descriptors passed to newlib _lseek_r (prevents 0x4 null-FD data abort).
extern _off_t __real__lseek_r(struct _reent* r, int fd, _off_t offset, int whence);
_off_t __wrap__lseek_r(struct _reent* r, int fd, _off_t offset, int whence) {
    void* descriptor = (fd >= 0) ? __vita_fd_grab(fd) : nullptr;
    if (!descriptor) {
        if (g_bad_seeks.fetch_add(1, std::memory_order_relaxed) < 3) {
            sceClibPrintf("[stdio] seek on file handle %d, which is not open: refused (EBADF)\n", fd);
        }
        if (r) r->_errno = EBADF;
        else errno = EBADF;
        return static_cast<_off_t>(-1);
    }
    // VitaSDK's newlib descriptor layout: SceUID at offset 0, 4-byte descriptor type (0 = regular file) at offset 4.
    // Hold the grabbed descriptor across sceIoLseek32 so a concurrent close/reopen cannot race.
    static_assert(sizeof(SceUID) == 4 && sizeof(_off_t) == sizeof(long), "newlib descriptor layout");
    const unsigned char* raw = static_cast<const unsigned char*>(descriptor);
    SceUID uid;
    uint32_t type = 0;
    std::memcpy(&uid, raw, sizeof(uid));
    std::memcpy(&type, raw + 4, sizeof(type));
    if (type != 0u) {
        __vita_fd_drop(descriptor);
        if (r) r->_errno = ESPIPE;
        else errno = ESPIPE;
        return static_cast<_off_t>(-1);
    }
    int sce_whence;
    switch (whence) {
        case SEEK_SET: sce_whence = SCE_SEEK_SET; break;
        case SEEK_CUR: sce_whence = SCE_SEEK_CUR; break;
        case SEEK_END: sce_whence = SCE_SEEK_END; break;
        default:
            __vita_fd_drop(descriptor);
            if (r) r->_errno = EINVAL;
            else errno = EINVAL;
            return static_cast<_off_t>(-1);
    }
    const long result = sceIoLseek32(uid, offset, sce_whence);
    __vita_fd_drop(descriptor);
    if (result >= 0) return static_cast<_off_t>(result);
    const int code = __vita_sce_errno_to_errno(static_cast<int>(result), 0);
    if (r) r->_errno = code ? code : EBADF;
    else errno = code ? code : EBADF;
    return static_cast<_off_t>(-1);
}

// 6. Safe 128 KiB minimum pthread stack floor + VFP FTZ + Core 2/3 helper pinning.
extern int __real_pthread_create(pthread_t*, const pthread_attr_t*, void* (*)(void*), void*);
int __wrap_pthread_create(pthread_t* th, const pthread_attr_t* attr, void* (*fn)(void*), void* arg) {
    bool need_override = (attr == nullptr);
    size_t stack_sz = 0u;
    if (attr != nullptr) {
        void* custom_addr = nullptr;
        bool has_custom_stack = false;
        if (pthread_attr_getstack(attr, &custom_addr, &stack_sz) == 0 && custom_addr != nullptr) {
            has_custom_stack = true;
        }
        if (!has_custom_stack) {
            if (pthread_attr_getstacksize(attr, &stack_sz) != 0 || stack_sz < kMinPthreadStackBytes) {
                need_override = true;
            }
        }
    }
    pthread_attr_t local_attr;
    bool local_init = false;
    const pthread_attr_t* use_attr = attr;
    size_t log_stack = kMinPthreadStackBytes;
    if (!need_override) {
        if (stack_sz != 0u) log_stack = stack_sz;
    } else if (pthread_attr_init(&local_attr) == 0) {
        local_init = true;
        if (attr != nullptr) copy_pthread_attr(attr, &local_attr);
        pthread_attr_setstacksize(&local_attr, kMinPthreadStackBytes);
        use_attr = &local_attr;
    } else if (attr != nullptr && pthread_attr_getstacksize(attr, &stack_sz) == 0 && stack_sz != 0u) {
        log_stack = stack_sz;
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
    if (local_init) pthread_attr_destroy(&local_attr);
    if (r != 0) {
        SceKernelFreeMemorySizeInfo fm{};
        fm.size = sizeof(fm);
        const int krc = sceKernelGetFreeMemorySize(&fm);
        sceClibPrintf("[pthread] create failed r=%d stack=%u kfree(rc=%d u=%.1f c=%.1f)\n",
                      r, static_cast<unsigned>(log_stack), krc,
                      krc >= 0 ? fm.size_user / 1048576.0 : -1.0,
                      krc >= 0 ? fm.size_cdram / 1048576.0 : -1.0);
    }
    return r;
}

}  // extern "C"

#endif  // __vita__
