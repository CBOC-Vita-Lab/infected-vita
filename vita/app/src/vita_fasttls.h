#pragma once
#ifdef __cplusplus
extern "C" {
#endif

// Direct ARM TPIDRURO fast TLS lookup for PS Vita (__getreent, pte_osTlsGetValue, __emutls_get_address).
// Verifies slot 0x89 linearity, reent-8 key walk, second-thread parity, and GCC 15 emutls OS key live before enabling.
void infected_fast_tls_init(void);
void infected_fast_tls_set_enabled(int enabled);
int infected_fast_tls_status(void);       // 0 uninit, 1 on, 2 off by config/env, 3 off (check failed)
int infected_fast_tls_emutls_on(void);
int infected_fast_tls_delta(void);
const char* infected_fast_tls_reason(void);
void infected_fast_tls_stats(unsigned long* getreent, unsigned long* pte,
                             unsigned long* emutls, unsigned long* mismatch);

#ifdef __cplusplus
}
#endif
