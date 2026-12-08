// vita_fasttls.c: Direct ARM TPIDRURO fast TLS lookup for PS Vita.
//
// Replaces VitaSDK's slow call chain (__getreent / pte_osTlsGetValue / __emutls_get_address -> sceKernelGetTLSAddr(0x89))
// with a direct TPIDRURO + measured-offset read and inline pthread-key / libgcc-emutls fast paths.
//
// Safety contract (retail PS Vita AND Vita3K):
//   * Every wrapper forwards to __real_* until infected_fast_tls_init() passes live checks on BOTH the main thread
//     and a freshly spawned probe thread:
//       - TPIDRURO != 0 and sceKernelGetTLSAddr(0x89) is 4-byte aligned within +-64 KiB of TPIDRURO
//       - 10 TLS slots agree on TPIDRURO + offset + 4 * (k - 0x89)
//       - *(slot 0x89) == __real___getreent()
//       - reent-8 singly linked list walk matches pthread_getspecific() for set/unset/cleared keys on both threads
//       - GCC 15 libgcc emutls OS key is learned live (accepting ASLR keys with bit 31 set: key != 0 && key != 0xffffffff)
//         and verified on both first-touch allocation and fast-path lookup
//   * Atomic single-word gates: infected_fast_tls_word (= offset | 1) and g_emu_gate (= emu_key; 0 = off).
//   * Kill switch: INFECTED_FAST_TLS=0 or config.txt fast_tls=0; verify mode: INFECTED_FAST_TLS_VERIFY=1.
#if defined(__vita__)

#include "vita_fasttls.h"

#include <pthread.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/reent.h>

#include <psp2/kernel/clib.h>
#include <psp2/kernel/threadmgr.h>

extern struct _reent* __real___getreent(void);
extern void* __real_pte_osTlsGetValue(unsigned int key);
extern void* __real___emutls_get_address(void* obj);

#define INF_FAST_TLS_REENT_SLOT 0x89u
#define INF_FAST_TLS_HEAD_OFFSET (2u * sizeof(void*))

struct inf_tls_node {
    struct inf_tls_node* next;
    uint32_t key;
    void* value;
};

// Single word per decision: 0 = wraps forward; else ((uintptr_t)offset | 1u) (offset is 4-byte aligned).
volatile uintptr_t infected_fast_tls_word = 0;

static uintptr_t g_saved_word = 0;
static uint32_t g_emu_key = 0;
static uint8_t g_emu_ready = 0;
// The emutls gate as ONE word: the libgcc emutls OS key while the fast path is on, 0 while it is off (a key is never 0, see init).
// __wrap___emutls_get_address reads only this (relaxed): the key travels in the word that says "ready", so no ordering between two
// variables is needed and the acquire load of g_emu_ready, a `dmb ish` (33 ns measured on the console) on EVERY thread_local access,
// goes. g_emu_ready / g_emu_key stay as the bookkeeping the status functions report.
static volatile uint32_t g_emu_gate = 0;
static uint8_t g_saved_emu_ready = 0;
static volatile int g_status = 0;
static volatile int g_emu_on = 0;
static volatile int g_verify = 0;
static const char* g_reason = "";
static intptr_t g_seen_offset = 0;
static int g_init_done = 0;

static unsigned long g_n_getreent = 0;
static unsigned long g_n_pte = 0;
static unsigned long g_n_emutls = 0;
static unsigned long g_n_mismatch = 0;

static volatile uintptr_t g_learn_tp = 0;
static volatile unsigned g_learn_n = 0;
static volatile uint32_t g_learn_key = 0;

static inline uintptr_t read_tpidruro(void) {
    uintptr_t tp = 0;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(tp));
    return tp;
}

static inline struct _reent* fast_reent_from(uintptr_t fast_word) {
    const uintptr_t addr = read_tpidruro() + (fast_word & ~(uintptr_t)1u);
    return *(struct _reent* const*)addr;
}

static inline void* fast_tls_walk(const void* reent, uint32_t key) {
    const struct inf_tls_node* n =
        *(struct inf_tls_node* const*)((const char*)reent - INF_FAST_TLS_HEAD_OFFSET);
    for (; n != NULL; n = n->next) {
        if (n->key == key) return n->value;
    }
    return NULL;
}

static int fast_tls_key_of_value(const void* reent, const void* value, uint32_t* key_out) {
    const struct inf_tls_node* n =
        *(struct inf_tls_node* const*)((const char*)reent - INF_FAST_TLS_HEAD_OFFSET);
    int found = 0;
    int guard = 0;
    for (; n != NULL && guard < 4096; n = n->next, ++guard) {
        if (n->value == value) {
            if (found++ == 0) *key_out = n->key;
        }
    }
    return found == 1 && n == NULL;
}

