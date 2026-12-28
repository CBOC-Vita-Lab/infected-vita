// kubridge calls must not run when the console's kubridge cannot answer them.
//
// The application links kubridge through generated import stubs (libkubridge_stub.a) only when
// INFECTED_AOT_ONLY=ON. If kubridge.skprx is missing or an older version (<0.3.1) does not export
// one of these NIDs, the import stub remains unresolved and jumping into it hits an invalid address
// (PC=0 crash). Checking the function address alone does not help because the stub symbol is always linked.
//
// Every reference to the guarded functions is wrapped at link time (-Wl,--wrap=ku... in CMakeLists.txt
// when kubridge stubs are linked). Each wrapper reads the first three instruction words of the real
// import stub once and verifies the Vita kernel syscall stub pattern (movw/mov r12, #imm / svc #0 / bx lr),
// caching the result in an atomic so working kubridge calls incur only a single atomic load.
#include <stdint.h>
#include <stdlib.h>

#include "platform.h"

extern "C" {
void __real_kuKernelFlushCaches(const void* ptr, unsigned int len);
int __real_kuKernelRegisterExceptionHandler(unsigned int exceptionType, void* pHandler, void* pOldHandler, void* pOpt);
void __real_kuKernelReleaseExceptionHandler(unsigned int exceptionType);
int __real_kuPowerGetSysClockFrequency(void);
int __real_kuKernelAllocMemBlock(const char* name, unsigned int type, unsigned int size, void* opt);
int __real_kuKernelCpuUnrestrictedMemcpy(void* dst, const void* src, unsigned int len);
int __real_kuKernelMemProtect(void* addr, unsigned int len, unsigned int prot);
}

namespace {

enum Fn { kFlush = 0, kExc = 1, kRelExc = 2, kClock = 3, kAlloc = 4, kMemcpy = 5, kMemProt = 6, kCount = 7 };
const char* const kNames[kCount] = {
    "kuKernelFlushCaches",
    "kuKernelRegisterExceptionHandler",
    "kuKernelReleaseExceptionHandler",
    "kuPowerGetSysClockFrequency",
    "kuKernelAllocMemBlock",
    "kuKernelCpuUnrestrictedMemcpy",
    "kuKernelMemProtect",
};
int g_state[kCount] = {-1, -1, -1, -1, -1, -1, -1};   // -1 not looked at yet, 0 not linked, 1 linked
int g_logged = 0;

const void* StubOf(int fn) {
    // volatile: the addresses are link-time constants, and the compiler must still read the code behind them
    const void* volatile stubs[kCount] = {
        reinterpret_cast<const void*>(&__real_kuKernelFlushCaches),
        reinterpret_cast<const void*>(&__real_kuKernelRegisterExceptionHandler),
        reinterpret_cast<const void*>(&__real_kuKernelReleaseExceptionHandler),
        reinterpret_cast<const void*>(&__real_kuPowerGetSysClockFrequency),
        reinterpret_cast<const void*>(&__real_kuKernelAllocMemBlock),
        reinterpret_cast<const void*>(&__real_kuKernelCpuUnrestrictedMemcpy),
        reinterpret_cast<const void*>(&__real_kuKernelMemProtect),
    };
    return stubs[fn];
}

bool SyscallStub(const void* fn, uint32_t w[3]) {
    const uintptr_t p = reinterpret_cast<uintptr_t>(fn) & ~uintptr_t(3);
    if (p == 0) return false;
    const volatile uint32_t* code = reinterpret_cast<const volatile uint32_t*>(p);
    w[0] = code[0];
    w[1] = code[1];
    w[2] = code[2];
    const bool movw = (w[0] & 0xFFF0F000u) == 0xE300C000u;   // movw r12, #imm16
    const bool mov = (w[0] & 0xFFFFF000u) == 0xE3A0C000u;    // mov r12, #imm
    return (movw || mov) && w[1] == 0xEF000000u /* svc #0 */ && w[2] == 0xE12FFF1Eu /* bx lr */;
}

bool Linked(int fn) {
    const int s = __atomic_load_n(&g_state[fn], __ATOMIC_ACQUIRE);
    if (__builtin_expect(s >= 0, 1)) return s != 0;
    uint32_t w[3] = {0, 0, 0};
    bool ok = SyscallStub(StubOf(fn), w);
    const char* off = getenv("INFECTED_KUBRIDGE_OFF");   // test switch: 1 = behave as if kubridge could answer nothing
    if (off && *off && atoi(off) != 0) ok = false;
    __atomic_store_n(&g_state[fn], ok ? 1 : 0, __ATOMIC_RELEASE);
    if (!(__atomic_fetch_or(&g_logged, 1 << fn, __ATOMIC_ACQ_REL) & (1 << fn))) {
        plat::logf("kubridge: %d %s (import stub %08x %08x %08x)", ok ? 1 : 0, kNames[fn],
                   (unsigned)w[0], (unsigned)w[1], (unsigned)w[2]);
    }
    return ok;
}

}  // namespace

extern "C" bool infected_kubridge_available(void) {
    return Linked(kAlloc) && Linked(kMemcpy) && Linked(kFlush);
}

extern "C" void __wrap_kuKernelFlushCaches(const void* ptr, unsigned int len) {
    if (Linked(kFlush)) __real_kuKernelFlushCaches(ptr, len);
}

extern "C" int __wrap_kuKernelRegisterExceptionHandler(unsigned int exceptionType, void* pHandler, void* pOldHandler, void* pOpt) {
    if (!Linked(kExc)) return -1;
    return __real_kuKernelRegisterExceptionHandler(exceptionType, pHandler, pOldHandler, pOpt);
}

extern "C" void __wrap_kuKernelReleaseExceptionHandler(unsigned int exceptionType) {
    if (Linked(kRelExc)) __real_kuKernelReleaseExceptionHandler(exceptionType);
}

extern "C" int __wrap_kuPowerGetSysClockFrequency(void) {
    if (!Linked(kClock)) return -1;
    return __real_kuPowerGetSysClockFrequency();
}

extern "C" int __wrap_kuKernelAllocMemBlock(const char* name, unsigned int type, unsigned int size, void* opt) {
    if (!Linked(kAlloc)) return -1;
    return __real_kuKernelAllocMemBlock(name, type, size, opt);
}

extern "C" int __wrap_kuKernelCpuUnrestrictedMemcpy(void* dst, const void* src, unsigned int len) {
    if (!Linked(kMemcpy)) return -1;
    return __real_kuKernelCpuUnrestrictedMemcpy(dst, src, len);
}

extern "C" int __wrap_kuKernelMemProtect(void* addr, unsigned int len, unsigned int prot) {
    if (!Linked(kMemProt)) return -1;
    return __real_kuKernelMemProtect(addr, len, prot);
}
