#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Lock-free 3-owner small-object segregated slab arenas for Core 2 (ge-walker), Core 3 (ge-decode), and Core 1 (GL).
// Eliminates contention on VitaSDK newlib's global non-PI malloc LW-mutex against Core 3 background workers.
struct InfectedArenaStats {
    uint32_t walker_allocs;
    uint32_t walker_fallbacks;
    uint32_t walker_remote_frees;
    uint32_t walker_peak_bytes;
    uint32_t decode_allocs;
    uint32_t decode_fallbacks;
    uint32_t decode_remote_frees;
    uint32_t decode_peak_bytes;
    uint32_t gl_allocs;
    uint32_t gl_fallbacks;
    uint32_t gl_remote_frees;
    uint32_t gl_peak_bytes;
    int enabled;
};

int infected_rend_arena_init(size_t walker_bytes, size_t gl_bytes);
int infected_rend_arena_init3(size_t walker_bytes, size_t decode_bytes, size_t gl_bytes);
void infected_rend_arena_set_enabled(int enabled);
void infected_rend_arena_register_walker(void);
void infected_rend_arena_unregister_walker(void);
void infected_rend_arena_register_decode(void);
void infected_rend_arena_unregister_decode(void);
void infected_rend_arena_register_gl(void);
void infected_rend_arena_unregister_gl(void);
void infected_rend_arena_bypass_push(void);
void infected_rend_arena_bypass_pop(void);
void infected_rend_arena_stats(struct InfectedArenaStats* out);

#ifdef __cplusplus
}
#endif
