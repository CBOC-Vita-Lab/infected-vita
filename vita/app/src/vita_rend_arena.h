#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Lock-free 2-owner small-object segregated slab arenas for Core 2 (ge-walker) and Core 1 (GL thread).
// Eliminates contention on VitaSDK newlib's global non-PI malloc LW-mutex against Core 3 background workers.
struct InfectedArenaStats {
    uint32_t walker_allocs;
    uint32_t walker_fallbacks;
    uint32_t walker_remote_frees;
    uint32_t walker_peak_bytes;
    uint32_t gl_allocs;
    uint32_t gl_fallbacks;
    uint32_t gl_remote_frees;
    uint32_t gl_peak_bytes;
    int enabled;
};

int infected_rend_arena_init(size_t walker_bytes, size_t gl_bytes);
void infected_rend_arena_set_enabled(int enabled);
void infected_rend_arena_register_walker(void);
void infected_rend_arena_unregister_walker(void);
void infected_rend_arena_register_gl(void);
void infected_rend_arena_unregister_gl(void);
void infected_rend_arena_stats(struct InfectedArenaStats* out);

#ifdef __cplusplus
}
#endif
