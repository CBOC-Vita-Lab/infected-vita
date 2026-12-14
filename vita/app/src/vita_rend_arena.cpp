// vita_rend_arena.cpp: Lock-free 3-owner segregated slab allocator for Core 2 (ge-walker), Core 3 (ge-decode), and Core 1 (GL).
//
// VitaSDK newlib's malloc uses one process-wide SceKernelLwMutex without priority inheritance: lower-priority
// Core 3 helpers (iso-readahead, hdtex, vitaGL GC) inside malloc stall high-priority Core 2 / Core 1 frames.
// All 3 owner slabs (16 B .. 256 KiB, 28 classes, 8 B header) are sliced from a single contiguous
// slab carved out of newlib's heap (__real_malloc) so is_arena_ptr() is a 2-instruction range check and
// every arena pointer automatically falls within vitaGL's VGL_MEM_EXTERNAL / sceGxmMapMemory range.
//
// Hardening:
//   * Atomic kMagic (0xA7E4) -> kFreed (0xDEAD) CAS double-free guard in free(), validated in realloc() & malloc_usable_size().
//   * Per-class lock-free MPSC intrusive remote_free[kClasses] Treiber stacks drained per class on owner alloc().
//   * <= 4x block splitting before falling back to __real_malloc.
//   * __wrap_setvbuf bypass + __wrap__free_r + __wrap__realloc_r + __wrap_malloc_usable_size for complete newlib FILE* / CRT safety.
//   * std::set_new_handler emergency 512 KiB reserve that releases and logs cleanly before aborting on OOM.

#include "vita_rend_arena.h"
#include "platform.h"

#if defined(__vita__)
#include <psp2/kernel/clib.h>
#endif

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

extern "C" {
void* __real_malloc(size_t size);
void __real_free(void* ptr);
void* __real_realloc(void* ptr, size_t size);
void* __real_calloc(size_t nmemb, size_t size);
size_t __real_malloc_usable_size(void* ptr);
int __real_setvbuf(FILE* stream, char* buf, int mode, size_t size);
void __real__free_r(struct _reent* r, void* ptr);
void* __real__realloc_r(struct _reent* r, void* ptr, size_t size);
}

namespace {

constexpr uint16_t kMagic = 0xA7E4u;
constexpr uint16_t kFreed = 0xDEADu;
constexpr uint32_t kNumOwners = 3u;
constexpr int kClasses = 28;
constexpr size_t kMinArenaBytes = 256u * 1024u;
constexpr size_t kOomReserveBytes = 512u * 1024u;

constexpr uint32_t kSize[kClasses] = {
    16, 32, 48, 64, 96, 128, 192, 256, 384, 512, 768, 1024,
    1536, 2048, 3072, 4096, 6144, 8192, 12288, 16384, 24576, 32768, 49152, 65536, 98304, 131072, 196608, 262144
};

struct alignas(8) Hdr {
    uint16_t magic;
    uint8_t cls;
    uint8_t owner;
    uint32_t pad;
};
static_assert(sizeof(Hdr) == 8u, "Hdr must keep 8-byte payload alignment");

struct Node {
    Node* next;
};

struct alignas(64) SlabArena {
    uint8_t* base = nullptr;
    uint8_t* top = nullptr;
    uint8_t* end = nullptr;
    Node* free_list[kClasses] = {};
    std::atomic<Node*> remote_free[kClasses] = {};
    int bypass_depth = 0;
    uint32_t allocs = 0;
    std::atomic<uint32_t> fallbacks{0};
    std::atomic<uint32_t> remote_frees{0};
    uint32_t live_bytes = 0;
    uint32_t peak_bytes = 0;
    uint8_t id = 0;

    void bind(uint8_t* slab_base, size_t bytes, uint8_t arena_id) noexcept {
        id = arena_id;
        base = slab_base;
        top = slab_base;
        end = slab_base + bytes;
    }