// libgcc emutls fast path: obj->loc.offset sits at word index 2; arr[0] is count, arr[offset] is slot pointer.
static inline void* fast_emutls_peek(void* arrv, size_t offset) {
    if (offset == 0 || arrv == NULL) return NULL;
    void* const* arr = (void* const*)arrv;
    if ((size_t)arr[0] < offset) return NULL;
    return arr[offset];
}

static void note_mismatch(const char* what, const void* fast_val, const void* real_val) {
    if (g_n_mismatch == 0) {
        sceClibPrintf("[fasttls] MISMATCH in %s: fast=%p real=%p\n", what, fast_val, real_val);
    }
    ++g_n_mismatch;
}

struct _reent* __wrap___getreent(void) {
    const uintptr_t f = __atomic_load_n(&infected_fast_tls_word, __ATOMIC_RELAXED);
    if (__builtin_expect(f != 0, 1)) {
        struct _reent* r = fast_reent_from(f);
        if (__builtin_expect(r != NULL, 1)) {
            if (__builtin_expect(g_verify != 0, 0)) {
                ++g_n_getreent;
                struct _reent* real = __real___getreent();
                if (real != r) note_mismatch("__getreent", r, real);
            }
            return r;
        }
    }
    return __real___getreent();
}

void* __wrap_pte_osTlsGetValue(unsigned int key) {
    if (__builtin_expect(g_learn_tp != 0, 0) && g_learn_tp == read_tpidruro()) {
        ++g_learn_n;
        g_learn_key = key;
    }
    const uintptr_t f = __atomic_load_n(&infected_fast_tls_word, __ATOMIC_RELAXED);
    if (__builtin_expect(f != 0, 1)) {
        struct _reent* r = fast_reent_from(f);
        if (__builtin_expect(r != NULL, 1)) {
            void* v = fast_tls_walk(r, key);
            if (__builtin_expect(g_verify != 0, 0)) {
                ++g_n_pte;
                void* real = __real_pte_osTlsGetValue(key);
                if (real != v) note_mismatch("pte_osTlsGetValue", v, real);
            }
            return v;
        }
    }
    return __real_pte_osTlsGetValue(key);
}

void* __wrap___emutls_get_address(void* obj) {
    const uint32_t ek = __atomic_load_n(&g_emu_gate, __ATOMIC_RELAXED);
    const uintptr_t f = __atomic_load_n(&infected_fast_tls_word, __ATOMIC_RELAXED);
    if (__builtin_expect(ek != 0u && f != 0, 1)) {
        struct _reent* r = fast_reent_from(f);
        if (__builtin_expect(r != NULL, 1)) {
            const size_t offset = ((const size_t*)obj)[2];
            void* p = fast_emutls_peek(fast_tls_walk(r, ek), offset);
            if (__builtin_expect(p != NULL, 1)) {
                if (__builtin_expect(g_verify != 0, 0)) {
                    ++g_n_emutls;
                    void* real = __real___emutls_get_address(obj);
                    if (real != p) note_mismatch("__emutls_get_address", p, real);
                }
                return p;
            }
        }
    }
    return __real___emutls_get_address(obj);
}

#if defined(__GNUC__) && !defined(__clang__) && __GNUC__ >= 8
#define INF_TLS_NOIPA __attribute__((noinline, noipa))
#else
#define INF_TLS_NOIPA __attribute__((noinline))
#endif
static __thread int t_probe_a = 0;
static __thread int t_probe_b = 0;
static __thread int t_probe_c = 0;
static INF_TLS_NOIPA int* probe_a(void) { __asm__ volatile("" ::: "memory"); return &t_probe_a; }
static INF_TLS_NOIPA int* probe_b(void) { __asm__ volatile("" ::: "memory"); return &t_probe_b; }
static INF_TLS_NOIPA int* probe_c(void) { __asm__ volatile("" ::: "memory"); return &t_probe_c; }

