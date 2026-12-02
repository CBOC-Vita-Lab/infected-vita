// vita_rend_arena.cpp: Lock-free 3-owner segregated slab allocator for Core 2 (ge-walker), Core 3 (ge-decode), and Core 1 (GL).
//
// VitaSDK newlib's malloc uses one process-wide SceKernelLwMutex without priority inheritance: lower-priority
// Core 3 helpers (iso-readahead, hdtex, vitaGL GC) inside malloc stall high-priority Core 2 / Core 1 frames.
// Each hot owner gets a pre-allocated segregated slab (16 B .. 256 KiB, 28 classes, 8 B header) matched via a
// single-cycle ARM TPIDRURO compare. Cross-thread frees push onto a lock-free MPSC intrusive stack drained on
// the owner's next allocation. Larger blocks and full arenas fall back to __real_malloc.
//
// Safety: __wrap_setvbuf temporarily bypasses the arena when buf == NULL because newlib's fclose() frees
// internal FILE buffers through unwrapped _free_r().
#if defined(__vita__)

#include "vita_rend_arena.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

extern "C" {
void* __real_malloc(size_t size);
void __real_free(void* ptr);
void* __real_realloc(void* ptr, size_t size);
void* __real_calloc(size_t nmemb, size_t size);
int __real_setvbuf(FILE* stream, char* buf, int mode, size_t size);
}

namespace {

constexpr uint16_t kMagic = 0xA7E4u;
constexpr int kClasses = 28;
constexpr uint32_t kSize[kClasses] = {
    16, 32, 48, 64, 96, 128, 192, 256, 384, 512, 768, 1024,
    1536, 2048, 3072, 4096, 6144, 8192, 12288, 16384, 24576, 32768, 49152, 65536, 98304, 131072, 196608, 262144
};

struct Hdr {
    uint16_t magic;
    uint8_t cls;
    uint8_t owner;
    uint32_t pad;
};
static_assert(sizeof(Hdr) == 8u, "Hdr must keep 8-byte payload alignment");

struct Node {
    Node* next;
};

struct SlabArena {
    uint8_t* base = nullptr;
    uint8_t* top = nullptr;
    uint8_t* end = nullptr;
    Node* free_list[kClasses] = {};
    std::atomic<Node*> remote{nullptr};
    std::atomic<uintptr_t> owner_tp{0};
    int bypass_depth = 0;
    uint32_t allocs = 0;
    std::atomic<uint32_t> fallbacks{0};
    std::atomic<uint32_t> remote_frees{0};
    uint32_t live_bytes = 0;
    uint32_t peak_bytes = 0;
    uint8_t id = 0;

    bool init(size_t bytes, uint8_t arena_id) {
        if (base) return true;
        if (bytes < 256u * 1024u) return false;
        auto* p = static_cast<uint8_t*>(__real_malloc(bytes));
        if (!p) return false;
        id = arena_id;
        base = p;
        top = p;
        end = p + bytes;
        return true;
    }

    inline bool owns(const void* p) const noexcept {
        return base != nullptr &&
               reinterpret_cast<uintptr_t>(p) >= reinterpret_cast<uintptr_t>(base) &&
               reinterpret_cast<uintptr_t>(p) < reinterpret_cast<uintptr_t>(end);
    }

    static inline int cls_for(size_t n) noexcept {
        if (n <= 64u) {
            if (n <= 16u) return 0;
            if (n <= 32u) return 1;
            if (n <= 48u) return 2;
            return 3;
        }
        for (int c = 4; c < kClasses; ++c) {
            if (n <= kSize[c]) return c;
        }
        return -1;
    }

    inline void drain_remote() noexcept {
        Node* n = remote.exchange(nullptr, std::memory_order_acquire);
        while (n) {
            Node* nx = n->next;
            auto* h = reinterpret_cast<Hdr*>(reinterpret_cast<uint8_t*>(n) - sizeof(Hdr));
            n->next = free_list[h->cls];
            free_list[h->cls] = n;
            live_bytes -= kSize[h->cls];
            n = nx;
        }
    }