    static inline int cls_for(size_t n) noexcept {
        if (n <= 64u) return (n <= 16u) ? 0 : static_cast<int>((n - 1u) >> 4);
        if (n > 262144u) return -1;
        const uint32_t x = static_cast<uint32_t>(n - 1u);
        const int b = 31 - __builtin_clz(x);
        return (b << 1) - 8 + static_cast<int>((x >> (b - 1)) & 1u);
    }

    inline void drain_remote_class(int c) noexcept {
        Node* n = remote_free[c].exchange(nullptr, std::memory_order_acquire);
        if (!n) return;
        Node* head = free_list[c];
        uint32_t freed_bytes = 0;
        const uint32_t sz = kSize[c];
        while (n) {
            Node* nx = n->next;
            n->next = head;
            head = n;
            freed_bytes += sz;
            n = nx;
        }
        free_list[c] = head;
        live_bytes -= freed_bytes;
    }

    inline void* alloc(size_t n) noexcept {
        if (!base || bypass_depth > 0) return nullptr;
        const int c = cls_for(n ? n : 1u);
        if (c < 0) return nullptr;
        if (remote_free[c].load(std::memory_order_relaxed) != nullptr) {
            drain_remote_class(c);
        }
        void* p = nullptr;
        if (Node* f = free_list[c]) {
            free_list[c] = f->next;
            auto* h = reinterpret_cast<Hdr*>(reinterpret_cast<uint8_t*>(f) - sizeof(Hdr));
            h->cls = static_cast<uint8_t>(c);
            h->owner = id;
            __atomic_store_n(&h->magic, kMagic, __ATOMIC_RELAXED);
            p = f;
        } else {
            const size_t need = sizeof(Hdr) + kSize[c];
            if (static_cast<size_t>(end - top) < need) {
                // Split a moderately larger free block (<= 4x) before falling back to newlib malloc,
                // avoiding shredding 32..128 KiB vertex/index slabs into tiny fragments.
                int d = c + 1;
                while (d < kClasses && kSize[d] <= kSize[c] * 4u) {
                    if (free_list[d] == nullptr && remote_free[d].load(std::memory_order_relaxed) != nullptr) {
                        drain_remote_class(d);
                    }
                    if (free_list[d] != nullptr) break;
                    ++d;
                }
                if (d >= kClasses || kSize[d] > kSize[c] * 4u || free_list[d] == nullptr) {
                    fallbacks.fetch_add(1u, std::memory_order_relaxed);
                    return nullptr;
                }
                Node* big = free_list[d];
                free_list[d] = big->next;
                uint8_t* q = reinterpret_cast<uint8_t*>(big) - sizeof(Hdr);
                uint8_t* const qend = q + sizeof(Hdr) + kSize[d];
                auto* h0 = reinterpret_cast<Hdr*>(q);
                h0->cls = static_cast<uint8_t>(c);
                h0->owner = id;
                h0->pad = 0;
                __atomic_store_n(&h0->magic, kMagic, __ATOMIC_RELAXED);
                p = h0 + 1;
                q += need;
                while (static_cast<size_t>(qend - q) >= need) {
                    auto* h = reinterpret_cast<Hdr*>(q);
                    h->cls = static_cast<uint8_t>(c);
                    h->owner = id;
                    h->pad = 0;
                    __atomic_store_n(&h->magic, kFreed, __ATOMIC_RELAXED);
                    auto* nn = reinterpret_cast<Node*>(h + 1);
                    nn->next = free_list[c];
                    free_list[c] = nn;
                    q += need;
                }
                ++allocs;
                live_bytes += kSize[c];
                if (live_bytes > peak_bytes) peak_bytes = live_bytes;
                return p;
            }
            auto* h = reinterpret_cast<Hdr*>(top);
            top += need;
            h->cls = static_cast<uint8_t>(c);
            h->owner = id;
            h->pad = 0;
            __atomic_store_n(&h->magic, kMagic, __ATOMIC_RELAXED);
            p = h + 1;
        }
        ++allocs;
        live_bytes += kSize[c];
        if (live_bytes > peak_bytes) peak_bytes = live_bytes;
        return p;
    }

