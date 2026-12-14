// Pure Thumb-2 integer __aeabi_mem{cpy,set,clr,move}* wrappers for ARM RTABI section 5.3.4 compliance.
//
// CRITICAL: ARM RTABI §5.3.4 requires __aeabi_memcpy*, __aeabi_memset*, __aeabi_memclr*, and
// __aeabi_memmove* to preserve ALL VFP/NEON registers (q0-q15 / d0-d31 / s0-s31) and FPSCR.
// Wrapping all 12 symbols here in pure integer Thumb-2 assembly ensures compiler-generated bulk
// copies, clears, fills, and moves never touch q0-q15 and never enter the NEON __wrap_mem* paths.
//
// Argument orders per ARM RTABI §5.3.4:
//   __aeabi_memcpy{,4,8}(void* dest, const void* src, size_t n)   -> r0=dest, r1=src, r2=n
//   __aeabi_memmove{,4,8}(void* dest, const void* src, size_t n)  -> r0=dest, r1=src, r2=n
//   __aeabi_memset{,4,8}(void* dest, size_t n, int c)             -> r0=dest, r1=n, r2=c  (SWAPPED vs C memset!)
//   __aeabi_memclr{,4,8}(void* dest, size_t n)                    -> r0=dest, r1=n
//
// Uncached guard: 1-MiB bitmap (g_infected_uncached_mb) covers [0x60000000, 0x80000000) CDRAM plus
// USER_RW_UNCACHE, PHYCONT_NC_RW, and DEVICE_RW blocks. On hit or >1 MiB span, use the pure integer
// aligned-word / byte loop below (never tail-call __real_mem* / sceClibMem*, which could touch VFP/NEON regs).
// NEVER use ldm/stm/ldrd/strd on unaligned pointers (ARMv7 DFSR 0x801 alignment fault).

    .syntax unified
    .thumb
    .arch armv7-a

    .section .text.__wrap___aeabi_memcpy, "ax", %progbits
    .balign 4
    .global __wrap___aeabi_memcpy
    .type __wrap___aeabi_memcpy, %function
    .thumb_func
__wrap___aeabi_memcpy:
    .global __wrap___aeabi_memcpy4
    .type __wrap___aeabi_memcpy4, %function
    .thumb_func
__wrap___aeabi_memcpy4:
    .global __wrap___aeabi_memcpy8
    .type __wrap___aeabi_memcpy8, %function
    .thumb_func