    inline void* alloc(size_t n) noexcept {
        if (!base || bypass_depth > 0) return nullptr;
        const int c = cls_for(n ? n : 1u);
        if (c < 0) return nullptr;
        if (remote.load(std::memory_order_relaxed) != nullptr) drain_remote();
        void* p = nullptr;
        if (Node* f = free_list[c]) {
            free_list[c] = f->next;
            p = f;
        } else {
            const size_t need = sizeof(Hdr) + kSize[c];
            if (static_cast<size_t>(end - top) < need) {
                // Split a moderately larger free block (<= 4x) before falling back to newlib malloc,
                // avoiding shredding 32..128 KiB vertex/index slabs into tiny fragments.
                int d = c + 1;
                while (d < kClasses && kSize[d] <= kSize[c] * 4u && free_list[d] == nullptr) ++d;
                if (d >= kClasses || kSize[d] > kSize[c] * 4u) {
                    fallbacks.fetch_add(1u, std::memory_order_relaxed);
                    return nullptr;
                }
                Node* big = free_list[d];
                free_list[d] = big->next;
                uint8_t* q = reinterpret_cast<uint8_t*>(big) - sizeof(Hdr);
                uint8_t* qend = q + sizeof(Hdr) + kSize[d];
                auto* h0 = reinterpret_cast<Hdr*>(q);
                h0->magic = kMagic;
                h0->cls = static_cast<uint8_t>(c);
                h0->owner = id;
                h0->pad = 0;
                p = h0 + 1;
                q += need;
                while (static_cast<size_t>(qend - q) >= need) {
                    auto* h = reinterpret_cast<Hdr*>(q);
                    h->magic = kMagic;
                    h->cls = static_cast<uint8_t>(c);
                    h->owner = id;
                    h->pad = 0;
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
            h->magic = kMagic;
            h->cls = static_cast<uint8_t>(c);
            h->owner = id;
            h->pad = 0;
            p = h + 1;
        }
        ++allocs;
        live_bytes += kSize[c];
        if (live_bytes > peak_bytes) peak_bytes = live_bytes;
        return p;
    }

    inline void free_block(void* p, bool is_owner) noexcept {
        auto* h = reinterpret_cast<Hdr*>(static_cast<uint8_t*>(p) - sizeof(Hdr));
        auto* n = static_cast<Node*>(p);
        if (is_owner) {
            n->next = free_list[h->cls];
            free_list[h->cls] = n;
            live_bytes -= kSize[h->cls];
            return;
        }
        remote_frees.fetch_add(1u, std::memory_order_relaxed);
        Node* head = remote.load(std::memory_order_relaxed);
        do {
            n->next = head;
        } while (!remote.compare_exchange_weak(head, n, std::memory_order_release, std::memory_order_relaxed));
    }

    static inline size_t block_size(const void* p) noexcept {
        const auto* h = reinterpret_cast<const Hdr*>(static_cast<const uint8_t*>(p) - sizeof(Hdr));
        return kSize[h->cls];
    }
};

SlabArena g_walker_arena;
SlabArena g_decode_arena;
SlabArena g_gl_arena;
std::atomic<int> g_enabled{0};

inline uintptr_t read_tpidruro() noexcept {
    uintptr_t tp = 0;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(tp));
    return tp;
}

inline SlabArena* current_owner_arena() noexcept {
    if (__builtin_expect(g_enabled.load(std::memory_order_relaxed) == 0, 0)) return nullptr;
    const uintptr_t tp = read_tpidruro();
    if (tp == 0u) return nullptr;
    if (tp == g_walker_arena.owner_tp.load(std::memory_order_relaxed)) return &g_walker_arena;
    if (tp == g_decode_arena.owner_tp.load(std::memory_order_relaxed)) return &g_decode_arena;
    if (tp == g_gl_arena.owner_tp.load(std::memory_order_relaxed)) return &g_gl_arena;
    return nullptr;
}

inline SlabArena* owning_arena_of(const void* p) noexcept {
    if (g_walker_arena.owns(p)) return &g_walker_arena;
    if (g_decode_arena.owns(p)) return &g_decode_arena;
    if (g_gl_arena.owns(p)) return &g_gl_arena;
    return nullptr;
}

}  // namespace

extern "C" {

int infected_rend_arena_init3(size_t walker_bytes, size_t decode_bytes, size_t gl_bytes) {
    const bool w_ok = g_walker_arena.init(walker_bytes, 0);
    const bool d_ok = g_decode_arena.init(decode_bytes, 2);
    const bool g_ok = g_gl_arena.init(gl_bytes, 1);
    if (w_ok || d_ok || g_ok) {
        g_enabled.store(1, std::memory_order_release);
        return 1;
    }
    return 0;
}

int infected_rend_arena_init(size_t walker_bytes, size_t gl_bytes) {
    return infected_rend_arena_init3(walker_bytes, 0u, gl_bytes);
}

void infected_rend_arena_set_enabled(int enabled) {
    g_enabled.store(enabled ? 1 : 0, std::memory_order_release);
}

void infected_rend_arena_register_walker(void) {
    const uintptr_t tp = read_tpidruro();
    if (tp && g_walker_arena.base) g_walker_arena.owner_tp.store(tp, std::memory_order_release);
}

void infected_rend_arena_unregister_walker(void) {
    g_walker_arena.owner_tp.store(0, std::memory_order_release);
}

void infected_rend_arena_register_decode(void) {
    const uintptr_t tp = read_tpidruro();
    if (tp && g_decode_arena.base) g_decode_arena.owner_tp.store(tp, std::memory_order_release);
}

void infected_rend_arena_unregister_decode(void) {
    g_decode_arena.owner_tp.store(0, std::memory_order_release);
}

void infected_rend_arena_register_gl(void) {
    const uintptr_t tp = read_tpidruro();
    if (tp && g_gl_arena.base) g_gl_arena.owner_tp.store(tp, std::memory_order_release);
}

void infected_rend_arena_unregister_gl(void) {
    g_gl_arena.owner_tp.store(0, std::memory_order_release);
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
    if (SlabArena* a = owning_arena_of(ptr)) {
        const uintptr_t tp = read_tpidruro();
        a->free_block(ptr, tp != 0u && tp == a->owner_tp.load(std::memory_order_relaxed));
        return;
    }
    __real_free(ptr);
}

void* __wrap_calloc(size_t nmemb, size_t size) {
    if (nmemb != 0u && size > (~size_t(0)) / nmemb) return nullptr;
    const size_t total = nmemb * size;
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
    if (SlabArena* a = owning_arena_of(ptr)) {
        const size_t old_sz = SlabArena::block_size(ptr);
        if (size <= old_sz) return ptr;
        void* q = __wrap_malloc(size);
        if (!q) return nullptr;
        std::memcpy(q, ptr, old_sz);
        const uintptr_t tp = read_tpidruro();
        a->free_block(ptr, tp != 0u && tp == a->owner_tp.load(std::memory_order_relaxed));
        return q;
    }
    return __real_realloc(ptr, size);
}

int __wrap_setvbuf(FILE* stream, char* buf, int mode, size_t size) {
    SlabArena* a = current_owner_arena();
    if (a) ++a->bypass_depth;
    const int rc = __real_setvbuf(stream, buf, mode, size);
    if (a) --a->bypass_depth;
    return rc;
}

}  // extern "C"

#endif  // __vita__