static int check_thread_layout(intptr_t* off_out, const char** why) {
    const uintptr_t tp = read_tpidruro();
    if (tp == 0) { *why = "TPIDRURO is 0"; return 0; }
    void** slot = (void**)sceKernelGetTLSAddr(INF_FAST_TLS_REENT_SLOT);
    if (!slot) { *why = "sceKernelGetTLSAddr(0x89) returned NULL"; return 0; }
    const uintptr_t diff_u = (uintptr_t)slot - tp;
    intptr_t off = 0;
    if (diff_u <= 0x10000u) {
        off = (intptr_t)diff_u;
    } else if ((uintptr_t)(0u - diff_u) <= 0x10000u) {
        off = -(intptr_t)(0u - diff_u);
    } else {
        *why = "slot 0x89 offset out of expected range";
        return 0;
    }
    if ((diff_u & 3u) != 0u) {
        *why = "slot 0x89 offset not 4-byte aligned";
        return 0;
    }
    static const int keys[] = {0, 1, 0x10, 0x20, 0x7f, 0x80, 0x88, 0x8a, 0x8b, 0xff};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        const uintptr_t ak = (uintptr_t)sceKernelGetTLSAddr(keys[i]);
        const int delta_slots = keys[i] - (int)INF_FAST_TLS_REENT_SLOT;
        const uintptr_t delta_bytes = delta_slots >= 0
                                          ? (uintptr_t)(delta_slots * 4)
                                          : (uintptr_t)0u - (uintptr_t)((-delta_slots) * 4);
        const uintptr_t expect = tp + diff_u + delta_bytes;
        if (ak == 0 || ak != expect) {
            *why = "TLS slots are not linear at TPIDRURO + off + 4*key";
            return 0;
        }
    }
    struct _reent* real = __real___getreent();
    if (!real || *slot != (void*)real) {
        *why = "slot 0x89 does not hold __getreent()";
        return 0;
    }
    *off_out = off;
    return 1;
}

struct fast_tls_probe {
    pthread_key_t key;
    uint32_t oskey;
    intptr_t expect_off;
    int ok;
    const char* why;
};

static void* fast_tls_probe_thread(void* arg) {
    struct fast_tls_probe* p = (struct fast_tls_probe*)arg;
    static int mark;
    intptr_t off = 0;
    if (!check_thread_layout(&off, &p->why)) return NULL;
    if (off != p->expect_off) {
        p->why = "second thread has a different TPIDRURO slot offset";
        return NULL;
    }
    struct _reent* r = *(struct _reent* const*)(read_tpidruro() + (uintptr_t)off);
    if (pthread_getspecific(p->key) != NULL || fast_tls_walk(r, p->oskey) != NULL) {
        p->why = "second thread sees non-NULL before setspecific";
        return NULL;
    }
    if (pthread_setspecific(p->key, &mark) != 0) {
        p->why = "second thread pthread_setspecific failed";
        return NULL;
    }
    {
        void* lib = pthread_getspecific(p->key);
        void* os = __real_pte_osTlsGetValue(p->oskey);
        void* walk = fast_tls_walk(r, p->oskey);
        uint32_t k2 = 0;
        if (lib != (void*)&mark) { p->why = "second thread could not read key back"; return NULL; }
        if (os != lib) { p->why = "second thread OS key mismatch"; return NULL; }
        if (walk != lib) { p->why = "second thread key walk differs from library"; return NULL; }
        if (!fast_tls_key_of_value(r, &mark, &k2) || k2 != p->oskey) {
            p->why = "second thread stores key under different OS key";
            return NULL;
        }
    }
    if (pthread_setspecific(p->key, NULL) != 0 ||
        pthread_getspecific(p->key) != NULL ||
        fast_tls_walk(r, p->oskey) != NULL) {
        p->why = "second thread cleared key still reads non-NULL";
        return NULL;
    }
    p->ok = 1;
    return NULL;
}

int infected_fast_tls_status(void) { return g_status; }
const char* infected_fast_tls_reason(void) { return g_reason; }
int infected_fast_tls_delta(void) { return (int)g_seen_offset; }
int infected_fast_tls_emutls_on(void) { return g_emu_on; }

void infected_fast_tls_stats(unsigned long* getreent, unsigned long* pte,
                             unsigned long* emutls, unsigned long* mismatch) {
    if (getreent) *getreent = g_n_getreent;
    if (pte) *pte = g_n_pte;
    if (emutls) *emutls = g_n_emutls;
    if (mismatch) *mismatch = g_n_mismatch;
}

void infected_fast_tls_set_enabled(int enabled) {
    if (!enabled) {
        __atomic_store_n(&g_emu_gate, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_emu_ready, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&infected_fast_tls_word, 0, __ATOMIC_RELEASE);
        g_emu_on = 0;
        g_status = 2;
        g_reason = "config fast_tls=0";
        return;
    }
    if (!g_init_done) {
        infected_fast_tls_init();
        return;
    }
    if (g_saved_word != 0) {
        __atomic_store_n(&infected_fast_tls_word, g_saved_word, __ATOMIC_RELEASE);
        __atomic_store_n(&g_emu_ready, g_saved_emu_ready, __ATOMIC_RELEASE);
        __atomic_store_n(&g_emu_gate, g_saved_emu_ready ? g_emu_key : 0u, __ATOMIC_RELEASE);
        g_emu_on = g_saved_emu_ready ? 1 : 0;
        g_status = 1;
        g_reason = "";
    }
}