    inline void free_block(void* p, uint8_t cls, bool is_owner) noexcept {
        auto* n = static_cast<Node*>(p);
        if (is_owner) {
            n->next = free_list[cls];
            free_list[cls] = n;
            live_bytes -= kSize[cls];
            return;
        }
        remote_frees.fetch_add(1u, std::memory_order_relaxed);
        Node* head = remote_free[cls].load(std::memory_order_relaxed);
        do {
            n->next = head;
        } while (!remote_free[cls].compare_exchange_weak(head, n, std::memory_order_release, std::memory_order_relaxed));
    }
};

// Owner indices match Hdr::owner: 0 = walker, 1 = gl, 2 = decode.
SlabArena g_arenas[kNumOwners];
SlabArena& g_walker_arena = g_arenas[0];
SlabArena& g_gl_arena = g_arenas[1];
SlabArena& g_decode_arena = g_arenas[2];
alignas(64) std::atomic<uintptr_t> g_owner_tp[kNumOwners] = {};

uintptr_t g_slab_base = 0;
uintptr_t g_slab_size = 0;
std::atomic<int> g_enabled{0};
std::atomic<int> g_init_done{0};
void* g_oom_reserve = nullptr;
std::atomic<int> g_oom_installed{0};

inline uintptr_t read_tpidruro() noexcept {
#if defined(__vita__) || (defined(__arm__) && !defined(__aarch64__) && !defined(__thumb2_only__))
    uintptr_t tp = 0;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(tp));
    return tp;
#else
    return 0;
#endif
}

inline bool is_arena_ptr(const void* p) noexcept {
    const uintptr_t base = __atomic_load_n(&g_slab_base, __ATOMIC_RELAXED);
    const uintptr_t size = __atomic_load_n(&g_slab_size, __ATOMIC_RELAXED);
    return size != 0u && (reinterpret_cast<uintptr_t>(p) - base) < size;
}

inline SlabArena* current_owner_arena() noexcept {
    if (__builtin_expect(g_enabled.load(std::memory_order_relaxed) == 0, 0)) return nullptr;
    const uintptr_t tp = read_tpidruro();
    if (tp == 0u) return nullptr;
    if (tp == g_owner_tp[0].load(std::memory_order_relaxed)) return &g_walker_arena;
    if (tp == g_owner_tp[2].load(std::memory_order_relaxed)) return &g_decode_arena;
    if (tp == g_owner_tp[1].load(std::memory_order_relaxed)) return &g_gl_arena;
    return nullptr;
}

void OomHandler() {
    void* reserve = __atomic_exchange_n(&g_oom_reserve, nullptr, __ATOMIC_ACQ_REL);
    if (reserve != nullptr) {
        __real_free(reserve);
#if defined(__vita__)
        sceClibPrintf("rend_arena: OOM - released 512 KiB emergency reserve\n");
#endif
        plat::logf("rend_arena: OOM - released 512 KiB emergency reserve");
        plat::log_flush();
        return;
    }
#if defined(__vita__)
    sceClibPrintf("rend_arena: OOM fatal - emergency reserve exhausted, aborting\n");
#endif
    plat::logf("rend_arena: OOM fatal - emergency reserve exhausted, aborting");
    plat::log_flush();
    std::set_new_handler(nullptr);
    std::abort();
}

void install_oom_handler() noexcept {
    if (g_oom_installed.exchange(1, std::memory_order_acq_rel) != 0) return;
    void* res = __real_malloc(kOomReserveBytes);
    __atomic_store_n(&g_oom_reserve, res, __ATOMIC_RELEASE);
    std::set_new_handler(OomHandler);
}

}  // namespace