__wrap___aeabi_memcpy8:
    cmp     r2, #0
    beq     .Ldone
    cmp     r2, #15
    bls     .Ltiny_scalar

    // 1-MiB uncached bitmap check on dst (r0) and src (r1) covering CDRAM, USER_RW_UNCACHE,
    // PHYCONT_NC_RW, and DEVICE_RW (shared with vita_neon_memops.cpp).
    // Preserves ALL VFP/NEON registers (q0-q15).
    push    {r4}
    movw    r12, #:lower16:g_infected_uncached_mb
    movt    r12, #:upper16:g_infected_uncached_mb
    sub     r4, r2, #1
    add     r3, r0, r4
    eor     r3, r3, r0
    cmp     r3, #0x00100000
    bhs     .Lcdram_copy_pop4
    add     r3, r1, r4
    eor     r3, r3, r1
    cmp     r3, #0x00100000
    bhs     .Lcdram_copy_pop4
    lsrs    r3, r0, #25
    ldr     r3, [r12, r3, lsl #2]
    ubfx    r4, r0, #20, #5
    lsrs    r3, r3, r4
    tst     r3, #1
    bne     .Lcdram_copy_pop4
    lsrs    r3, r1, #25
    ldr     r3, [r12, r3, lsl #2]
    ubfx    r4, r1, #20, #5
    lsrs    r3, r3, r4
    tst     r3, #1
    bne     .Lcdram_copy_pop4
    pop     {r4}

    cmp     r2, #32
    blo     .Lsmall_check

    orr     r3, r0, r1
    ands    r3, r3, #3
    bne     .Lunaligned_16

    // Both dst and src are 4-byte aligned and n >= 32: 32-byte integer ldmia/stmia loop.
    push    {r4-r10, lr}
.Lloop32:
    pld     [r1, #64]
    pld     [r1, #128]
    ldmia   r1!, {r3-r10}
    stmia   r0!, {r3-r10}
    subs    r2, r2, #32
    cmp     r2, #32
    bhs     .Lloop32
    pop     {r4-r10, lr}
    b       .Lsmall_check

.Lunaligned_16:
    // Unaligned n >= 32 in normal cached RAM: ARMv7 (-munaligned-access) supports unaligned ldr/str (never ldm/stm).
.Lloop16_unaligned:
    ldr     r3, [r1, #0]
    ldr     r12, [r1, #4]
    str     r3, [r0, #0]
    str     r12, [r0, #4]
    ldr     r3, [r1, #8]
    ldr     r12, [r1, #12]
    str     r3, [r0, #8]
    str     r12, [r0, #12]
    adds    r1, r1, #16
    adds    r0, r0, #16
    subs    r2, r2, #16
    cmp     r2, #16
    bhs     .Lloop16_unaligned

.Lsmall_check:
    cmp     r2, #4
    blo     .Lbytes
.Lword_loop:
    ldr     r3, [r1], #4
    str     r3, [r0], #4
    subs    r2, r2, #4
    cmp     r2, #4
    bhs     .Lword_loop

.Lbytes:
    cmp     r2, #0
    beq     .Ldone
.Lbyte_loop:
    ldrb    r3, [r1], #1
    strb    r3, [r0], #1
    subs    r2, r2, #1
    bne     .Lbyte_loop

.Ldone:
    bx      lr

.Lcdram_copy_pop4:
    pop     {r4}
.Ltiny_scalar:
    // Strictly scalar byte/4-byte-aligned fast path (safe on both cached and uncached memory).
    orr     r3, r0, r1
    tst     r3, #3
    beq     .Lsmall_check
.Lcdram_copy:
    // Pure Thumb-2 integer copy for uncached memory (ZERO VFP/NEON regs touched).
    // Only use 32-bit ldr/str when dst and src share alignment mod 4; otherwise copy bytes.
    eor     r3, r0, r1
    tst     r3, #3
    bne     .Lbyte_loop
.Lcdram_head:
    tst     r0, #3
    beq     .Lsmall_check
    ldrb    r3, [r1], #1
    strb    r3, [r0], #1
    subs    r2, r2, #1
    beq     .Ldone
    b       .Lcdram_head

    .size __wrap___aeabi_memcpy, . - __wrap___aeabi_memcpy
    .size __wrap___aeabi_memcpy4, . - __wrap___aeabi_memcpy4
    .size __wrap___aeabi_memcpy8, . - __wrap___aeabi_memcpy8

    .section .text.__wrap___aeabi_memset, "ax", %progbits
    .balign 4
    .global __wrap___aeabi_memclr
    .type __wrap___aeabi_memclr, %function
    .thumb_func
__wrap___aeabi_memclr:
    .global __wrap___aeabi_memclr4
    .type __wrap___aeabi_memclr4, %function
    .thumb_func
__wrap___aeabi_memclr4:
    .global __wrap___aeabi_memclr8
    .type __wrap___aeabi_memclr8, %function
    .thumb_func
__wrap___aeabi_memclr8:
    movs    r2, #0
    .global __wrap___aeabi_memset
    .type __wrap___aeabi_memset, %function
    .thumb_func
__wrap___aeabi_memset:
    .global __wrap___aeabi_memset4
    .type __wrap___aeabi_memset4, %function
    .thumb_func
__wrap___aeabi_memset4:
    .global __wrap___aeabi_memset8
    .type __wrap___aeabi_memset8, %function
    .thumb_func
__wrap___aeabi_memset8:
    // r0 = dest, r1 = n, r2 = c (ARM RTABI §5.3.4 swapped order)
    cmp     r1, #0
    beq     .Lset_done

    uxtb    r2, r2
    orr     r2, r2, r2, lsl #8
    orr     r2, r2, r2, lsl #16

    cmp     r1, #15
    bls     .Lset_cdram

    // 1-MiB uncached bitmap check on dest (r0) covering CDRAM, USER_RW_UNCACHE,
    // PHYCONT_NC_RW, and DEVICE_RW (shared with vita_neon_memops.cpp).
    push    {r4}
    movw    r12, #:lower16:g_infected_uncached_mb
    movt    r12, #:upper16:g_infected_uncached_mb
    sub     r4, r1, #1
    add     r3, r0, r4
    eor     r3, r3, r0
    cmp     r3, #0x00100000
    bhs     .Lset_cdram_pop4
    lsrs    r3, r0, #25
    ldr     r3, [r12, r3, lsl #2]
    ubfx    r4, r0, #20, #5
    lsrs    r3, r3, r4
    tst     r3, #1
    bne     .Lset_cdram_pop4
    pop     {r4}

    cmp     r1, #32
    blo     .Lset_small_check

    tst     r0, #3
    beq     .Lset_aligned32
.Lset_align_head:
    strb    r2, [r0], #1
    subs    r1, r1, #1
    tst     r0, #3
    bne     .Lset_align_head
    cmp     r1, #32
    blo     .Lset_small_check

.Lset_aligned32:
    // dest is 4-byte aligned and n >= 32: 32-byte integer stmia loop.
    push    {r4-r9}
    mov     r3, r2
    mov     r4, r2
    mov     r5, r2
    mov     r6, r2
    mov     r7, r2
    mov     r8, r2
    mov     r9, r2
.Lset_loop32:
    stmia   r0!, {r2-r9}
    subs    r1, r1, #32
    cmp     r1, #32
    bhs     .Lset_loop32
    pop     {r4-r9}

.Lset_small_check:
    cmp     r1, #4
    blo     .Lset_bytes
.Lset_word_loop:
    str     r2, [r0], #4
    subs    r1, r1, #4
    cmp     r1, #4
    bhs     .Lset_word_loop

.Lset_bytes:
    cmp     r1, #0
    beq     .Lset_done
.Lset_byte_loop:
    strb    r2, [r0], #1
    subs    r1, r1, #1
    bne     .Lset_byte_loop

.Lset_done:
    bx      lr

.Lset_cdram_pop4:
    pop     {r4}
.Lset_cdram:
    // Uncached memory: align dest mod 4 via strb before 32-bit str loop (never unaligned on uncached memory).
    tst     r0, #3
    beq     .Lset_small_check
    strb    r2, [r0], #1
    subs    r1, r1, #1
    beq     .Lset_done
    b       .Lset_cdram

    .size __wrap___aeabi_memclr, . - __wrap___aeabi_memclr
    .size __wrap___aeabi_memclr4, . - __wrap___aeabi_memclr4
    .size __wrap___aeabi_memclr8, . - __wrap___aeabi_memclr8
    .size __wrap___aeabi_memset, . - __wrap___aeabi_memset
    .size __wrap___aeabi_memset4, . - __wrap___aeabi_memset4
    .size __wrap___aeabi_memset8, . - __wrap___aeabi_memset8

    .section .text.__wrap___aeabi_memmove, "ax", %progbits
    .balign 4
    .global __wrap___aeabi_memmove
    .type __wrap___aeabi_memmove, %function
    .thumb_func
__wrap___aeabi_memmove:
    .global __wrap___aeabi_memmove4
    .type __wrap___aeabi_memmove4, %function
    .thumb_func
__wrap___aeabi_memmove4:
    .global __wrap___aeabi_memmove8
    .type __wrap___aeabi_memmove8, %function
    .thumb_func
__wrap___aeabi_memmove8:
    // r0 = dest, r1 = src, r2 = n
    cmp     r2, #0
    beq     .Lmove_done
    cmp     r0, r1
    beq     .Lmove_done
    blo     .Lmove_forward
    sub     r3, r0, r1
    cmp     r3, r2
    blo     .Lmove_backward
.Lmove_forward:
    // dest < src or non-overlapping: __wrap___aeabi_memcpy copies strictly low-to-high.
    b.w     __wrap___aeabi_memcpy

.Lmove_backward:
    // Overlapping with dest > src && dest < src + n: copy high-to-low.
    cmp     r2, #15
    bls     .Lmove_back_cdram

    push    {r4}
    movw    r12, #:lower16:g_infected_uncached_mb
    movt    r12, #:upper16:g_infected_uncached_mb
    sub     r4, r2, #1
    add     r3, r0, r4
    eor     r3, r3, r0
    cmp     r3, #0x00100000
    bhs     .Lmove_back_cdram_pop4
    add     r3, r1, r4
    eor     r3, r3, r1
    cmp     r3, #0x00100000
    bhs     .Lmove_back_cdram_pop4
    lsrs    r3, r0, #25
    ldr     r3, [r12, r3, lsl #2]
    ubfx    r4, r0, #20, #5
    lsrs    r3, r3, r4
    tst     r3, #1
    bne     .Lmove_back_cdram_pop4
    lsrs    r3, r1, #25
    ldr     r3, [r12, r3, lsl #2]
    ubfx    r4, r1, #20, #5
    lsrs    r3, r3, r4
    tst     r3, #1
    bne     .Lmove_back_cdram_pop4
    pop     {r4}

    adds    r0, r0, r2
    adds    r1, r1, r2

    cmp     r2, #32
    blo     .Lmove_back_small

    orr     r3, r0, r1
    ands    r3, r3, #3
    bne     .Lmove_back_unaligned16

    // Both end pointers are 4-byte aligned and n >= 32: 32-byte integer ldmdb/stmdb loop.
    push    {r4-r10, lr}
.Lmove_back_loop32:
    ldmdb   r1!, {r3-r10}
    stmdb   r0!, {r3-r10}
    subs    r2, r2, #32
    cmp     r2, #32
    bhs     .Lmove_back_loop32
    pop     {r4-r10, lr}
    b       .Lmove_back_small

.Lmove_back_unaligned16:
    // Cached RAM, n >= 32, unaligned: load all 16 bytes before storing so arbitrary overlaps are safe.
    push    {r4, r5}
.Lmove_back_loop16:
    ldr     r3, [r1, #-4]
    ldr     r4, [r1, #-8]
    ldr     r5, [r1, #-12]
    ldr     r12, [r1, #-16]
    subs    r1, r1, #16
    str     r3, [r0, #-4]
    str     r4, [r0, #-8]
    str     r5, [r0, #-12]
    str     r12, [r0, #-16]
    subs    r0, r0, #16
    subs    r2, r2, #16
    cmp     r2, #16
    bhs     .Lmove_back_loop16
    pop     {r4, r5}

.Lmove_back_small:
    cmp     r2, #4
    blo     .Lmove_back_bytes
.Lmove_back_word_loop:
    ldr     r3, [r1, #-4]!
    str     r3, [r0, #-4]!
    subs    r2, r2, #4
    cmp     r2, #4
    bhs     .Lmove_back_word_loop

.Lmove_back_bytes:
    cmp     r2, #0
    beq     .Lmove_done
.Lmove_back_byte_loop:
    ldrb    r3, [r1, #-1]!
    strb    r3, [r0, #-1]!
    subs    r2, r2, #1
    bne     .Lmove_back_byte_loop

.Lmove_done:
    bx      lr

.Lmove_back_cdram_pop4:
    pop     {r4}
.Lmove_back_cdram:
    adds    r0, r0, r2
    adds    r1, r1, r2
    eor     r3, r0, r1
    tst     r3, #3
    bne     .Lmove_back_byte_loop
.Lmove_back_cdram_tail:
    tst     r0, #3
    beq     .Lmove_back_small
    ldrb    r3, [r1, #-1]!
    strb    r3, [r0, #-1]!
    subs    r2, r2, #1
    beq     .Lmove_done
    b       .Lmove_back_cdram_tail

    .size __wrap___aeabi_memmove, . - __wrap___aeabi_memmove
    .size __wrap___aeabi_memmove4, . - __wrap___aeabi_memmove4
    .size __wrap___aeabi_memmove8, . - __wrap___aeabi_memmove8