void infected_fast_tls_init(void) {
    if (g_init_done) return;
    g_init_done = 1;

    const char* env = getenv("INFECTED_FAST_TLS");
    if (env && env[0] == '0') {
        g_status = 2;
        g_reason = "INFECTED_FAST_TLS=0";
        return;
    }

    intptr_t off = 0;
    const char* why = "";
    if (!check_thread_layout(&off, &why)) {
        g_status = 3;
        g_reason = why;
        return;
    }
    g_seen_offset = off;

    struct _reent* real = __real___getreent();
    pthread_key_t key;
    if (pthread_key_create(&key, NULL) != 0) {
        g_status = 3;
        g_reason = "pthread_key_create failed";
        return;
    }

    static int probe_val;
    uint32_t oskey = 0;
    if (pthread_setspecific(key, &probe_val) != 0 ||
        !fast_tls_key_of_value(real, &probe_val, &oskey) ||
        __real_pte_osTlsGetValue(oskey) != (void*)&probe_val) {
        pthread_key_delete(key);
        g_status = 3;
        g_reason = "could not measure OS key for pthread_key_t";
        return;
    }

    const uintptr_t word = ((uintptr_t)off) | (uintptr_t)1u;

    __atomic_store_n(&infected_fast_tls_word, 0, __ATOMIC_RELEASE);
    void* a = pthread_getspecific(key);
    __atomic_store_n(&infected_fast_tls_word, word, __ATOMIC_RELEASE);
    void* b = pthread_getspecific(key);
    __atomic_store_n(&infected_fast_tls_word, 0, __ATOMIC_RELEASE);

    int main_ok = (a == (void*)&probe_val && b == a);
    if (main_ok) {
        pthread_setspecific(key, NULL);
        __atomic_store_n(&infected_fast_tls_word, word, __ATOMIC_RELEASE);
        main_ok = (pthread_getspecific(key) == NULL);
        __atomic_store_n(&infected_fast_tls_word, 0, __ATOMIC_RELEASE);
    }
    if (!main_ok) {
        pthread_key_delete(key);
        g_status = 3;
        g_reason = "main thread key walk differs from library";
        return;
    }

    struct fast_tls_probe tp_probe;
    memset(&tp_probe, 0, sizeof tp_probe);
    tp_probe.key = key;
    tp_probe.oskey = oskey;
    tp_probe.expect_off = off;
    tp_probe.why = "probe thread creation failed";
    pthread_t th;
    if (pthread_create(&th, NULL, fast_tls_probe_thread, &tp_probe) == 0) {
        pthread_join(th, NULL);
    }
    pthread_key_delete(key);
    if (!tp_probe.ok) {
        g_status = 3;
        g_reason = tp_probe.why;
        return;
    }

    // Discover & verify libgcc GCC 15 emutls OS key while wraps forward.
    int* const real_a = probe_a();
    int* const real_b = probe_b();
    *real_a = 11;
    *real_b = 22;
    g_learn_n = 0;
    g_learn_key = 0;
    g_learn_tp = read_tpidruro();
    int* const again_b = probe_b();
    g_learn_tp = 0;
    const unsigned seen = g_learn_n;
    const uint32_t emu_key = g_learn_key;

    g_saved_word = word;
    __atomic_store_n(&infected_fast_tls_word, word, __ATOMIC_RELEASE);

    int emu_ok = 0;
    // ASLR bit-31 safe check: accept any non-zero, non-sentinel OS key.
    if (seen == 1u && again_b == real_b && emu_key != 0u && emu_key != 0xffffffffu) {
        __atomic_store_n(&g_emu_key, emu_key, __ATOMIC_RELAXED);
        __atomic_store_n(&g_emu_ready, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&g_emu_gate, emu_key, __ATOMIC_RELEASE);
        int* const c1 = probe_c();
        *c1 = 33;
        int* const c2 = probe_c();
        if (probe_a() == real_a && probe_b() == real_b &&
            *probe_a() == 11 && *probe_b() == 22 &&
            c1 != NULL && c1 == c2 && c1 != real_a && c1 != real_b && *c2 == 33) {
            emu_ok = 1;
        } else {
            __atomic_store_n(&g_emu_gate, 0u, __ATOMIC_RELEASE);
            __atomic_store_n(&g_emu_ready, 0u, __ATOMIC_RELEASE);
        }
    }
    g_saved_emu_ready = (uint8_t)emu_ok;
    g_emu_on = emu_ok;
    g_status = 1;

    const char* ver = getenv("INFECTED_FAST_TLS_VERIFY");
    if (ver && ver[0] && ver[0] != '0') {
        g_verify = 1;
    }
}

__attribute__((constructor(102))) static void infected_fast_tls_ctor(void) {
    infected_fast_tls_init();
}

#endif  // __vita__