extern "C" {

int infected_rend_arena_init3(size_t walker_bytes, size_t decode_bytes, size_t gl_bytes) {
    install_oom_handler();

    if (g_init_done.exchange(1, std::memory_order_acq_rel) != 0) {
        return __atomic_load_n(&g_slab_base, __ATOMIC_ACQUIRE) != 0u ? 1 : 0;
    }

    const size_t w_bytes = (walker_bytes >= kMinArenaBytes) ? ((walker_bytes + 7u) & ~size_t(7u)) : 0u;
    const size_t d_bytes = (decode_bytes >= kMinArenaBytes) ? ((decode_bytes + 7u) & ~size_t(7u)) : 0u;
    const size_t g_bytes = (gl_bytes >= kMinArenaBytes) ? ((gl_bytes + 7u) & ~size_t(7u)) : 0u;
    const size_t total_bytes = w_bytes + d_bytes + g_bytes;
    if (total_bytes == 0u) return 0;

    // Carve the contiguous slab from newlib's heap so every arena pointer automatically falls
    // inside vitaGL's VGL_MEM_EXTERNAL address range and sceGxmMapMemory() mapping.
    uint8_t* slab_ptr = static_cast<uint8_t*>(__real_malloc(total_bytes));
    if (slab_ptr == nullptr) {
        plat::logf("rend_arena: __real_malloc(%u KiB) failed; arena disabled",
                   static_cast<unsigned>(total_bytes >> 10));
        return 0;
    }
    const size_t slab_span = total_bytes;

    uint8_t* cur = slab_ptr;
    if (w_bytes > 0u) {
        g_walker_arena.bind(cur, w_bytes, 0);
        cur += w_bytes;
    }
    if (g_bytes > 0u) {
        g_gl_arena.bind(cur, g_bytes, 1);
        cur += g_bytes;
    }
    if (d_bytes > 0u) {
        g_decode_arena.bind(cur, d_bytes, 2);
        cur += d_bytes;
    }

    __atomic_store_n(&g_slab_base, reinterpret_cast<uintptr_t>(slab_ptr), __ATOMIC_RELEASE);
    __atomic_store_n(&g_slab_size, static_cast<uintptr_t>(slab_span), __ATOMIC_RELEASE);
    g_enabled.store(1, std::memory_order_release);

    plat::logf("rend_arena: contiguous %u KiB slab at 0x%08x (newlib heap / VGL_MEM_EXTERNAL)",
               static_cast<unsigned>(slab_span >> 10),
               static_cast<unsigned>(reinterpret_cast<uintptr_t>(slab_ptr)));
    return 1;
}

int infected_rend_arena_init(size_t walker_bytes, size_t gl_bytes) {
    return infected_rend_arena_init3(walker_bytes, 0u, gl_bytes);
}

void infected_rend_arena_set_enabled(int enabled) {
    g_enabled.store(enabled ? 1 : 0, std::memory_order_release);
}

void infected_rend_arena_register_walker(void) {
    const uintptr_t tp = read_tpidruro();
    if (tp && g_walker_arena.base) g_owner_tp[0].store(tp, std::memory_order_release);
}

void infected_rend_arena_unregister_walker(void) {
    g_owner_tp[0].store(0, std::memory_order_release);
}

void infected_rend_arena_register_decode(void) {
    const uintptr_t tp = read_tpidruro();
    if (tp && g_decode_arena.base) g_owner_tp[2].store(tp, std::memory_order_release);
}

void infected_rend_arena_unregister_decode(void) {
    g_owner_tp[2].store(0, std::memory_order_release);
}

void infected_rend_arena_register_gl(void) {
    const uintptr_t tp = read_tpidruro();
    if (tp && g_gl_arena.base) g_owner_tp[1].store(tp, std::memory_order_release);
}

void infected_rend_arena_unregister_gl(void) {
    g_owner_tp[1].store(0, std::memory_order_release);
}

void infected_rend_arena_bypass_push(void) {
    if (SlabArena* a = current_owner_arena()) {
        ++a->bypass_depth;
    }
}

void infected_rend_arena_bypass_pop(void) {
    if (SlabArena* a = current_owner_arena()) {
        if (a->bypass_depth > 0) --a->bypass_depth;
    }
}

void infected_rend_arena_stats(struct InfectedArenaStats* out) {
    if (!out) return;
    out->walker_allocs = g_walker_arena.allocs;
    out->walker_fallbacks = g_walker_arena.fallbacks.load(std::memory_order_relaxed);
    out->walker_remote_frees = g_walker_arena.remote_frees.load(std::memory_order_relaxed);
    out->walker_peak_bytes = g_walker_arena.peak_bytes;
    out->decode_allocs = g_decode_arena.allocs;
    out->decode_fallbacks = g_decode_arena.fallbacks.load(std::memory_order_relaxed);
    out->decode_remote_frees = g_decode_arena.remote_frees.load(std::memory_order_relaxed);
    out->decode_peak_bytes = g_decode_arena.peak_bytes;
    out->gl_allocs = g_gl_arena.allocs;
    out->gl_fallbacks = g_gl_arena.fallbacks.load(std::memory_order_relaxed);
    out->gl_remote_frees = g_gl_arena.remote_frees.load(std::memory_order_relaxed);
    out->gl_peak_bytes = g_gl_arena.peak_bytes;
    out->enabled = g_enabled.load(std::memory_order_relaxed);
}

void* __wrap_malloc(size_t size) {
    if (SlabArena* a = current_owner_arena()) {
        if (void* p = a->alloc(size)) return p;
    }
    return __real_malloc(size);
}

void __wrap_free(void* ptr) {
    if (!ptr) return;
    if (is_arena_ptr(ptr)) {
        const uintptr_t base = __atomic_load_n(&g_slab_base, __ATOMIC_RELAXED);
        if (reinterpret_cast<uintptr_t>(ptr) < base + sizeof(Hdr)) return;
        auto* h = reinterpret_cast<Hdr*>(static_cast<uint8_t*>(ptr) - sizeof(Hdr));
        uint16_t expected = kMagic;
        if (!__atomic_compare_exchange_n(&h->magic, &expected, kFreed, false,
                                         __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
            return;
        }
        const uint8_t owner = h->owner;
        const uint8_t cls = h->cls;
        if (owner >= kNumOwners || cls >= kClasses) return;
        SlabArena& a = g_arenas[owner];
        const uintptr_t tp = read_tpidruro();
        a.free_block(ptr, cls, tp != 0u && tp == g_owner_tp[owner].load(std::memory_order_relaxed));
        return;
    }
    __real_free(ptr);
}

void __wrap__free_r(struct _reent* r, void* ptr) {
    if (ptr != nullptr && is_arena_ptr(ptr)) {
        __wrap_free(ptr);
        return;
    }
    __real__free_r(r, ptr);
}

void* __wrap_calloc(size_t nmemb, size_t size) {
    size_t total = 0u;
    if (__builtin_mul_overflow(nmemb, size, &total)) return nullptr;
    if (SlabArena* a = current_owner_arena()) {
        if (void* p = a->alloc(total)) {
            if (total) std::memset(p, 0, total);
            return p;
        }
    }
    return __real_calloc(nmemb, size);
}

void* __wrap_realloc(void* ptr, size_t size) {
    if (!ptr) return __wrap_malloc(size);
    if (size == 0u) {
        __wrap_free(ptr);
        return nullptr;
    }
    if (is_arena_ptr(ptr)) {
        const uintptr_t base = __atomic_load_n(&g_slab_base, __ATOMIC_RELAXED);
        if (reinterpret_cast<uintptr_t>(ptr) < base + sizeof(Hdr)) return nullptr;
        const auto* h = reinterpret_cast<const Hdr*>(static_cast<const uint8_t*>(ptr) - sizeof(Hdr));
        if (__atomic_load_n(&h->magic, __ATOMIC_ACQUIRE) != kMagic ||
            h->owner >= kNumOwners || h->cls >= kClasses) {
            return nullptr;
        }
        const size_t old_sz = kSize[h->cls];
        if (size <= old_sz) return ptr;
        void* q = __wrap_malloc(size);
        if (!q) return nullptr;
        std::memcpy(q, ptr, old_sz);
        __wrap_free(ptr);
        return q;
    }
    return __real_realloc(ptr, size);
}

void* __wrap__realloc_r(struct _reent* r, void* ptr, size_t size) {
    if (ptr != nullptr && is_arena_ptr(ptr)) {
        return __wrap_realloc(ptr, size);
    }
    return __real__realloc_r(r, ptr, size);
}

size_t __wrap_malloc_usable_size(void* ptr) {
    if (!ptr) return 0u;
    if (is_arena_ptr(ptr)) {
        const uintptr_t base = __atomic_load_n(&g_slab_base, __ATOMIC_RELAXED);
        if (reinterpret_cast<uintptr_t>(ptr) < base + sizeof(Hdr)) return 0u;
        const auto* h = reinterpret_cast<const Hdr*>(static_cast<const uint8_t*>(ptr) - sizeof(Hdr));
        if (__atomic_load_n(&h->magic, __ATOMIC_ACQUIRE) != kMagic || h->cls >= kClasses) {
            return 0u;
        }
        return kSize[h->cls];
    }
    return __real_malloc_usable_size(ptr);
}

int __wrap_setvbuf(FILE* stream, char* buf, int mode, size_t size) {
    SlabArena* a = current_owner_arena();
    if (a) ++a->bypass_depth;
    const int rc = __real_setvbuf(stream, buf, mode, size);
    if (a) --a->bypass_depth;
    return rc;
}

}  // extern "C"

#if defined(__cpp_aligned_new)
namespace {

inline void* aligned_alloc_arena(std::size_t n, std::size_t alignment) noexcept {
    if (alignment == 0u || (alignment & (alignment - 1u)) != 0u) return nullptr;
    if (n == 0u) n = 1u;
    if (alignment < sizeof(void*)) alignment = sizeof(void*);
    if (alignment - 1u > SIZE_MAX - sizeof(void*) ||
        n > SIZE_MAX - sizeof(void*) - (alignment - 1u)) {
        return nullptr;
    }
    std::size_t space = n + (alignment - 1u);
    void* raw = __wrap_malloc(space + sizeof(void*));
    if (!raw) return nullptr;
    void* p = static_cast<uint8_t*>(raw) + sizeof(void*);
    if (!std::align(alignment, n, p, space)) {
        __wrap_free(raw);
        return nullptr;
    }
    std::memcpy(static_cast<uint8_t*>(p) - sizeof(void*), &raw, sizeof(raw));
    return p;
}

inline void aligned_free_arena(void* p) noexcept {
    if (!p) return;
    void* raw = nullptr;
    std::memcpy(&raw, static_cast<const uint8_t*>(p) - sizeof(raw), sizeof(raw));
    __wrap_free(raw);
}

}  // namespace

void* operator new(std::size_t n, std::align_val_t a) {
    for (;;) {
        if (void* p = aligned_alloc_arena(n, static_cast<std::size_t>(a))) return p;
        std::new_handler h = std::get_new_handler();
        if (!h) {
#if __cpp_exceptions
            throw std::bad_alloc();
#else
            std::abort();
#endif
        }
        h();
    }
}

void* operator new[](std::size_t n, std::align_val_t a) {
    return ::operator new(n, a);
}

void* operator new(std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
    return aligned_alloc_arena(n, static_cast<std::size_t>(a));
}

void* operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept {
    return aligned_alloc_arena(n, static_cast<std::size_t>(a));
}

void operator delete(void* p, std::align_val_t) noexcept {
    aligned_free_arena(p);
}

void operator delete[](void* p, std::align_val_t a) noexcept {
    ::operator delete(p, a);
}

void operator delete(void* p, std::size_t, std::align_val_t a) noexcept {
    ::operator delete(p, a);
}

void operator delete[](void* p, std::size_t, std::align_val_t a) noexcept {
    ::operator delete(p, a);
}

void operator delete(void* p, std::align_val_t a, const std::nothrow_t&) noexcept {
    ::operator delete(p, a);
}

void operator delete[](void* p, std::align_val_t a, const std::nothrow_t&) noexcept {
    ::operator delete(p, a);
}
#endif  // __cpp_aligned_new
