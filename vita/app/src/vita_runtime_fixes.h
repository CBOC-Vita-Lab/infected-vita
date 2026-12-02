#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// Enables ARM Cortex-A9 VFP Flush-to-Zero (FZ, bit 24) + Default-NaN (DN, bit 25) on the calling thread.
// Eliminates 4-10x scalar VFP subnormal stalls; matches PSP VFPU flush-to-zero semantics.
void infected_vfp_enable_ftz(void);
void infected_vfp_set_ftz_enabled(int enabled);
int infected_vfp_ftz_enabled(void);
void infected_pthread_set_helper_mask(int cpu_mask);

#ifdef __cplusplus
}
#endif
